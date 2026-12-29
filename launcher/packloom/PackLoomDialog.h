// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QDialog>
#include <QJsonObject>
#include <QString>
#include <functional>
class QComboBox;
class QLabel;
class QPushButton;
class QNetworkAccessManager;
class QTimer;
namespace PackLoom {
// Only the human-readable pairing code is displayed and copied, never the device token.
class PairingCodeWidget : public QWidget {
public:
    explicit PairingCodeWidget(QWidget* parent = nullptr);
    void setCode(const QString& code);
private:
    QLabel* codeLabel;
    QPushButton* copyButton;
};
class Dialog : public QDialog {
public:
    explicit Dialog(const QString& instancesDir, std::function<bool(const QString&)> instanceRunning,
                    QWidget* parent = nullptr);
    void reject() override;
private:
    QString root;
    std::function<bool(const QString&)> running;
    QNetworkAccessManager* network;
    QComboBox *projects, *channel;
    QLabel *account, *status;
    PairingCodeWidget* pairingCode;
    QPushButton *connectButton, *refreshButton, *installButton, *pushButton, *publishButton, *disconnectButton;
    QTimer* poll;
    QString deviceCode;
    bool busy=false;
    void updateButtons();
    QJsonObject selected() const;
    void guard(const std::function<void()>& operation);
    QJsonObject request(const QString& method,const QString& path,const QJsonObject& body,bool authorized,QString& error);
    bool fetchFile(const QJsonObject& item,const QString& dest,QString& error);
    void startLogin();
    void pollLogin();
    void refresh();
    void install();
    void push();
    void publish();
    void disconnectAccount();
};
}
