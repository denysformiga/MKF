/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// Self test for the file transfer layer: TLS with fingerprint checks, a folder
// tree with a large file, and resuming after the connection drops.
// Usage: fileshare-selftest <work dir> [large file MiB]

#include "arch/Arch.h"
#include "base/Log.h"
#include "fileshare/Conn.h"
#include "fileshare/Transfer.h"
#include "net/FingerprintDatabase.h"
#include "net/SecureUtils.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTextStream>

#include <openssl/pem.h>
#include <openssl/x509.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

using namespace deskflow::fileshare;

namespace {

int g_failures = 0;

void check(bool ok, const QString &what)
{
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
  std::fflush(stdout);
  if (!ok)
    ++g_failures;
}

void writeRandomFile(const QString &path, qint64 size)
{
  QDir().mkpath(QFileInfo(path).absolutePath());
  QFile file(path);
  file.open(QIODevice::WriteOnly);
  QByteArray block(1024 * 1024, Qt::Uninitialized);
  auto *rng = QRandomGenerator::global();
  qint64 left = size;
  while (left > 0) {
    rng->fillRange(reinterpret_cast<quint32 *>(block.data()), block.size() / 4);
    const qint64 n = std::min<qint64>(left, block.size());
    file.write(block.constData(), n);
    left -= n;
  }
}

QByteArray treeHash(const QString &root)
{
  QStringList entries;
  QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    it.next();
    entries.append(QDir(root).relativeFilePath(it.filePath()));
  }
  entries.sort();
  QCryptographicHash hash(QCryptographicHash::Sha256);
  for (const auto &entry : entries) {
    hash.addData(entry.toUtf8());
    QFile file(QDir(root).filePath(entry));
    if (QFileInfo(file).isFile() && file.open(QIODevice::ReadOnly))
      hash.addData(&file);
  }
  return hash.result().toHex();
}

QByteArray certFingerprintLine(const QString &pemPath)
{
  QFile file(pemPath);
  file.open(QIODevice::ReadOnly);
  const QByteArray pem = file.readAll();
  BIO *bio = BIO_new_mem_buf(pem.constData(), int(pem.size()));
  X509 *cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  const auto fingerprint = deskflow::sslCertFingerprint(cert, QCryptographicHash::Sha256);
  X509_free(cert);
  return fingerprint.toDbLine().toUtf8();
}

struct Server
{
  Listener listener;
  std::thread thread;
  QStringList files;
  std::atomic<qint64> dropAfter{-1}; // close the first stream after this many bytes

  void run()
  {
    thread = std::thread([this] {
      while (!listener.isClosed()) {
        auto conn = listener.accept(200);
        if (!conn)
          continue;
        QByteArray line;
        if (!conn->readLine(line, 5000))
          continue;
        const auto request = QJsonDocument::fromJson(line).object();
        const int index = request.value(QStringLiteral("index")).toInt();
        const qint64 offset = request.value(QStringLiteral("offset")).toInteger();
        const qint64 drop = dropAfter.exchange(-1);
        if (drop > 0) {
          // interrupt the transfer: close the connection from another thread
          Conn *raw = conn.get();
          std::thread killer([raw, drop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(drop));
            raw->close();
          });
          sendStream(*conn, files, index, offset);
          killer.join();
        } else if (sendStream(*conn, files, index, offset)) {
          char buffer[64];
          while (conn->readSome(buffer, sizeof(buffer), 10000) > 0) {
          }
        }
      }
    });
  }
};

ReceiveResult download(const QString &host, int port, const TlsConfig &tls, ReceiveJob &job, int &connections)
{
  for (int attempt = 0; attempt < 6; ++attempt) {
    QString error;
    auto conn = Conn::connectTo(host, port, tls, error);
    if (!conn) {
      std::printf("  connect failed: %s\n", qPrintable(error));
      return ReceiveResult::Failed;
    }
    ++connections;
    QJsonObject request;
    request[QStringLiteral("t")] = QStringLiteral("get");
    request[QStringLiteral("index")] = job.index;
    request[QStringLiteral("offset")] = job.offset;
    conn->writeLine(QJsonDocument(request).toJson(QJsonDocument::Compact));
    const auto result = receiveStream(*conn, job);
    if (result != ReceiveResult::Retry)
      return result;
    std::printf("  interrupted at entry %d offset %lld, resuming\n", job.index, static_cast<long long>(job.offset));
  }
  return ReceiveResult::Failed;
}

} // namespace

int main(int argc, char **argv)
{
  QCoreApplication app(argc, argv);
  Arch arch;
  arch.init();
  Log log;
  if (argc < 2) {
    std::printf("usage: fileshare-selftest <work dir> [large file MiB]\n");
    return 2;
  }
  const QString work = QDir(QString::fromLocal8Bit(argv[1])).absolutePath();
  const qint64 largeMiB = argc > 2 ? QByteArray(argv[2]).toLongLong() : 512;
  QDir(work).removeRecursively();
  QDir().mkpath(work);

  // test data: a large file, a folder tree with unicode names and an empty folder
  const QString source = work + QStringLiteral("/source");
  writeRandomFile(source + QStringLiteral("/grande.bin"), largeMiB * 1024 * 1024);
  writeRandomFile(source + QStringLiteral("/Pasta Ação/relatório final.txt"), 12345);
  writeRandomFile(source + QStringLiteral("/Pasta Ação/sub/çãõ é.dat"), 3 * 1024 * 1024 + 7);
  writeRandomFile(source + QStringLiteral("/Pasta Ação/vazio.txt"), 0);
  QDir().mkpath(source + QStringLiteral("/Pasta Ação/pasta vazia"));

  // certificates: the server trusts the client and the other way around
  const QString serverPem = work + QStringLiteral("/server.pem");
  const QString clientPem = work + QStringLiteral("/client.pem");
  const QString otherPem = work + QStringLiteral("/other.pem");
  deskflow::generatePemSelfSignedCert(serverPem, 2048);
  deskflow::generatePemSelfSignedCert(clientPem, 2048);
  deskflow::generatePemSelfSignedCert(otherPem, 2048);
  auto writeDb = [](const QString &path, const QByteArray &line) {
    QFile file(path);
    file.open(QIODevice::WriteOnly);
    file.write(line + "\n");
  };
  writeDb(work + QStringLiteral("/trusted-clients"), certFingerprintLine(clientPem));
  writeDb(work + QStringLiteral("/trusted-servers"), certFingerprintLine(serverPem));

  auto readAll = [](const QString &path) {
    QFile file(path);
    file.open(QIODevice::ReadOnly);
    return file.readAll();
  };
  TlsConfig serverTls{true, serverPem, readAll(serverPem), work + QStringLiteral("/trusted-clients"), true};
  TlsConfig clientTls{true, clientPem, readAll(clientPem), work + QStringLiteral("/trusted-servers"), true};
  TlsConfig strangerTls{true, otherPem, readAll(otherPem), work + QStringLiteral("/trusted-servers"), true};

  constexpr int port = 24899;
  Server server;
  QString error;
  check(server.listener.listen(port, serverTls, error), QStringLiteral("listen ") + error);
  server.files = {source + QStringLiteral("/grande.bin"), source + QStringLiteral("/Pasta Ação")};
  server.run();

  // 1. an untrusted client must be rejected
  {
    ReceiveJob job;
    job.stagingDir = work + QStringLiteral("/stranger");
    int connections = 0;
    const auto result = download(QStringLiteral("127.0.0.1"), port, strangerTls, job, connections);
    check(result != ReceiveResult::Done, QStringLiteral("untrusted certificate is rejected"));
  }

  // 2. full transfer with a dropped connection in the middle
  {
    server.dropAfter = 700; // ms
    ReceiveJob job;
    job.stagingDir = work + QStringLiteral("/received");
    QDir().mkpath(job.stagingDir);
    int connections = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto result = download(QStringLiteral("localhost"), port, clientTls, job, connections);
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    check(result == ReceiveResult::Done, QStringLiteral("transfer completes (%1)").arg(job.error));
    check(connections >= 2, QStringLiteral("transfer was resumed after the drop (%1 connections)").arg(connections));
    check(job.bytesDone == job.bytesTotal, QStringLiteral("byte counters match"));
    check(job.topLevel.size() == 2, QStringLiteral("two top level items"));
    check(treeHash(source) == treeHash(job.stagingDir), QStringLiteral("received tree is identical to the source"));
    std::printf(
        "  %.1f MiB in %.1f s = %.0f MiB/s over TLS (loopback)\n", job.bytesTotal / 1048576.0, seconds,
        job.bytesTotal / 1048576.0 / seconds
    );
  }

  // 3. names that are invalid on Windows are made safe
  check(sanitizeComponent(QStringLiteral("a:b?c")) != QStringLiteral("a:b?c") || QDir::separator() == QLatin1Char('/'),
        QStringLiteral("invalid characters replaced"));
  check(sanitizeComponent(QStringLiteral("..")) == QStringLiteral("_"), QStringLiteral("'..' is never used as a name"));

  server.listener.close();
  server.thread.join();
  QDir(work).removeRecursively();
  std::printf(g_failures == 0 ? "ALL PASSED\n" : "%d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
