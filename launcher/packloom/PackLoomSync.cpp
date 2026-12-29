// SPDX-License-Identifier: GPL-3.0-only
#include "PackLoomSync.h"
#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QSet>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QUrl>

namespace PackLoom {
namespace {
constexpr auto StateFile = ".packloom-launcher-state.json";
constexpr auto JournalDir = ".packloom-transaction";
constexpr auto MaxConfig = 16 * 1024 * 1024;
constexpr qint64 MaxMod = 512LL * 1024 * 1024;
struct Entry { QString path, hash, algorithm; qint64 size; bool pushable; QJsonObject data; };
struct Change { QString path, before, after, staged, backup; };
QString digest(const QByteArray& data, QString algorithm = "sha256") {
    return QString::fromLatin1(QCryptographicHash::hash(data, algorithm == "sha1" ? QCryptographicHash::Sha1 : QCryptographicHash::Sha256).toHex());
}
QString fileHash(const QString& path, const QString& algorithm, QString& error) {
    QFileInfo info(path);
    if (!info.exists()) return {};
    if (!info.isFile() || info.isSymLink()) { error = "Not a regular file: " + path; return {}; }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) { error = file.errorString(); return {}; }
    QCryptographicHash hash(algorithm == "sha1" ? QCryptographicHash::Sha1 : QCryptographicHash::Sha256);
    if (!hash.addData(&file)) { error = "Unable to hash file: " + path; return {}; }
    return QString::fromLatin1(hash.result().toHex());
}
bool saveBytes(const QString& path, const QByteArray& bytes, QString& error) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) { error = "Cannot create directory"; return false; }
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        error = "Cannot write " + path + ": " + out.errorString(); return false;
    }
    return true;
}
bool copyAtomic(const QString& from,const QString& to,QString& error) {
    if (!QDir().mkpath(QFileInfo(to).absolutePath())) {error="Cannot create destination";return false;}
    QFile in(from);QSaveFile out(to);
    if(!in.open(QIODevice::ReadOnly)||!out.open(QIODevice::WriteOnly)){error="Cannot open staged file or target";return false;}
    while(!in.atEnd()){const auto block=in.read(1024*1024);if(block.isEmpty()||out.write(block)!=block.size()){error="Cannot copy staged file";return false;}}
    if(!out.commit()){error=out.errorString();return false;}return true;
}
QJsonObject readJson(const QString& path,QString& error) {
    QFile f(path);if(!f.open(QIODevice::ReadOnly)||f.size()>32*1024*1024){error="Cannot read "+path;return {};}
    QJsonParseError err;auto doc=QJsonDocument::fromJson(f.readAll(),&err);
    if(err.error!=QJsonParseError::NoError||!doc.isObject()){error="Invalid JSON "+path;return {};}return doc.object();
}
bool saveJson(const QString& path,const QJsonObject& value,QString& error) { return saveBytes(path,QJsonDocument(value).toJson(),error); }
bool regexMatch(const QString& s,const QString& p) { return QRegularExpression(p).match(s).hasMatch(); }
bool validHash(const QString& h,QString algorithm) {return regexMatch(h,algorithm=="sha1"?"^[a-f0-9]{40}$":"^[a-f0-9]{64}$");}
bool configPath(const QString& path) {
    const auto p=path.toLower();
    const QStringList roots={"config/","defaultconfigs/","kubejs/","scripts/","resourcepacks/","shaderpacks/","datapacks/"};
    const QStringList denied={".jar",".log",".log.gz",".lock",".tmp",".bak",".old",".dat_old"};
    for (const auto& suffix:denied) if(p.endsWith(suffix))return false;
    for (const auto& root:roots) if(p.startsWith(root)) return true;
    return p=="server.properties";
}
bool modPath(const QString& path) {
    for(const auto& prefix:{"mods/","resourcepacks/","shaderpacks/","datapacks/"}) if(path.startsWith(prefix)&&path.count('/')==1) return true;
    return false;
}
bool withinRoot(const QString& root,const QString& rel,QString& error) {
    const auto canonical=QDir(root).canonicalPath();
    if(canonical.isEmpty()||QFileInfo(root).isSymLink()){error="Unsafe instance directory";return false;}
    QString prefix=canonical;
    auto parts=rel.split('/');
    for(const auto& part:parts){
        prefix=QDir(prefix).filePath(part);
        QFileInfo info(prefix);
        if(info.isSymLink()
#if QT_VERSION >= QT_VERSION_CHECK(6, 2, 0)
           ||info.isJunction()
#endif
        ){error="Symbolic link or junction in managed path: "+rel;return false;}
        if(info.exists()){
            auto actual=QDir::fromNativeSeparators(info.canonicalFilePath());
            if(!actual.startsWith(QDir::fromNativeSeparators(canonical)+"/",Qt::CaseInsensitive)){error="File outside managed directory: "+rel;return false;}
        }
    }
    return true;
}
QJsonObject packedState(const QJsonObject& snapshot,const QString& channel,const QJsonObject& tracked) {
    return {{"project",snapshot.value("project")},{"channel",channel},{"revision",snapshot.value("revision")},{"release",snapshot.value("release")},{"tracked",tracked}};
}
QJsonObject componentList(const QJsonObject& project,QString& error){
    const QMap<QString,QString> ids={{"FABRIC","net.fabricmc.fabric-loader"},{"FORGE","net.minecraftforge"},{"NEOFORGE","net.neoforged"},{"QUILT","org.quiltmc.quilt-loader"}};
    const auto loader=ids.value(project.value("loader").toString()), mc=project.value("mcVersion").toString(), version=project.value("loaderVersion").toString();
    if(loader.isEmpty()||!regexMatch(mc,"^[A-Za-z0-9_.+-]{1,80}$")||!regexMatch(version,"^[A-Za-z0-9_.+-]{1,80}$")){error="Unsupported or unpinned Minecraft/loader version";return {};}
    return {{"formatVersion",1},{"components",QJsonArray{QJsonObject{{"uid","net.minecraft"},{"version",mc},{"important",true}},QJsonObject{{"uid",loader},{"version",version}}}}};
}
bool sameComponents(const QJsonObject& a,const QJsonObject& b) {
    for(auto key:{"mcVersion","loader","loaderVersion"})if(a.value(key)!=b.value(key))return false;
    return true;
}
QJsonArray journalEntries(const QList<Change>& changes) {
    QJsonArray entries;for(const auto& c:changes)entries.append(QJsonObject{{"path",c.path},{"before",c.before},{"after",c.after},{"backup",c.backup}});
    return entries;
}
bool recover(const QString& root,QString& error) {
    auto journal=QDir(root).filePath(JournalDir);
    if(!QFileInfo::exists(journal))return true;
    if(!withinRoot(root,JournalDir,error))return false;
    auto data=readJson(QDir(journal).filePath("journal.json"),error);
    if(!error.isEmpty()){error="Interrupted sync has retained staging files at "+journal+"; resolve before retrying.";return false;}
    auto entries=data.value("changes").toArray();
    // Validate the entire recovery first. Never roll back edits made after the crash.
    for(const auto& value:entries){
        auto e=value.toObject(); auto path=e.value("path").toString(),before=e.value("before").toString(),after=e.value("after").toString();
        if((path!=StateFile&&(!path.startsWith("minecraft/")||!safePath(path.mid(10))))||!withinRoot(root,path,error)){error="Unsafe recovery journal";return false;}
        auto current=fileHash(QDir(root).filePath(path),"sha256",error);
        if(!error.isEmpty()||(current!=before&&current!=after)){error="Recovery conflict: "+path+" (backups retained at "+journal+")";return false;}
        if(!before.isEmpty()&&current!=before){
            const auto backup=e.value("backup").toString();
            if(!regexMatch(backup,"^backup-[0-9]+$")||!withinRoot(journal,backup,error)||fileHash(QDir(journal).filePath(backup),"sha256",error)!=before){error="Recovery backup missing or invalid";return false;}
        }
    }
    for(const auto& value:entries){
        auto e=value.toObject();auto path=e.value("path").toString(), before=e.value("before").toString();
        auto target=QDir(root).filePath(path);auto current=fileHash(target,"sha256",error);
        if(!error.isEmpty())return false;
        if(current==before)continue;
        if(before.isEmpty()){if(QFileInfo::exists(target)&&!QFile::remove(target)){error="Cannot recover "+target;return false;}}
        else if(!copyAtomic(QDir(journal).filePath(e.value("backup").toString()),target,error))return false;
    }
    if(!QDir(journal).removeRecursively()){error="Recovered files; cannot clear journal "+journal;return false;}
    return true;
}
}
bool safePath(const QString& path) {
    if(path.isEmpty()||path.size()>200)return false;
    for(const auto& part:path.split('/')){
        if(!regexMatch(part,"^[A-Za-z0-9_][A-Za-z0-9 ._()+-]*$")||part.endsWith('.')||part.endsWith(' ')||
           regexMatch(part.toLower(),"^(?:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\\.|$)"))return false;
    }return true;
}
bool trustedDownload(const QString& raw) {
    const QUrl url(raw);return url.isValid()&&url.scheme()=="https"&&url.userInfo().isEmpty()&&url.port()==-1&&
        QStringList{"cdn.modrinth.com","media.forgecdn.net","edge.forgecdn.net"}.contains(url.host());
}
QString instanceId(const QJsonObject& project,const QString& channel) {
    auto id=project.value("id").toString();
    if(!regexMatch(id,"^[A-Za-z0-9_-]{1,90}$")||(channel!="workspace"&&channel!="release"))return {};
    return "packloom-"+id+"-"+channel;
}
QJsonObject loadState(const QString& root,QString& error) {
    if(!withinRoot(root,StateFile,error))return {};
    return readJson(QDir(root).filePath(StateFile),error);
}

namespace {
bool applySnapshot(const QString& root,const QJsonObject& snapshot,const QString& channel,bool fresh,const FetchFile& fetch,QString& error) {
    QLockFile lock(QDir(root).filePath(".packloom-launcher.lock"));
    lock.setStaleLockTime(0);
    if(!lock.tryLock(0)){error="Another launcher sync is active, or an interrupted lock needs review";return false;}
    if(!recover(root,error))return false;
    auto project=snapshot.value("project").toObject();
    if(snapshot.value("protocolVersion").toInt()!=1||!validHash(snapshot.value("revision").toString(),"sha256")||
        (channel=="release"&&snapshot.value("release").toObject().value("id").toString().isEmpty())){
        error="Unsupported or incomplete snapshot";return false;
    }
    const auto components=componentList(project,error);
    if(!error.isEmpty())return false;
    auto state=fresh?QJsonObject{}:loadState(root,error);
    if(!error.isEmpty())return false;
    if(!fresh){
        const auto previous=state.value("project").toObject();
        if(previous.value("id")!=project.value("id")||state.value("channel").toString()!=channel){error="Instance belongs to another PackLoom channel/project";return false;}
        if(!sameComponents(previous,project)){error="Minecraft or loader changed. Install this revision into a new isolated instance; this preview never rewrites an existing launcher profile.";return false;}
        if(!state.value("tracked").isObject()){error="Missing local tracking state";return false;}
        auto localProfile=readJson(QDir(root).filePath("mmc-pack.json"),error);
        if(!error.isEmpty())return false;
        // Prism adds and caches dependencies in the profile. Verify the pinned components,
        // not exact JSON byte identity, and reject manual changes to these versions.
        for(const auto& v:components.value("components").toArray()){
            auto wanted=v.toObject();bool found=false;
            for(const auto& p:localProfile.value("components").toArray()){
                auto local=p.toObject();
                if(local.value("uid")==wanted.value("uid") && local.value("version")==wanted.value("version") && !local.value("disabled").toBool())found=true;
            }
            if(!found){error="Local loader profile differs; no files changed";return false;}
        }
    }
    if(!QDir(root).mkpath("minecraft")){error="Cannot create game directory";return false;}
    if(!withinRoot(root,"minecraft",error))return false;
    auto game=QDir(root).filePath("minecraft");
    auto tracked=state.value("tracked").toObject();
    if(!snapshot.value("files").isArray()||!snapshot.value("mods").isArray()){error="Snapshot files missing";return false;}
    QMap<QString,Entry> desired; QSet<QString> folded;
    qint64 configBytes=0,modBytes=0;
    auto addEntry=[&](const QJsonObject& item,bool mod){
        Entry e{item.value("path").toString(),item.value(mod?"sha1":"sha256").toString(),mod?"sha1":"sha256",
                item.value("size").toInteger(-1),!mod&&item.value("pushable").toBool(),item};
        auto key=e.path.toLower();
        if(!safePath(e.path)||!(mod?modPath(e.path):configPath(e.path))||!validHash(e.hash,e.algorithm)||e.size<0){error="Invalid snapshot path, hash or size: "+e.path;return false;}
        for(const auto& exists:folded) if(exists==key||exists.startsWith(key+"/")||key.startsWith(exists+"/")){error="Overlapping snapshot paths";return false;}
        folded.insert(key);
        if(mod){modBytes+=e.size;if(e.size>MaxMod||modBytes>4LL*1024*1024*1024){error="Mod staging size exceeds preview limit";return false;}}
        else {configBytes+=e.size;if(configBytes>MaxConfig){error="Config snapshot exceeds preview limit";return false;}}
        desired.insert(e.path,e);return true;
    };
    for(const auto& item:snapshot.value("files").toArray())if(!item.isObject()||!addEntry(item.toObject(),false))return false;
    for(const auto& item:snapshot.value("mods").toArray())if(!item.isObject()||!addEntry(item.toObject(),true))return false;
    if(desired.size()>5000){error="Too many managed files";return false;}
    // New downloads and verification happen in an independent scratch area.
    // No original file is removed or replaced until every replacement verifies.
    QTemporaryDir scratch(QDir(QFileInfo(root).absolutePath()).filePath(".packloom-download-XXXXXX"));
    if(!scratch.isValid()){error="Cannot create staging directory";return false;}
    QList<Change> changes;
    QJsonObject newTracked;
    auto oldAlgorithm=[&](const QJsonObject& old){return old.value("algorithm").toString();};
    for(auto i=desired.constBegin();i!=desired.constEnd();++i){
        auto e=i.value();
        if(!withinRoot(game,e.path,error))return false;
        auto target=QDir(game).filePath(e.path), local=fileHash(target,e.algorithm,error);
        if(!error.isEmpty())return false;
        auto old=tracked.value(e.path).toObject();
        auto oldHash=old.value("hash").toString();
        newTracked.insert(e.path,QJsonObject{{"algorithm",e.algorithm},{"hash",e.hash},{"pushable",e.pushable}});
        if(local==e.hash)continue; // verified existing identical file may be adopted
        if(!old.isEmpty()){
            if(oldAlgorithm(old)!=e.algorithm||!validHash(oldHash,e.algorithm)){error="Invalid local tracking record";return false;}
            if(local!=oldHash){
                if(local.isEmpty()||e.algorithm!="sha256"||!e.pushable||oldHash!=e.hash){error="Local/remote conflict: "+e.path+"; no pack files altered";return false;}
                continue; // unchanged remote config, preserve local edit and base
            }
        }else if(!local.isEmpty()){error="Untracked local file conflicts: "+e.path;return false;}
        auto staged=QDir(scratch.path()).filePath(QString::number(changes.size()));
        if(e.algorithm=="sha256"){
            auto bytes=QByteArray::fromBase64(e.data.value("data").toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if(bytes.size()!=e.size||digest(bytes)!=e.hash){error="Snapshot config checksum failed: "+e.path;return false;}
            if(!saveBytes(staged,bytes,error))return false;
        }else{
            if(!fetch(e.data,staged,error))return false;
            if(QFileInfo(staged).size()!=e.size||fileHash(staged,"sha1",error)!=e.hash){error="Download failed checksum/size: "+e.path+" (old files preserved)";return false;}
        }
        auto before=fileHash(target,"sha256",error),after=fileHash(staged,"sha256",error);
        if(!error.isEmpty()||after.isEmpty())return false;
        // Detect changes while downloading; never silently accept a changed local predecessor.
        if(fileHash(target,e.algorithm,error)!=local||!error.isEmpty()){error="Local file changed during staging: "+e.path;return false;}
        changes.append({"minecraft/"+e.path,before,after,staged,{}});
    }
    for(auto i=tracked.constBegin();i!=tracked.constEnd();++i){
        auto path=i.key();auto old=i.value().toObject();auto alg=oldAlgorithm(old),h=old.value("hash").toString();
        if(!safePath(path)||!(alg=="sha1"?modPath(path):configPath(path))||(alg!="sha1"&&alg!="sha256")||!validHash(h,alg)){error="Invalid local tracked path";return false;}
        if(desired.contains(path))continue;
        // Case-only rename is ambiguous on case-insensitive file systems.
        if(folded.contains(path.toLower())){error="Case-only path rename needs manual review: "+path;return false;}
        if(!withinRoot(game,path,error))return false;
        auto target=QDir(game).filePath(path),local=fileHash(target,alg,error);
        if(!error.isEmpty())return false;
        if(local.isEmpty())continue;
        if(local!=h){error="Removed pack file has local changes: "+path;return false;}
        auto before=fileHash(target,"sha256",error);
        if(!error.isEmpty())return false;
        changes.append({"minecraft/"+path,before,{}, {}, {}});
    }
    auto newState=packedState(snapshot,channel,newTracked);
    auto stateStaged=QDir(scratch.path()).filePath("state.json");
    if(!saveJson(stateStaged,newState,error))return false;
    changes.append({StateFile,fileHash(QDir(root).filePath(StateFile),"sha256",error),fileHash(stateStaged,"sha256",error),stateStaged,{}});
    if(!error.isEmpty())return false;
    auto journal=QDir(root).filePath(JournalDir);
    if(!QDir(root).mkdir(JournalDir)){error="Cannot reserve recovery journal";return false;}
    // All original bytes are copied before mutation, including state. A process
    // crash before journal creation cannot have changed any pack files.
    for(qsizetype i=0;i<changes.size();++i){
        auto& ch=changes[i];auto target=QDir(root).filePath(ch.path);
        if(!withinRoot(root,ch.path,error)||fileHash(target,"sha256",error)!=ch.before||!error.isEmpty()){
            QDir(journal).removeRecursively();error="Local file changed during staging: "+ch.path;return false;
        }
        if(!ch.before.isEmpty()){
            ch.backup="backup-"+QString::number(i);
            if(!QFile::copy(target,QDir(journal).filePath(ch.backup))||fileHash(QDir(journal).filePath(ch.backup),"sha256",error)!=ch.before){
                QDir(journal).removeRecursively();error="Cannot back up "+ch.path;return false;
            }
        }
    }
    if(!saveJson(QDir(journal).filePath("journal.json"),{{"changes",journalEntries(changes)}},error)){QDir(journal).removeRecursively();return false;}
    auto fail=[&](const QString& reason){QString recoveryError;if(!recover(root,recoveryError))error=reason+"; recovery required: "+recoveryError;else error=reason+" (rolled back)";return false;};
    for(const auto& ch:changes){
        const auto target=QDir(root).filePath(ch.path);
        if(!withinRoot(root,ch.path,error)||fileHash(target,"sha256",error)!=ch.before||!error.isEmpty())return fail("Local change during install: "+ch.path);
        if(ch.after.isEmpty()){if(!QFile::remove(target))return fail("Unable to retire "+ch.path);}
        else if(!copyAtomic(ch.staged,target,error))return fail("Unable to install "+ch.path+": "+error);
        if(fileHash(target,"sha256",error)!=ch.after||!error.isEmpty())return fail("Post-write verification failed: "+ch.path);
    }
    if(!QDir(journal).removeRecursively()){error="Update is installed; journal cleanup requires review at "+journal;return false;}
    if(fresh){
        auto title=project.value("name").toString();title.replace(QRegularExpression("[\\r\\n\\x00-\\x1f]")," ");
        title=title.left(80)+" ["+channel+"]";
        if(!saveBytes(QDir(root).filePath("instance.cfg"),("InstanceType=OneSix\nname="+title+"\niconKey=default\n").toUtf8(),error)||
           !saveJson(QDir(root).filePath("mmc-pack.json"),components,error))return false;
    }
    return true;
}
}
bool syncInstance(const QString& root,const QJsonObject& snapshot,const QString& channel,const FetchFile& fetch,QString& error) {
    error.clear();
    auto expected=instanceId(snapshot.value("project").toObject(),channel);
    if(expected.isEmpty()||QFileInfo(root).fileName()!=expected){error="Unexpected managed instance destination";return false;}
    if(QFileInfo(root).exists()){
        if(!QFileInfo(root).isDir()||QFileInfo(root).isSymLink()){error="Unsafe existing instance";return false;}
        return applySnapshot(root,snapshot,channel,false,fetch,error);
    }
    QTemporaryDir staging(QDir(QFileInfo(root).absolutePath()).filePath(".packloom-instance-XXXXXX"));
    if(!staging.isValid()){error="Cannot create new instance staging";return false;}
    if(!applySnapshot(staging.path(),snapshot,channel,true,fetch,error))return false;
    if(QFileInfo(root).exists()||!QDir().rename(staging.path(),root)){error="Cannot commit new instance; destination may already exist";return false;}
    staging.setAutoRemove(false);
    return true;
}
QJsonArray pendingChanges(const QString& root,const QJsonObject& state,QString& error) {
    QJsonArray result;error.clear();
    if(state.value("channel").toString()!="workspace"){error="Only development instances can push";return {};}
    auto tracked=state.value("tracked").toObject();auto game=QDir(root).filePath("minecraft");
    for(auto i=tracked.constBegin();i!=tracked.constEnd();++i){
        auto path=i.key();auto item=i.value().toObject();
        if(!item.value("pushable").toBool()||item.value("algorithm").toString()!="sha256")continue;
        if(!safePath(path)||!configPath(path)||path.startsWith("shaderpacks/")||!withinRoot(game,path,error)){error="Invalid local tracked path";return {};}
        QFile file(QDir(game).filePath(path));
        if(!file.exists())continue; // never infer a server deletion
        if(!file.open(QIODevice::ReadOnly)||file.size()>262144){error="Config cannot be read or exceeds text limit: "+path;return {};}
        auto bytes=file.readAll();auto base=item.value("hash").toString();
        if(!validHash(base,"sha256")){error="Invalid base hash";return {};}
        if(digest(bytes)==base)continue;
        QStringDecoder decoder(QStringDecoder::Utf8);QString text=decoder.decode(bytes);
        if(decoder.hasError()||text.toUtf8()!=bytes||bytes.contains('\0')){error="Only exact UTF-8 text edits can be pushed: "+path;return {};}
        result.append(QJsonObject{{"path",path},{"baseSha256",base},{"content",text}});
    }
    return result;
}
bool acceptPush(const QString& root,const QJsonObject& state,const QJsonArray& acknowledged,QString& error) {
    QLockFile lock(QDir(root).filePath(".packloom-launcher.lock")); lock.setStaleLockTime(0);
    if(!lock.tryLock(0)){error="Local sync state locked; pull to reconcile";return false;}
    auto current=loadState(root,error);
    if(!error.isEmpty()||current!=state){error="Local sync state changed; pull to reconcile";return false;}
    auto tracked=current.value("tracked").toObject();
    for(const auto& value:acknowledged){auto o=value.toObject();auto path=o.value("path").toString(),hash=o.value("sha256").toString();
        auto info=tracked.value(path).toObject();
        if(!info.value("pushable").toBool()||!validHash(hash,"sha256")){error="Unexpected push acknowledgment; pull to reconcile";return false;}
        info.insert("hash",hash);tracked.insert(path,info);
    }
    current.insert("tracked",tracked);return saveJson(QDir(root).filePath(StateFile),current,error);
}
}

