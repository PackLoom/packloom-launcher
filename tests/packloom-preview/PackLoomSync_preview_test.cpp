// SPDX-License-Identifier: GPL-3.0-only
#include "../../launcher/packloom/PackLoomSync.h"
#include "../../launcher/packloom/PackLoomDialog.h"
#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QPushButton>
#include <QTemporaryDir>
#include <QDebug>
using namespace PackLoom;
static QString sha(const QByteArray& b,QCryptographicHash::Algorithm a=QCryptographicHash::Sha256){return QString::fromLatin1(QCryptographicHash::hash(b,a).toHex());}
static void check(bool yes,const QString& message){if(!yes)qFatal("%s",qPrintable(message));}
static void put(const QString& path,const QByteArray& bytes){check(QDir().mkpath(QFileInfo(path).absolutePath()),"mkdir");QFile f(path);check(f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size(),"write "+path);}
static QByteArray get(const QString& path){QFile f(path);check(f.open(QIODevice::ReadOnly),"read "+path);return f.readAll();}
static QJsonObject snapshot(const QString& name,const QByteArray& jar,const QByteArray& config,bool released=false){
 QJsonObject s{{"protocolVersion",1},{"revision",sha(jar+config)},{"project",QJsonObject{{"id","fixture"},{"name","Fixture"},{"mcVersion","1.21.1"},{"loader","FABRIC"},{"loaderVersion","0.16.9"},{"version","1.0"}}},
 {"files",QJsonArray{QJsonObject{{"path","config/test.cfg"},{"size",config.size()},{"sha256",sha(config)},{"data",QString::fromLatin1(config.toBase64())},{"pushable",true}}}},
 {"mods",QJsonArray{QJsonObject{{"path","mods/"+name},{"size",jar.size()},{"sha1",sha(jar,QCryptographicHash::Sha1)},{"url","https://cdn.modrinth.com/fixture.jar"}}}}};
 if(released)s.insert("release",QJsonObject{{"id","published-fixture"}});
 return s;
}
int main(int argc,char**argv){
 QApplication app(argc,argv);QTemporaryDir fixture;check(fixture.isValid(),"fixture");
 auto root=QDir(fixture.path()).filePath("packloom-fixture-workspace");auto game=root+"/minecraft/";
 QString error;auto first=snapshot("old.jar","old","base");auto second=snapshot("new.jar","new","base");
 auto fetchOld=[](const QJsonObject&,const QString& out,QString&){put(out,"old");return true;};
 auto fetchNew=[](const QJsonObject&,const QString& out,QString&){put(out,"new");return true;};
 auto fetchFail=[](const QJsonObject&,const QString&,QString& e){e="simulated download failure";return false;};
 check(syncInstance(root,first,"workspace",fetchOld,error),error);
 put(game+"saves/world/level.dat","world");put(game+"options.txt","options");put(game+"mods/user.jar","mine");
 check(!syncInstance(root,second,"workspace",fetchFail,error),"failed download succeeds");
 check(get(game+"mods/old.jar")=="old","old jar removed on failure");
 check(!syncInstance(root,second,"workspace",fetchOld,error),"bad checksum accepted");
 check(get(game+"mods/old.jar")=="old","old jar removed on bad checksum");
 check(syncInstance(root,second,"workspace",fetchNew,error),error);
 check(!QFile::exists(game+"mods/old.jar")&&get(game+"mods/new.jar")=="new","successful retirement failed");
 check(get(game+"saves/world/level.dat")=="world"&&get(game+"options.txt")=="options"&&get(game+"mods/user.jar")=="mine","user files lost");
 put(game+"config/test.cfg","local");
 check(syncInstance(root,second,"workspace",fetchNew,error),error);
 check(get(game+"config/test.cfg")=="local","local config edit overwritten");
 auto state=loadState(root,error);check(error.isEmpty(),error);
 auto changes=pendingChanges(root,state,error);check(changes.size()==1&&changes.at(0).toObject().value("baseSha256")==sha("base")&&changes.at(0).toObject().value("content")=="local","pending changes wrong");
 check(!syncInstance(root,snapshot("new.jar","new","other"),"workspace",fetchNew,error),"conflict accepted");
 check(get(game+"config/test.cfg")=="local","conflict lost local edit");
 error.clear();check(acceptPush(root,state,QJsonArray{QJsonObject{{"path","config/test.cfg"},{"sha256",sha("local")}}},error),error);
 state=loadState(root,error);check(pendingChanges(root,state,error).isEmpty()&&error.isEmpty(),"ack not reflected");
 auto releaseRoot=QDir(fixture.path()).filePath("packloom-fixture-release");
 check(syncInstance(releaseRoot,snapshot("old.jar","old","published",true),"release",fetchOld,error),error);
 auto published=loadState(releaseRoot,error);check(pendingChanges(releaseRoot,published,error).isEmpty()&&!error.isEmpty(),"release push permitted");
 check(!safePath("../saves/world")&&!safePath("config/CON.txt")&&!safePath("config/x."),"unsafe path accepted");
 check(!trustedDownload("https://cdn.modrinth.com.example.org/test.jar")&&trustedDownload("https://cdn.modrinth.com/data/test.jar"),"bad provider trust");
 // Simulate process interruption after a journaled file swap; next pull must recover first.
 auto journal=root+"/.packloom-transaction/";
 put(journal+"backup-0","local");put(game+"config/test.cfg","crashed");
 put(journal+"journal.json",QJsonDocument(QJsonObject{{"changes",QJsonArray{QJsonObject{{"path","minecraft/config/test.cfg"},{"before",sha("local")},{"after",sha("crashed")},{"backup","backup-0"}}}}}).toJson());
 check(syncInstance(root,snapshot("new.jar","new","local"),"workspace",fetchNew,error),error);
 check(get(game+"config/test.cfg")=="local"&&!QDir(journal).exists(),"journal recovery failed");
 Dialog d(fixture.path(),[](const QString&){return false;});d.show();app.processEvents();
 check(!d.findChildren<QPushButton*>().isEmpty(),"dialog failed to render");
 auto* pairing=dynamic_cast<PairingCodeWidget*>(d.findChild<QWidget*>("packloomPairingCode"));
 check(pairing && pairing->isHidden(),"pairing widget should start hidden");
 auto* code=pairing->findChild<QLabel*>("packloomUserCode");
 auto* copy=pairing->findChild<QPushButton*>("packloomCopyCode");
 check(code && copy && !copy->isEnabled(),"missing pairing controls or empty copy enabled");
 pairing->setCode("ABCD-EFGH"); app.processEvents();
 check(pairing->isVisible() && code->text()=="ABCD-EFGH" && code->font().pointSize()>=20 && code->font().bold(),"pairing code is not prominent");
 check(copy->isEnabled(),"copy unavailable");
 copy->click();
 check(QApplication::clipboard()->text()=="ABCD-EFGH" && copy->text()=="Copied!","copy must contain only the displayed pairing code");
 pairing->setCode("JKLM-NPQR");
 check(copy->text()=="Copy code" && code->text()=="JKLM-NPQR","new pairing did not reset feedback");
 copy->click();
 check(QApplication::clipboard()->text()=="JKLM-NPQR","copy reused old code");
 pairing->setCode({});
 check(pairing->isHidden() && !copy->isEnabled() && code->text().isEmpty(),"completed pairing left a stale code");
 qInfo("PASS: staged downloads, rollback, user-file preservation, local edits, CAS base, release isolation, unsafe paths, dialog render, pairing code visibility and copy");
}
