/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Transfer.h"

#include "base/Log.h"
#include "fileshare/Conn.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <memory>

namespace deskflow::fileshare {

namespace {

constexpr qint64 kChunkSize = 1024 * 1024;

QString topLevelName(const QFileInfo &info)
{
  QString name = info.fileName();
  if (name.isEmpty()) {
    // a drive or volume root, e.g. "C:/"
    name = QDir::toNativeSeparators(info.absoluteFilePath());
    name.remove(QLatin1Char(':')).remove(QLatin1Char('\\')).remove(QLatin1Char('/'));
    if (name.isEmpty())
      name = QStringLiteral("root");
  }
  return name;
}

} // namespace

qint64 Manifest::totalBytes() const
{
  qint64 total = 0;
  for (const auto &entry : entries)
    total += entry.dir ? 0 : entry.size;
  return total;
}

int Manifest::fileCount() const
{
  return static_cast<int>(std::count_if(entries.begin(), entries.end(), [](const auto &e) { return !e.dir; }));
}

QJsonArray Manifest::toJson() const
{
  QJsonArray array;
  for (const auto &entry : entries) {
    QJsonObject object;
    object[QStringLiteral("p")] = entry.path;
    object[QStringLiteral("s")] = entry.size;
    object[QStringLiteral("d")] = entry.dir;
    object[QStringLiteral("m")] = entry.mtime;
    array.append(object);
  }
  return array;
}

bool Manifest::fromJson(const QJsonArray &array, Manifest &manifest)
{
  manifest.entries.clear();
  for (const auto &value : array) {
    const auto object = value.toObject();
    ManifestEntry entry;
    entry.path = object.value(QStringLiteral("p")).toString();
    entry.size = object.value(QStringLiteral("s")).toInteger();
    entry.dir = object.value(QStringLiteral("d")).toBool();
    entry.mtime = object.value(QStringLiteral("m")).toInteger();
    if (entry.path.isEmpty() || entry.size < 0)
      return false;
    manifest.entries.append(entry);
  }
  return true;
}

bool Manifest::sameAs(const Manifest &other) const
{
  if (entries.size() != other.entries.size())
    return false;
  for (qsizetype i = 0; i < entries.size(); ++i) {
    const auto &a = entries.at(i);
    const auto &b = other.entries.at(i);
    if (a.path != b.path || a.size != b.size || a.dir != b.dir)
      return false;
  }
  return true;
}

Manifest buildManifest(const QStringList &topLevelPaths)
{
  Manifest manifest;
  QSet<QString> usedNames;

  for (const auto &path : topLevelPaths) {
    QFileInfo info(path);
    if (info.isSymLink())
      info = QFileInfo(info.symLinkTarget());
    if (!info.exists())
      continue;

    // avoid two top level items with the same name
    QString name = topLevelName(info);
    const QString baseName = name;
    for (int n = 2; usedNames.contains(name.toLower()); ++n)
      name = QStringLiteral("%1 (%2)").arg(baseName).arg(n);
    usedNames.insert(name.toLower());

    if (!info.isDir()) {
      manifest.entries.append({name, info.size(), false, info.lastModified().toSecsSinceEpoch()});
      manifest.sources.append(info.absoluteFilePath());
      continue;
    }

    manifest.entries.append({name, 0, true, info.lastModified().toSecsSinceEpoch()});
    manifest.sources.append(info.absoluteFilePath());

    QList<QPair<QString, QFileInfo>> children;
    const QDir root(info.absoluteFilePath());
    QDirIterator it(
        info.absoluteFilePath(),
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot | QDir::NoSymLinks,
        QDirIterator::Subdirectories
    );
    while (it.hasNext()) {
      it.next();
      const QFileInfo child = it.fileInfo();
#if defined(Q_OS_MACOS)
      // Finder's folder view settings mean nothing on the other computer
      if (child.fileName() == QStringLiteral(".DS_Store"))
        continue;
#endif
      children.append({root.relativeFilePath(child.absoluteFilePath()), child});
    }
    std::sort(children.begin(), children.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &[relative, child] : children) {
      manifest.entries.append(
          {name + QLatin1Char('/') + relative, child.isDir() ? 0 : child.size(), child.isDir(),
           child.lastModified().toSecsSinceEpoch()}
      );
      manifest.sources.append(child.absoluteFilePath());
    }
  }
  return manifest;
}

bool sendStream(Conn &conn, const QStringList &topLevelPaths, int index, qint64 offset)
{
  const Manifest manifest = buildManifest(topLevelPaths);
  if (manifest.entries.isEmpty()) {
    QJsonObject header;
    header[QStringLiteral("ok")] = false;
    header[QStringLiteral("err")] = QStringLiteral("os arquivos copiados não existem mais");
    conn.writeLine(QJsonDocument(header).toJson(QJsonDocument::Compact));
    return false;
  }

  QJsonObject header;
  header[QStringLiteral("ok")] = true;
  header[QStringLiteral("files")] = manifest.toJson();
  if (!conn.writeLine(QJsonDocument(header).toJson(QJsonDocument::Compact)))
    return false;

  std::unique_ptr<char[]> buffer(new char[kChunkSize]);
  for (qsizetype i = std::max(0, index); i < manifest.entries.size(); ++i) {
    const auto &entry = manifest.entries.at(i);
    if (entry.dir)
      continue;

    QFile file(manifest.sources.at(i));
    if (!file.open(QIODevice::ReadOnly)) {
      LOG_WARN("file share: cannot read %s", qPrintable(file.fileName()));
      return false; // the receiver notices the short stream
    }
    qint64 remaining = entry.size;
    if (i == index && offset > 0) {
      if (!file.seek(offset))
        return false;
      remaining -= offset;
    }
    while (remaining > 0) {
      const qint64 n = file.read(buffer.get(), std::min(remaining, kChunkSize));
      if (n <= 0) {
        LOG_WARN("file share: %s changed while being sent", qPrintable(file.fileName()));
        return false;
      }
      if (!conn.writeAll(buffer.get(), n))
        return false;
      remaining -= n;
    }
  }
  return true;
}

QString sanitizeComponent(const QString &component)
{
  QString result;
  result.reserve(component.size());
  for (const QChar c : component) {
#if defined(Q_OS_WIN)
    static const QString invalid = QStringLiteral("<>:\"/\\|?*");
    if (c.unicode() < 0x20 || invalid.contains(c))
      result.append(QLatin1Char('_'));
    else
      result.append(c);
#else
    if (c.unicode() == 0 || c == QLatin1Char('/'))
      result.append(QLatin1Char('_'));
    else
      result.append(c);
#endif
  }
#if defined(Q_OS_WIN)
  while (result.endsWith(QLatin1Char(' ')) || result.endsWith(QLatin1Char('.')))
    result.chop(1);
  static const QStringList reserved = {
      QStringLiteral("CON"),  QStringLiteral("PRN"),  QStringLiteral("AUX"),  QStringLiteral("NUL"),
      QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
      QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
      QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
      QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
      QStringLiteral("LPT8"), QStringLiteral("LPT9"), QStringLiteral("CONIN$"), QStringLiteral("CONOUT$")
  };
  if (reserved.contains(result.section(QLatin1Char('.'), 0, 0).toUpper()))
    result.prepend(QLatin1Char('_'));
#endif
  if (result.isEmpty() || result == QStringLiteral(".") || result == QStringLiteral(".."))
    result = QStringLiteral("_");
  return result;
}

ReceiveResult receiveStream(Conn &conn, ReceiveJob &job)
{
  auto fail = [&job](const QString &message) {
    std::scoped_lock lock(job.resultMutex);
    job.error = message;
    return ReceiveResult::Failed;
  };

  QByteArray line;
  if (!conn.readLine(line, 120000))
    return ReceiveResult::Retry;
  const QJsonObject header = QJsonDocument::fromJson(line).object();
  if (!header.value(QStringLiteral("ok")).toBool()) {
    const QString message = header.value(QStringLiteral("err")).toString();
    return fail(message.isEmpty() ? QStringLiteral("o outro computador recusou a cópia") : message);
  }

  Manifest manifest;
  if (!Manifest::fromJson(header.value(QStringLiteral("files")).toArray(), manifest) || manifest.entries.isEmpty())
    return fail(QStringLiteral("lista de arquivos inválida"));

  if (job.haveManifest) {
    if (!manifest.sameAs(job.manifest))
      return fail(QStringLiteral("os arquivos mudaram durante a cópia"));
  } else {
    job.manifest = manifest;
    job.haveManifest = true;
    job.bytesTotal = manifest.totalBytes();
    job.filesTotal = manifest.fileCount();

    // map every remote path to a safe local path inside the staging folder
    const QDir staging(job.stagingDir);
    for (const auto &entry : manifest.entries) {
      QStringList parts;
      for (const auto &part : entry.path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        parts.append(sanitizeComponent(part));
      if (parts.isEmpty())
        return fail(QStringLiteral("nome de arquivo inválido"));
      const QString local = staging.absoluteFilePath(parts.join(QLatin1Char('/')));
      job.localPaths.append(local);
      if (parts.size() == 1) {
        std::scoped_lock lock(job.resultMutex);
        job.topLevel.append(QDir::toNativeSeparators(local));
        if (job.firstName.isEmpty())
          job.firstName = parts.first();
      }
    }
  }

  std::unique_ptr<char[]> buffer(new char[kChunkSize]);
  while (job.index < job.manifest.entries.size()) {
    if (job.cancelled)
      return fail(QStringLiteral("cancelado"));

    const auto &entry = job.manifest.entries.at(job.index);
    const QString &local = job.localPaths.at(job.index);

    if (entry.dir) {
      if (!QDir().mkpath(local))
        return fail(QStringLiteral("não foi possível criar a pasta %1").arg(QDir::toNativeSeparators(local)));
      ++job.index;
      job.offset = 0;
      continue;
    }

    QDir().mkpath(QFileInfo(local).absolutePath());
    QFile file(local);
    if (job.offset > 0) {
      if (!file.open(QIODevice::ReadWrite) || file.size() < job.offset || !file.resize(job.offset) ||
          !file.seek(job.offset))
        return fail(QStringLiteral("não foi possível retomar %1").arg(QDir::toNativeSeparators(local)));
    } else if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return fail(QStringLiteral("não foi possível gravar %1").arg(QDir::toNativeSeparators(local)));
    }

    qint64 remaining = entry.size - job.offset;
    while (remaining > 0) {
      if (job.cancelled)
        return fail(QStringLiteral("cancelado"));
      const auto n = conn.readSome(buffer.get(), std::min(remaining, kChunkSize), 60000);
      if (n <= 0)
        return ReceiveResult::Retry;
      if (file.write(buffer.get(), n) != n)
        return fail(QStringLiteral("erro ao gravar %1 (disco cheio?)").arg(QDir::toNativeSeparators(local)));
      remaining -= n;
      job.offset += n;
      job.bytesDone += n;
    }
    file.close();
    if (entry.mtime > 0) {
      if (file.open(QIODevice::ReadWrite)) {
        file.setFileTime(QDateTime::fromSecsSinceEpoch(entry.mtime), QFileDevice::FileModificationTime);
        file.close();
      }
    }
    ++job.filesDone;
    ++job.index;
    job.offset = 0;
  }
  return ReceiveResult::Done;
}

} // namespace deskflow::fileshare
