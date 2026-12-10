/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QJsonArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <mutex>

namespace deskflow::fileshare {

class Conn;

struct ManifestEntry
{
  QString path; //!< relative path, '/' separated
  qint64 size = 0;
  bool dir = false;
  qint64 mtime = 0; //!< seconds since epoch
};

struct Manifest
{
  QList<ManifestEntry> entries;
  QStringList sources; //!< absolute source path of each entry (sender side only)

  qint64 totalBytes() const;
  int fileCount() const;
  QJsonArray toJson() const;
  static bool fromJson(const QJsonArray &array, Manifest &manifest);
  bool sameAs(const Manifest &other) const;
};

//! Expands the copied files and folders into a flat list of entries.
Manifest buildManifest(const QStringList &topLevelPaths);

//! Sends the stream header and data, starting at entry `index`, byte `offset`.
bool sendStream(Conn &conn, const QStringList &topLevelPaths, int index, qint64 offset);

//! Shared state of one download, read by the UI thread while a worker thread writes it.
struct ReceiveJob
{
  QString offerId;
  QString stagingDir;
  std::atomic<qint64> bytesDone{0};
  std::atomic<qint64> bytesTotal{0};
  std::atomic<int> filesDone{0};
  std::atomic<int> filesTotal{0};
  std::atomic<bool> cancelled{false};

  // owned by the worker thread
  Manifest manifest;
  bool haveManifest = false;
  QStringList localPaths;
  int index = 0;
  qint64 offset = 0;

  std::mutex resultMutex;
  QString error;           //!< set on failure
  QStringList topLevel;    //!< absolute staged paths of the top level items, set on success
  QString firstName;       //!< name of the first top level item, for the UI
  Conn *activeConn = nullptr; //!< connection in use, closed on cancel (guarded by resultMutex)
};

enum class ReceiveResult
{
  Done,
  Retry, //!< network problem, can be resumed with job.index / job.offset
  Failed
};

ReceiveResult receiveStream(Conn &conn, ReceiveJob &job);

//! Makes a path component safe to create on this computer.
QString sanitizeComponent(const QString &component);

} // namespace deskflow::fileshare
