/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QByteArray>
#include <QString>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;

namespace deskflow::fileshare {

#if defined(_WIN32)
using SocketHandle = std::uintptr_t;
#else
using SocketHandle = int;
#endif

//! TLS settings shared by every connection, taken from the Deskflow settings.
struct TlsConfig
{
  bool enabled = false;
  QString certificatePath;  //!< PEM with certificate and private key (for messages)
  QByteArray certificatePem; //!< contents of certificatePath, read once at start
  QString trustedPeersDb;  //!< fingerprint database to check the peer against
  bool checkPeer = true;
};

//! A blocking-style TCP connection (optionally TLS) built on non-blocking
//! sockets, so that reads and writes can be interrupted with close() and
//! so that one thread can read while another one writes.
class Conn
{
public:
  ~Conn();
  Conn(const Conn &) = delete;
  Conn &operator=(const Conn &) = delete;

  //! Connects to host:port and performs the TLS handshake (client side).
  static std::unique_ptr<Conn> connectTo(const QString &host, int port, const TlsConfig &tls, QString &error);

  //! Reads up to size bytes. Returns >0 bytes read, 0 on orderly close,
  //! -1 on error / close(), -2 on timeout (only when timeoutMs >= 0).
  int64_t readSome(char *data, int64_t size, int timeoutMs = -1);
  bool readExact(char *data, int64_t size, int timeoutMs = -1);
  //! Reads one '\n' terminated line (without the terminator).
  bool readLine(QByteArray &line, int timeoutMs = -1, int maxLength = 64 * 1024 * 1024);
  bool writeAll(const char *data, int64_t size);
  bool writeLine(const QByteArray &line);

  //! Interrupts pending and future reads/writes and closes the socket.
  void close();
  bool isClosed() const
  {
    return m_closed;
  }
  QString peerAddress() const
  {
    return m_peerAddress;
  }
  //! SHA-256 of the peer's TLS certificate (empty without TLS or certificate)
  QByteArray peerFingerprint() const
  {
    return m_peerFingerprint;
  }

private:
  friend class Listener;
  Conn(SocketHandle socket, const QString &peerAddress);
  bool handshake(SSL_CTX *ctx, bool server, const TlsConfig &tls, QString &error);
  bool waitFor(bool write, int timeoutMs);

  SocketHandle m_socket;
  SSL *m_ssl = nullptr;
  QString m_peerAddress;
  QByteArray m_peerFingerprint;
  QByteArray m_buffer;
  std::mutex m_sslMutex;
  std::atomic<bool> m_closed{false};
};

//! Accepts TLS connections on a TCP port.
class Listener
{
public:
  ~Listener();
  bool listen(int port, const TlsConfig &tls, QString &error);
  //! Waits up to timeoutMs for a connection; returns null on timeout or error
  //! (check isClosed()). The TLS handshake is done before returning.
  std::unique_ptr<Conn> accept(int timeoutMs);
  void close();
  bool isClosed() const
  {
    return m_closed;
  }

private:
  SocketHandle m_socket = static_cast<SocketHandle>(-1);
  TlsConfig m_tls;
  SSL_CTX *m_ctx = nullptr;
  std::atomic<bool> m_closed{false};
};

//! Initializes socket support (WSAStartup on Windows). Safe to call many times.
void initSockets();

//! SHA-256 of the certificate in a PEM file's contents (empty on error).
QByteArray certificateFingerprint(const QByteArray &pem);

//! True when the fingerprint is in the database file.
bool isTrustedFingerprint(const QString &databasePath, const QByteArray &fingerprint);

//! Adds the fingerprint to the database file.
bool addTrustedFingerprint(const QString &databasePath, const QByteArray &fingerprint);

} // namespace deskflow::fileshare
