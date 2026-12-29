// SPDX-License-Identifier: GPL-3.0-only
#include "PackLoomDialog.h"
#include "PackLoomSync.h"
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFont>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace PackLoom {
namespace {
QString sessionToken; // Preview deliberately keeps authorization in memory only.
QString accountName;
const QString base="https://packloom.dev";
QString endpoint(const QString& id,const QString& sub){return "/projects/"+QString::fromLatin1(QUrl::toPercentEncoding(id))+"/"+sub;}
QString errorText(const QJsonObject& body,int status){return body.value("error").toString("HTTP "+QString::number(status));}
}
PairingCodeWidget::PairingCodeWidget(QWidget* parent) : QWidget(parent)
{
    setObjectName("packloomPairingCode");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 8, 0, 8);
    auto* instruction = new QLabel(tr("Enter this code on the PackLoom website:"), this);
    instruction->setWordWrap(true);
    layout->addWidget(instruction);
    auto* row = new QHBoxLayout;
    codeLabel = new QLabel(this);
    codeLabel->setObjectName("packloomUserCode");
    codeLabel->setAccessibleName(tr("PackLoom pairing code"));
    codeLabel->setTextFormat(Qt::PlainText);
    codeLabel->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    codeLabel->setAlignment(Qt::AlignCenter);
    auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(22);
    font.setBold(true);
    codeLabel->setFont(font);
    codeLabel->setStyleSheet("QLabel { background-color: palette(highlight); color: palette(highlighted-text); border-radius: 6px; padding: 8px 14px; }");
    copyButton = new QPushButton(tr("Copy code"), this);
    copyButton->setObjectName("packloomCopyCode");
    copyButton->setAutoDefault(false);
    copyButton->setToolTip(tr("Copy the pairing code to your clipboard"));
    row->addWidget(codeLabel, 1);
    row->addWidget(copyButton);
    layout->addLayout(row);
    connect(copyButton, &QPushButton::clicked, this, [this] {
        if (codeLabel->text().isEmpty())
            return;
        QApplication::clipboard()->setText(codeLabel->text());
        copyButton->setText(tr("Copied!"));
    });
    setCode({});
}

void PairingCodeWidget::setCode(const QString& code)
{
    codeLabel->setText(code);
    copyButton->setText(tr("Copy code"));
    copyButton->setEnabled(!code.isEmpty());
    setVisible(!code.isEmpty());
}

Dialog::Dialog(const QString& instancesDir,std::function<bool(const QString&)> instanceRunning,QWidget* parent)
    : QDialog(parent),root(instancesDir),running(std::move(instanceRunning)) {
    setWindowTitle(tr("PackLoom projects"));
    resize(620,380);
    network=new QNetworkAccessManager(this);
    auto* layout=new QVBoxLayout(this);
    auto* heading=new QLabel(tr("PackLoom Launcher · Preview"));heading->setStyleSheet("font-weight:bold;font-size:18px");
    layout->addWidget(heading);
    auto* intro=new QLabel(tr("Connect your PackLoom account separately from your Minecraft account. Development instances pull workspace changes; player instances install published releases only."));
    intro->setWordWrap(true);layout->addWidget(intro);
    account=new QLabel; account->setTextFormat(Qt::PlainText);layout->addWidget(account);
    auto* accountRow=new QHBoxLayout;
    connectButton=new QPushButton(tr("Connect PackLoom"));disconnectButton=new QPushButton(tr("Disconnect"));
    refreshButton=new QPushButton(tr("Refresh projects"));
    accountRow->addWidget(connectButton);accountRow->addWidget(disconnectButton);accountRow->addWidget(refreshButton);layout->addLayout(accountRow);
    pairingCode = new PairingCodeWidget(this); layout->addWidget(pairingCode);
    auto* form=new QFormLayout;
    projects=new QComboBox;
    channel=new QComboBox;
    form->addRow(tr("Project"),projects);form->addRow(tr("Channel"),channel);layout->addLayout(form);
    auto* actions=new QHBoxLayout;
    installButton=new QPushButton(tr("Install / Pull update"));pushButton=new QPushButton(tr("Push config changes"));publishButton=new QPushButton(tr("Publish release"));
    actions->addWidget(installButton);actions->addWidget(pushButton);actions->addWidget(publishButton);layout->addLayout(actions);
    status=new QLabel;status->setTextFormat(Qt::PlainText);status->setWordWrap(true);layout->addWidget(status,1);
    auto* close=new QPushButton(tr("Close"));layout->addWidget(close);
    connect(close,&QPushButton::clicked,this,&Dialog::reject);
    connect(connectButton,&QPushButton::clicked,this,[this]{guard([this]{startLogin();});});
    connect(disconnectButton,&QPushButton::clicked,this,[this]{guard([this]{disconnectAccount();});});
    connect(refreshButton,&QPushButton::clicked,this,[this]{guard([this]{refresh();});});
    connect(installButton,&QPushButton::clicked,this,[this]{guard([this]{install();});});
    connect(pushButton,&QPushButton::clicked,this,[this]{guard([this]{push();});});
    connect(publishButton,&QPushButton::clicked,this,[this]{guard([this]{publish();});});
    connect(projects,&QComboBox::currentIndexChanged,this,[this](int){
        channel->clear();auto p=selected();
        if(p.value("canEdit").toBool())channel->addItem(tr("Development workspace"),"workspace");
        if(p.value("release").isObject())channel->addItem(tr("Published releases"),"release");
        updateButtons();
    });
    connect(channel,&QComboBox::currentIndexChanged,this,[this](int){updateButtons();});
    poll=new QTimer(this);poll->setInterval(5000);
    connect(poll,&QTimer::timeout,this,[this]{if(!busy)guard([this]{pollLogin();});});
    updateButtons();
    if(!sessionToken.isEmpty())QTimer::singleShot(0,this,[this]{guard([this]{refresh();});});
}
void Dialog::reject(){if(!busy)QDialog::reject();}
void Dialog::guard(const std::function<void()>& operation){
    if(busy)return;
    busy=true;updateButtons();operation();busy=false;updateButtons();
}
QJsonObject Dialog::selected() const { return projects->currentData().toJsonObject(); }
void Dialog::updateButtons(){
    const bool authorized=!sessionToken.isEmpty();auto p=selected();
    account->setText(authorized?tr("Connected as %1 (this launcher session)").arg(accountName):tr("Not connected"));
    connectButton->setEnabled(!busy&&!authorized);
    refreshButton->setEnabled(!busy&&authorized);disconnectButton->setEnabled(!busy&&authorized);
    projects->setEnabled(!busy&&authorized);channel->setEnabled(!busy&&authorized);
    installButton->setEnabled(!busy&&authorized&&channel->count()>0);
    pushButton->setEnabled(!busy&&authorized&&p.value("canEdit").toBool()&&channel->currentData().toString()=="workspace");
    publishButton->setEnabled(!busy&&authorized&&p.value("canPublish").toBool());
}
QJsonObject Dialog::request(const QString& method,const QString& path,const QJsonObject& body,bool authorized,QString& error){
    error.clear();
    QNetworkRequest req(QUrl(base+"/api/launcher"+path));
    req.setRawHeader("Accept","application/json");
    req.setRawHeader("User-Agent","PackLoomLauncher-preview/1");
    req.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    if(authorized)req.setRawHeader("Authorization","Bearer "+sessionToken.toUtf8());
    QNetworkReply* reply=network->sendCustomRequest(req,method.toLatin1(),method=="POST"?QJsonDocument(body).toJson(QJsonDocument::Compact):QByteArray{});
    QEventLoop loop;QTimer timeout;timeout.setSingleShot(true);
    QByteArray bytes; bool tooLarge=false;
    connect(reply,&QIODevice::readyRead,&loop,[&]{
        bytes+=reply->readAll();if(bytes.size()>32*1024*1024){tooLarge=true;reply->abort();}
    });
    connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
    connect(&timeout,&QTimer::timeout,reply,&QNetworkReply::abort);
    timeout.start(60000);loop.exec();timeout.stop();bytes+=reply->readAll();
    const int code=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto doc=QJsonDocument::fromJson(bytes);
    if(tooLarge)error="PackLoom response exceeds preview limit";
    else if(code<200||code>=300||reply->error()!=QNetworkReply::NoError)error=errorText(doc.object(),code);
    else if(!doc.isObject())error="Invalid PackLoom response";
    if(authorized&&code==401){sessionToken.clear();accountName.clear();projects->clear();}
    reply->deleteLater();
    return error.isEmpty()?doc.object():QJsonObject{};
}
void Dialog::startLogin(){
    // Restarting the flow must not leave the old code visible or polling active.
    poll->stop();deviceCode.clear();pairingCode->setCode({});
    QString err;auto result=request("POST","/device/start",{},false,err);
    if(!err.isEmpty()){status->setText(err);return;}
    const auto newDeviceCode=result.value("deviceCode").toString();
    const auto userCode=result.value("userCode").toString();
    if(newDeviceCode.isEmpty()||userCode.isEmpty()){status->setText("Invalid device response");return;}
    deviceCode=newDeviceCode;
    pairingCode->setCode(userCode);
    // Fixed trusted origin, never an arbitrary URL returned by an API.
    QDesktopServices::openUrl(QUrl(base+"/launcher/connect"));poll->start();
    status->setText(tr("Waiting for browser approval. Sign into your PackLoom account and enter the displayed code."));
}
void Dialog::pollLogin(){
    poll->stop();if(deviceCode.isEmpty())return;
    QString err;auto result=request("POST","/device/poll",{{"deviceCode",deviceCode}},false,err);
    if(!err.isEmpty()){status->setText(err);deviceCode.clear();pairingCode->setCode({});return;}
    if(result.value("status").toString()=="pending"){poll->start();return;}
    if(result.value("status").toString()!="authorized"||result.value("token").toString().isEmpty()){status->setText(tr("Unexpected authorization response"));deviceCode.clear();pairingCode->setCode({});return;}
    sessionToken=result.value("token").toString();accountName=result.value("user").toObject().value("name").toString();
    deviceCode.clear();pairingCode->setCode({});refresh();
}
void Dialog::refresh(){
    QString err;auto result=request("GET","/projects",{},true,err);
    if(!err.isEmpty()){status->setText(err);return;}
    projects->clear();
    for(const auto& item:result.value("projects").toArray()){
        auto p=item.toObject();projects->addItem(p.value("name").toString()+" ["+p.value("role").toString()+"]",p);
    }
    status->setText(projects->count()?tr("Select a project and channel. Install, pull, push, or publish."):tr("No accessible projects or published releases."));
}
bool Dialog::fetchFile(const QJsonObject& item,const QString& dest,QString& error){
    auto raw=item.value("downloadUrl").toString();
    const qint64 expected=item.value("size").toInteger(-1);
    if(expected<0){error="Missing download size";return false;}
    if(!trustedDownload(raw)){
        const auto browser=QUrl(item.value("browserUrl").toString());
        if(browser.scheme()=="https"&&browser.userInfo().isEmpty()&&QStringList{"www.curseforge.com","curseforge.com","modrinth.com"}.contains(browser.host())){
            if(QMessageBox::question(this,tr("Manual provider download"),tr("The file %1 requires manual download. Open the provider's page?").arg(item.value("name").toString()))==QMessageBox::Yes)
                QDesktopServices::openUrl(browser);
        }
        auto file=QFileDialog::getOpenFileName(this,tr("Choose the exact downloaded file for %1").arg(item.value("name").toString()));
        if(file.isEmpty()||QFileInfo(file).size()!=expected||!QFile::copy(file,dest)){error="Manual download not supplied or wrong size";return false;}
        return true; // Engine verifies actual SHA1 before touching the instance.
    }
    QFile out(dest);
    if(!out.open(QIODevice::WriteOnly|QIODevice::NewOnly)){error="Cannot stage download";return false;}
    QNetworkRequest req{QUrl(raw)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    req.setRawHeader("User-Agent","PackLoomLauncher-preview/1");
    auto* reply=network->get(req);
    QEventLoop loop;QTimer timeout;timeout.setSingleShot(true);qint64 received=0;bool writeFailed=false;
    auto read=[&]{auto bytes=reply->readAll();received+=bytes.size();if(received>expected||out.write(bytes)!=bytes.size()){writeFailed=true;reply->abort();}};
    connect(reply,&QIODevice::readyRead,&loop,read);
    connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
    connect(&timeout,&QTimer::timeout,reply,&QNetworkReply::abort);
    timeout.start(180000);loop.exec();timeout.stop();read();out.close();
    const bool ok=!writeFailed&&received==expected&&reply->error()==QNetworkReply::NoError&&reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()==200;
    reply->deleteLater();if(!ok)error="Provider download failed or was incomplete: "+item.value("name").toString();
    return ok;
}
void Dialog::install(){
    auto p=selected();auto id=p.value("id").toString(),mode=channel->currentData().toString();
    QString err;QJsonObject snapshot;
    if(mode=="workspace")snapshot=request("GET",endpoint(id,"workspace"),{},true,err);
    else if(mode=="release"){
        auto list=request("GET",endpoint(id,"releases"),{},true,err);
        if(!err.isEmpty()){status->setText(err);return;}
        QStringList labels,ids;
        for(const auto& value:list.value("releases").toArray()){
            auto release=value.toObject();ids.append(release.value("id").toString());labels.append(release.value("version").toString()+" · "+release.value("createdAt").toString().left(10));
        }
        if(labels.isEmpty()){status->setText(tr("No published release"));return;}
        bool ok=false;auto choice=QInputDialog::getItem(this,tr("Choose release"),tr("Newest first; selecting an older release rolls back managed files."),labels,0,false,&ok);
        if(!ok)return;
        snapshot=request("GET",endpoint(id,"releases/"+ids.at(labels.indexOf(choice))),{},true,err);
    }else return;
    if(!err.isEmpty()){status->setText(err);return;}
    auto project=snapshot.value("project").toObject();
    auto instance=instanceId(project,mode);
    if(instance.isEmpty()||project.value("id").toString()!=id){status->setText("Invalid project snapshot");return;}
    if(running(instance)){status->setText(tr("Close this Minecraft instance before updating."));return;}
    auto detail=tr("Install %1 %2 (%3 %4). %5 config files and %6 provider files will be checked. The launcher will not remove worlds or personal files.").arg(project.value("name").toString(),project.value("version").toString(),project.value("loader").toString(),project.value("mcVersion").toString()).arg(snapshot.value("files").toArray().size()).arg(snapshot.value("mods").toArray().size());
    if(mode=="release")detail+="\n\n"+snapshot.value("release").toObject().value("changelog").toString().left(2000);
    if(QMessageBox::question(this,tr("Review pack installation"),detail)!=QMessageBox::Yes)return;
    status->setText(tr("Staging and verifying files…"));
    if(syncInstance(QDir(root).filePath(instance),snapshot,mode,[this](const QJsonObject& item,const QString& path,QString& e){return fetchFile(item,path,e);},err))
        status->setText(tr("Instance ready. Close this dialog and launch the new instance from the main window."));
    else status->setText(err);
}
void Dialog::push(){
    auto p=selected();auto id=instanceId(p,"workspace");
    if(id.isEmpty()||running(id)){status->setText(tr("Close the development instance first."));return;}
    const auto dir=QDir(root).filePath(id);
    QString err;const auto state=loadState(dir,err);
    if(!err.isEmpty()){status->setText(err);return;}
    const auto changes=pendingChanges(dir,state,err);
    if(!err.isEmpty()){status->setText(err);return;}
    if(changes.isEmpty()){status->setText(tr("No changed tracked text configs. Local deletes are never pushed."));return;}
    QDialog review(this);review.setWindowTitle(tr("Review changes to push"));review.resize(480,360);
    auto* layout=new QVBoxLayout(&review);layout->addWidget(new QLabel(tr("Select changed text config files to send to the team workspace.")));
    auto* list=new QListWidget;layout->addWidget(list,1);
    for(const auto& value:changes){auto c=value.toObject();auto* row=new QListWidgetItem(c.value("path").toString(),list);row->setFlags(row->flags()|Qt::ItemIsUserCheckable);row->setCheckState(Qt::Unchecked);}
    auto* comment=new QLineEdit;comment->setPlaceholderText(tr("Commit message"));comment->setMaxLength(160);layout->addWidget(comment);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&review,&QDialog::accept);connect(buttons,&QDialogButtonBox::rejected,&review,&QDialog::reject);
    if(review.exec()!=QDialog::Accepted)return;
    QJsonArray selectedChanges;
    for(int i=0;i<list->count();++i)if(list->item(i)->checkState()==Qt::Checked)selectedChanges.append(changes.at(i));
    if(selectedChanges.isEmpty()||comment->text().trimmed().isEmpty()){status->setText(tr("Select files and enter a commit message."));return;}
    auto result=request("POST",endpoint(p.value("id").toString(),"push"),{{"message",comment->text().trimmed()},{"changes",selectedChanges}},true,err);
    if(!err.isEmpty()){status->setText(err);return;}
    auto acknowledged=result.value("updated").toArray();
    // Never adopt unexpected server state after a partial failure or malformed response.
    if(acknowledged.size()!=selectedChanges.size()){status->setText(tr("Unexpected push response. Pull/reconcile before retrying."));return;}
    for(const auto& v:selectedChanges){auto c=v.toObject();bool match=false;auto hash=QString::fromLatin1(QCryptographicHash::hash(c.value("content").toString().toUtf8(),QCryptographicHash::Sha256).toHex());
        for(const auto& a:acknowledged){auto item=a.toObject();if(item.value("path")==c.value("path")&&item.value("sha256").toString()==hash)match=true;}
        if(!match){status->setText(tr("Unexpected push hash. Pull/reconcile before retrying."));return;}
    }
    if(!acceptPush(dir,state,acknowledged,err)){status->setText(tr("Server saved changes, but local state needs a pull: %1").arg(err));return;}
    status->setText(tr("Pushed %1 selected config files.").arg(acknowledged.size()));
}
void Dialog::publish(){
    auto p=selected();QString err;auto snapshot=request("GET",endpoint(p.value("id").toString(),"workspace"),{},true,err);
    if(!err.isEmpty()){status->setText(err);return;}
    bool ok=false;auto version=QInputDialog::getText(this,tr("Publish release"),tr("Unique release version"),QLineEdit::Normal,p.value("version").toString(),&ok).trimmed();
    if(!ok||version.isEmpty())return;
    auto changelog=QInputDialog::getMultiLineText(this,tr("Publish release"),tr("Release notes"),{},&ok);
    if(!ok)return;
    if(QMessageBox::question(this,tr("Publish immutable release"),tr("Publish the current SERVER workspace as release %1 for players? This includes server-tracked pack configs. Local edits not yet pushed are excluded. This release cannot be overwritten.").arg(version))!=QMessageBox::Yes)return;
    auto result=request("POST",endpoint(p.value("id").toString(),"releases"),{{"version",version},{"changelog",changelog},{"revision",snapshot.value("revision")}},true,err);
    if(!err.isEmpty()){status->setText(err);return;}
    refresh();status->setText(tr("Published %1 for players.").arg(result.value("version").toString()));
}
void Dialog::disconnectAccount(){
    QString err;request("DELETE","/session",{},true,err);
    if(!err.isEmpty()&&!sessionToken.isEmpty()){status->setText(tr("Server revocation failed. Retry while connected: %1").arg(err));return;}
    sessionToken.clear();accountName.clear();projects->clear();channel->clear();
    status->setText(tr("Disconnected and launcher authorization revoked."));
}
}
