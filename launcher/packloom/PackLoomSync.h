// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>

namespace PackLoom {
using FetchFile = std::function<bool(const QJsonObject&, const QString&, QString&)>;
QString instanceId(const QJsonObject& project, const QString& channel);
bool syncInstance(const QString& instanceRoot, const QJsonObject& snapshot, const QString& channel,
                  const FetchFile& fetch, QString& error);
QJsonObject loadState(const QString& instanceRoot, QString& error);
QJsonArray pendingChanges(const QString& instanceRoot, const QJsonObject& state, QString& error);
bool acceptPush(const QString& instanceRoot, const QJsonObject& state, const QJsonArray& acknowledged, QString& error);
bool safePath(const QString& path);
bool trustedDownload(const QString& url);
}

