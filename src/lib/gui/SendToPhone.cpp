/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SendToPhone.h"

#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QUuid>

namespace {

//! Must match the core: <staging root>/../outbox (fileshare/Platform*.cpp).
QString outboxDir()
{
#if defined(Q_OS_WIN)
  return QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA")) + QStringLiteral("/MKF/outbox");
#else
  return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/MKF/outbox");
#endif
}

} // namespace

bool requestSendToPhone(const QStringList &files)
{
  if (files.isEmpty())
    return false;
  const QString folder = outboxDir();
  if (!QDir().mkpath(folder))
    return false;

  QStringList absolute;
  for (const auto &file : files)
    absolute.append(QDir::fromNativeSeparators(QFileInfo(file).absoluteFilePath()));
  QJsonObject request;
  request[QStringLiteral("files")] = QJsonArray::fromStringList(absolute);

  // write under another name and rename, so the core never reads half a file
  const QString name = QUuid::createUuid().toString(QUuid::Id128);
  const QString temporary = QDir(folder).filePath(name + QStringLiteral(".tmp"));
  QFile file(temporary);
  if (!file.open(QIODevice::WriteOnly))
    return false;
  file.write(QJsonDocument(request).toJson(QJsonDocument::Compact));
  file.close();
  return QFile::rename(temporary, QDir(folder).filePath(name + QStringLiteral(".json")));
}
