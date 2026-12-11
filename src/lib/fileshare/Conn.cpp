/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Conn.h"

#include "base/Log.h"
#include "net/FingerprintDatabase.h"
#include "net/SecureUtils.h"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>


#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace deskflow::fileshare {

namespace {

using Clock = std::chrono::steady_clock;

#if defined(_WIN32)
const SocketHandle kInvalidSocket = static_cast<SocketHandle>(INVALID_SOCKET);
int lastSocketError()
{
  return WSAGetLastError();
}
bool isWouldBlock(int error)
{
  return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS || error == WSAEINTR;
}
void closeSocket(SocketHandle s)
{
  closesocket(static_cast<SOCKET>(s));
}
int pollSocket(SocketHandle s, bool write, int timeoutMs)
{
  WSAPOLLFD fd{};
  fd.fd = static_cast<SOCKET>(s);
  fd.events = write ? POLLWRNORM : POLLRDNORM;
  return WSAPoll(&fd, 1, timeoutMs);
}
bool setNonBlocking(SocketHandle s)
{
  u_long mode = 1;
  return ioctlsocket(static_cast<SOCKET>(s), FIONBIO, &mode) == 0;
}
#else
const SocketHandle kInvalidSocket = -1;
int lastSocketError()
{
  return errno;
}
bool isWouldBlock(int error)
{
  return error == EWOULDBLOCK || error == EAGAIN || error == EINPROGRESS || error == EINTR;
}
void closeSocket(SocketHandle s)
{
  ::close(s);
}
int pollSocket(SocketHandle s, bool write, int timeoutMs)
{
  pollfd fd{};
  fd.fd = s;
  fd.events = write ? POLLOUT : POLLIN;
  return ::poll(&fd, 1, timeoutMs);
}
bool setNonBlocking(SocketHandle s)
{
  const int flags = fcntl(s, F_GETFL, 0);
  return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

void tuneSocket(SocketHandle s)
{
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof(one));
  int bufferSize = 2 * 1024 * 1024;
  setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&bufferSize), sizeof(bufferSize));
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&bufferSize), sizeof(bufferSize));
#if defined(__APPLE__)
  setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

QString addressToString(const sockaddr *addr)
{
  char text[INET6_ADDRSTRLEN] = {0};
  if (addr->sa_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(addr)->sin_addr, text, sizeof(text));
  } else if (addr->sa_family == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6 *>(addr)->sin6_addr, text, sizeof(text));
  }
  QString result = QString::fromLatin1(text);
  if (result.startsWith(QStringLiteral("::ffff:")))
    result = result.mid(7);
  return result;
}

QString sslErrorText()
{
  QString text;
  while (const auto code = ERR_get_error()) {
    char buffer[256] = {0};
    ERR_error_string_n(code, buffer, sizeof(buffer));
    if (!text.isEmpty())
      text += QStringLiteral("; ");
    text += QString::fromLatin1(buffer);
  }
  return text.isEmpty() ? QStringLiteral("unknown TLS error") : text;
}

int acceptAnyCertificate(int, X509_STORE_CTX *)
{
  // the peer certificate is self signed; we check its fingerprint against
  // the Deskflow trusted fingerprint database after the handshake instead
  return 1;
}

SSL_CTX *createContext(bool server, const TlsConfig &tls, QString &error)
{
  SSL_CTX *ctx = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
  if (ctx == nullptr) {
    error = QStringLiteral("could not create TLS context: %1").arg(sslErrorText());
    return nullptr;
  }
  SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
  SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, acceptAnyCertificate);

  const QByteArray &pem = tls.certificatePem;
  if (pem.isEmpty()) {
    if (server) {
      error = QStringLiteral("could not read TLS certificate %1").arg(tls.certificatePath);
      SSL_CTX_free(ctx);
      return nullptr;
    }
    return ctx; // a client may connect without a certificate
  }

  BIO *bio = BIO_new_mem_buf(pem.constData(), static_cast<int>(pem.size()));
  X509 *cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  bio = BIO_new_mem_buf(pem.constData(), static_cast<int>(pem.size()));
  EVP_PKEY *key = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);

  const bool ok = cert != nullptr && key != nullptr && SSL_CTX_use_certificate(ctx, cert) == 1 &&
                  SSL_CTX_use_PrivateKey(ctx, key) == 1 && SSL_CTX_check_private_key(ctx) == 1;
  if (cert != nullptr)
    X509_free(cert);
  if (key != nullptr)
    EVP_PKEY_free(key);

  if (!ok) {
    error = QStringLiteral("invalid TLS certificate %1: %2").arg(tls.certificatePath, sslErrorText());
    SSL_CTX_free(ctx);
    return nullptr;
  }
  return ctx;
}

} // namespace

void initSockets()
{
#if defined(_WIN32)
  static const bool initialized = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  (void)initialized;
#endif
}

Conn::Conn(SocketHandle socket, const QString &peerAddress) : m_socket(socket), m_peerAddress(peerAddress)
{
  // nothing
}

Conn::~Conn()
{
  close();
  if (m_ssl != nullptr) {
    SSL_free(m_ssl);
    m_ssl = nullptr;
  }
  if (m_socket != kInvalidSocket) {
    closeSocket(m_socket);
  }
}

void Conn::close()
{
  if (m_closed.exchange(true))
    return;
#if defined(_WIN32)
  shutdown(static_cast<SOCKET>(m_socket), SD_BOTH);
#else
  shutdown(m_socket, SHUT_RDWR);
#endif
}

bool Conn::waitFor(bool write, int timeoutMs)
{
  return pollSocket(m_socket, write, timeoutMs) > 0;
}

std::unique_ptr<Conn> Conn::connectTo(const QString &host, int port, const TlsConfig &tls, QString &error)
{
  initSockets();

  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo *addresses = nullptr;
  const QByteArray hostName = host.toUtf8();
  const QByteArray portText = QByteArray::number(port);
  if (const int rc = getaddrinfo(hostName.constData(), portText.constData(), &hints, &addresses); rc != 0) {
    error = QStringLiteral("could not resolve %1").arg(host);
    return nullptr;
  }

  std::unique_ptr<Conn> conn;
  for (addrinfo *ai = addresses; ai != nullptr && !conn; ai = ai->ai_next) {
    const SocketHandle s = static_cast<SocketHandle>(socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
    if (s == kInvalidSocket)
      continue;
    setNonBlocking(s);
    tuneSocket(s);
    bool connected = ::connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) == 0;
    if (!connected && isWouldBlock(lastSocketError()) && pollSocket(s, true, 5000) > 0) {
      int socketError = 0;
#if defined(_WIN32)
      int length = sizeof(socketError);
#else
      socklen_t length = sizeof(socketError);
#endif
      getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&socketError), &length);
      connected = socketError == 0;
    }
    if (!connected) {
      closeSocket(s);
      continue;
    }
    conn.reset(new Conn(s, addressToString(ai->ai_addr)));
  }
  freeaddrinfo(addresses);

  if (!conn) {
    error = QStringLiteral("could not connect to %1:%2").arg(host).arg(port);
    return nullptr;
  }

  if (tls.enabled) {
    SSL_CTX *ctx = createContext(false, tls, error);
    if (ctx == nullptr)
      return nullptr;
    const bool ok = conn->handshake(ctx, false, tls, error);
    SSL_CTX_free(ctx); // the SSL object keeps its own reference
    if (!ok)
      return nullptr;
  }
  return conn;
}

bool Conn::handshake(SSL_CTX *ctx, bool server, const TlsConfig &tls, QString &error)
{
  m_ssl = SSL_new(ctx);
  if (m_ssl == nullptr) {
    error = sslErrorText();
    return false;
  }
  SSL_set_fd(m_ssl, static_cast<int>(m_socket));

  const auto deadline = Clock::now() + std::chrono::seconds(10);
  while (true) {
    ERR_clear_error();
    const int rc = server ? SSL_accept(m_ssl) : SSL_connect(m_ssl);
    if (rc == 1)
      break;
    const int sslError = SSL_get_error(m_ssl, rc);
    if (sslError != SSL_ERROR_WANT_READ && sslError != SSL_ERROR_WANT_WRITE) {
      error = QStringLiteral("TLS handshake with %1 failed: %2").arg(m_peerAddress, sslErrorText());
      return false;
    }
    if (m_closed || Clock::now() > deadline) {
      error = QStringLiteral("TLS handshake with %1 timed out").arg(m_peerAddress);
      return false;
    }
    waitFor(sslError == SSL_ERROR_WANT_WRITE, 200);
  }

  X509 *cert = SSL_get1_peer_certificate(m_ssl);
  if (cert == nullptr) {
    if (!tls.checkPeer)
      return true;
    error = QStringLiteral("%1 did not present a certificate").arg(m_peerAddress);
    return false;
  }
  Fingerprint fingerprint;
  try {
    fingerprint = deskflow::sslCertFingerprint(cert, QCryptographicHash::Sha256);
  } catch (const std::exception &e) {
    X509_free(cert);
    error = QString::fromUtf8(e.what());
    return false;
  }
  X509_free(cert);
  m_peerFingerprint = fingerprint.data;

  if (!tls.checkPeer)
    return true;

  FingerprintDatabase db;
  db.read(tls.trustedPeersDb);
  if (!db.isTrusted(fingerprint)) {
    error = QStringLiteral("%1 is not a trusted MKF computer (fingerprint %2)")
                .arg(m_peerAddress, deskflow::formatSSLFingerprint(fingerprint.data, true));
    return false;
  }
  return true;
}

int64_t Conn::readSome(char *data, int64_t size, int timeoutMs)
{
  if (size <= 0)
    return 0;
  if (!m_buffer.isEmpty()) {
    const auto n = std::min<int64_t>(size, m_buffer.size());
    std::memcpy(data, m_buffer.constData(), static_cast<size_t>(n));
    m_buffer.remove(0, n);
    return n;
  }

  const auto start = Clock::now();
  const int chunk = static_cast<int>(std::min<int64_t>(size, INT_MAX));
  while (!m_closed) {
    bool wantWrite = false;
    {
      std::scoped_lock lock(m_sslMutex);
      if (m_ssl != nullptr) {
        ERR_clear_error();
        const int rc = SSL_read(m_ssl, data, chunk);
        if (rc > 0)
          return rc;
        const int sslError = SSL_get_error(m_ssl, rc);
        if (sslError == SSL_ERROR_ZERO_RETURN)
          return 0;
        if (sslError == SSL_ERROR_WANT_WRITE)
          wantWrite = true;
        else if (sslError != SSL_ERROR_WANT_READ)
          return -1;
      } else {
        const auto rc = recv(m_socket, data, chunk, 0);
        if (rc > 0)
          return rc;
        if (rc == 0)
          return 0;
        if (!isWouldBlock(lastSocketError()))
          return -1;
      }
    }

    int slice = 200;
    if (timeoutMs >= 0) {
      const auto elapsed =
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
      if (elapsed >= timeoutMs)
        return -2;
      slice = static_cast<int>(std::min<int64_t>(slice, timeoutMs - elapsed));
    }
    waitFor(wantWrite, slice);
  }
  return -1;
}

bool Conn::readExact(char *data, int64_t size, int timeoutMs)
{
  int64_t done = 0;
  while (done < size) {
    const auto rc = readSome(data + done, size - done, timeoutMs);
    if (rc <= 0)
      return false;
    done += rc;
  }
  return true;
}

bool Conn::readLine(QByteArray &line, int timeoutMs, int maxLength)
{
  const auto start = Clock::now();
  while (true) {
    if (const auto newline = m_buffer.indexOf('\n'); newline >= 0) {
      line = m_buffer.left(newline);
      m_buffer.remove(0, newline + 1);
      return true;
    }
    if (m_buffer.size() > maxLength)
      return false;

    int remaining = -1;
    if (timeoutMs >= 0) {
      const auto elapsed =
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
      if (elapsed >= timeoutMs)
        return false;
      remaining = static_cast<int>(timeoutMs - elapsed);
    }

    char chunk[16 * 1024];
    // read directly from the socket (m_buffer is not empty-checked here on purpose:
    // we only get here when the buffer holds no complete line)
    const QByteArray pending = m_buffer;
    m_buffer.clear();
    const auto rc = readSome(chunk, sizeof(chunk), remaining);
    m_buffer = pending;
    if (rc <= 0)
      return false;
    m_buffer.append(chunk, static_cast<qsizetype>(rc));
  }
}

bool Conn::writeAll(const char *data, int64_t size)
{
  int64_t done = 0;
  while (done < size) {
    if (m_closed)
      return false;
    bool wantRead = false;
    {
      std::scoped_lock lock(m_sslMutex);
      const int chunk = static_cast<int>(std::min<int64_t>(size - done, 1024 * 1024));
      if (m_ssl != nullptr) {
        ERR_clear_error();
        const int rc = SSL_write(m_ssl, data + done, chunk);
        if (rc > 0) {
          done += rc;
          continue;
        }
        const int sslError = SSL_get_error(m_ssl, rc);
        if (sslError == SSL_ERROR_WANT_READ)
          wantRead = true;
        else if (sslError != SSL_ERROR_WANT_WRITE)
          return false;
      } else {
#if defined(__linux__)
        const auto rc = send(m_socket, data + done, chunk, MSG_NOSIGNAL);
#else
        const auto rc = send(m_socket, data + done, chunk, 0);
#endif
        if (rc > 0) {
          done += rc;
          continue;
        }
        if (rc < 0 && !isWouldBlock(lastSocketError()))
          return false;
      }
    }
    waitFor(!wantRead, 200);
  }
  return true;
}

bool Conn::writeLine(const QByteArray &line)
{
  QByteArray data = line;
  data.append('\n');
  return writeAll(data.constData(), data.size());
}

Listener::~Listener()
{
  close();
  if (m_socket != kInvalidSocket)
    closeSocket(m_socket);
  if (m_ctx != nullptr)
    SSL_CTX_free(m_ctx);
}

void Listener::close()
{
  m_closed = true;
}

bool Listener::listen(int port, const TlsConfig &tls, QString &error)
{
  initSockets();
  m_tls = tls;
  if (tls.enabled) {
    m_ctx = createContext(true, tls, error);
    if (m_ctx == nullptr)
      return false;
  }

  // prefer a dual stack IPv6 socket, fall back to IPv4
  SocketHandle s = static_cast<SocketHandle>(socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP));
  bool bound = false;
  if (s != kInvalidSocket) {
    int off = 0;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char *>(&off), sizeof(off));
#if !defined(_WIN32)
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    sockaddr_in6 addr{};
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_any;
    addr.sin6_port = htons(static_cast<uint16_t>(port));
    bound = bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0;
    if (!bound)
      closeSocket(s);
  }
  if (!bound) {
    s = static_cast<SocketHandle>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (s == kInvalidSocket) {
      error = QStringLiteral("could not create socket");
      return false;
    }
#if !defined(_WIN32)
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
      closeSocket(s);
      error = QStringLiteral("could not listen on port %1 (is it in use?)").arg(port);
      return false;
    }
  }
  setNonBlocking(s);
  if (::listen(s, 16) != 0) {
    closeSocket(s);
    error = QStringLiteral("could not listen on port %1").arg(port);
    return false;
  }
  m_socket = s;
  return true;
}

std::unique_ptr<Conn> Listener::accept(int timeoutMs)
{
  if (m_closed || m_socket == kInvalidSocket)
    return nullptr;
  if (pollSocket(m_socket, false, timeoutMs) <= 0)
    return nullptr;

  sockaddr_storage addr{};
#if defined(_WIN32)
  int length = sizeof(addr);
#else
  socklen_t length = sizeof(addr);
#endif
  const SocketHandle s =
      static_cast<SocketHandle>(::accept(m_socket, reinterpret_cast<sockaddr *>(&addr), &length));
  if (s == kInvalidSocket)
    return nullptr;
  setNonBlocking(s);
  tuneSocket(s);

  std::unique_ptr<Conn> conn(new Conn(s, addressToString(reinterpret_cast<sockaddr *>(&addr))));
  if (m_tls.enabled) {
    QString error;
    if (!conn->handshake(m_ctx, true, m_tls, error)) {
      LOG_WARN("file share: rejected connection: %s", qPrintable(error));
      return nullptr;
    }
  }
  return conn;
}

QByteArray certificateFingerprint(const QByteArray &pem)
{
  BIO *bio = BIO_new_mem_buf(pem.constData(), static_cast<int>(pem.size()));
  if (bio == nullptr)
    return {};
  X509 *cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  if (cert == nullptr)
    return {};
  QByteArray result;
  try {
    result = deskflow::sslCertFingerprint(cert, QCryptographicHash::Sha256).data;
  } catch (const std::exception &) {
    result.clear();
  }
  X509_free(cert);
  return result;
}

bool isTrustedFingerprint(const QString &databasePath, const QByteArray &fingerprint)
{
  if (fingerprint.isEmpty())
    return false;
  FingerprintDatabase db;
  db.read(databasePath);
  Fingerprint value;
  value.type = QCryptographicHash::Sha256;
  value.data = fingerprint;
  return db.isTrusted(value);
}

bool addTrustedFingerprint(const QString &databasePath, const QByteArray &fingerprint)
{
  FingerprintDatabase db;
  db.read(databasePath);
  Fingerprint value;
  value.type = QCryptographicHash::Sha256;
  value.data = fingerprint;
  db.addTrusted(value);
  return db.write(databasePath);
}

} // namespace deskflow::fileshare
