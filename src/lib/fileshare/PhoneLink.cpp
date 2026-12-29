/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/PhoneLink.h"

#include "base/Log.h"
#include "common/Constants.h"
#include "fileshare/Platform.h"
#include "fileshare/ProgressPopup.h"
#include "fileshare/Transfer.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QTimer>
#include <QUdpSocket>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <thread>

namespace deskflow::fileshare {

namespace {

constexpr int kMaxAttempts = 6;
constexpr qint64 kPushLifetimeMs = 24LL * 60 * 60 * 1000;
constexpr int kMaxTextLength = 4 * 1024 * 1024;
//! A phone that connects this long after something was copied still gets it.
constexpr qint64 kClipLifetimeMs = 10LL * 60 * 1000;

QString clipboardFolder()
{
  return QDir::cleanPath(platform::stagingRoot() + QStringLiteral("/../clipboard"));
}

QJsonObject parseMessage(const QByteArray &line)
{
  return QJsonDocument::fromJson(line).object();
}

QByteArray toLine(const QJsonObject &object)
{
  return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString newId()
{
  return QUuid::createUuid().toString(QUuid::Id128);
}

qint64 nowMs()
{
  return QDateTime::currentMSecsSinceEpoch();
}

void drainUntilClosed(Conn &conn)
{
  char buffer[256];
  while (conn.readSome(buffer, sizeof(buffer), 30000) > 0) {
    // discard
  }
}

QString outboxDir()
{
  return QDir::cleanPath(platform::stagingRoot() + QStringLiteral("/../outbox"));
}

//! A free name for \p name in \p folder: "foto.jpg", "foto (1).jpg", ...
QString uniquePath(const QString &folder, const QString &name)
{
  const QFileInfo info(name);
  const QString base = info.completeBaseName();
  const QString suffix = info.suffix().isEmpty() ? QString() : QStringLiteral(".") + info.suffix();
  QString candidate = QDir(folder).filePath(name);
  for (int i = 1; QFileInfo::exists(candidate); ++i)
    candidate = QDir(folder).filePath(QStringLiteral("%1 (%2)%3").arg(base).arg(i).arg(suffix));
  return candidate;
}

QString describe(const QStringList &names)
{
  if (names.isEmpty())
    return QString();
  if (names.size() == 1)
    return names.first();
  return QStringLiteral("%1 e mais %2").arg(names.first()).arg(names.size() - 1);
}

} // namespace

PhoneLink::PhoneLink(
    const TlsConfig &tls, int port, const QString &localName, const QString &trustedPhonesDb, ProgressPopup *popup,
    SpawnFunction spawn, QObject *parent
)
    : QObject(parent),
      m_tls(tls),
      m_port(port),
      m_localName(localName),
      m_trustedPhonesDb(trustedPhonesDb),
      m_popup(popup),
      m_spawn(std::move(spawn))
{
  // the phone decides itself whether it trusts us, and we check phones
  // against our own list after the TLS handshake
  m_tls.checkPeer = false;
  m_fingerprint = certificateFingerprint(m_tls.certificatePem);
}

PhoneLink::~PhoneLink()
{
  stop();
}

bool PhoneLink::isPhoneMessage(const QJsonObject &message)
{
  const QString type = message.value(QStringLiteral("t")).toString();
  return (type == QStringLiteral("hello") && message.value(QStringLiteral("kind")).toString() == QStringLiteral("phone")) ||
         type == QStringLiteral("pget") || type == QStringLiteral("pput");
}

QJsonObject PhoneLink::networkInfo()
{
  QJsonArray macs;
  QJsonArray addresses;
  const QHostAddress tailscale(QStringLiteral("100.64.0.0"));
  for (const auto &interface : QNetworkInterface::allInterfaces()) {
    const auto flags = interface.flags();
    if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
        flags.testFlag(QNetworkInterface::IsLoopBack))
      continue;
    bool lanAddress = false;
    for (const auto &entry : interface.addressEntries()) {
      const QHostAddress ip = entry.ip();
      if (ip.protocol() != QAbstractSocket::IPv4Protocol)
        continue;
      addresses.append(ip.toString());
      if (!ip.isInSubnet(tailscale, 10) && !ip.isLinkLocal())
        lanAddress = true;
    }
    // Wake-on-LAN needs the MAC of a real network card on the local network,
    // not of a virtual one (Hyper-V, WSL, VirtualBox, VMware, Docker)
    const QString mac = interface.hardwareAddress().toUpper();
    static const QStringList virtualNames = {
        QStringLiteral("vEthernet"), QStringLiteral("Hyper-V"), QStringLiteral("VirtualBox"), QStringLiteral("VMware"),
        QStringLiteral("WSL"),       QStringLiteral("Docker"),  QStringLiteral("vboxnet"),    QStringLiteral("bridge")
    };
    static const QStringList virtualVendors = {
        QStringLiteral("00:15:5D"), QStringLiteral("08:00:27"), QStringLiteral("00:50:56"),
        QStringLiteral("00:0C:29"), QStringLiteral("00:05:69"), QStringLiteral("02:42:")
    };
    const QString name = interface.humanReadableName();
    const bool isVirtual =
        std::any_of(virtualNames.begin(), virtualNames.end(), [&](const QString &v) { return name.contains(v, Qt::CaseInsensitive); }) ||
        std::any_of(virtualVendors.begin(), virtualVendors.end(), [&](const QString &v) { return mac.startsWith(v); });
    const bool physical = !isVirtual &&
                          (interface.type() == QNetworkInterface::Ethernet || interface.type() == QNetworkInterface::Wifi);
    if (lanAddress && physical && mac.count(QLatin1Char(':')) == 5 && mac != QStringLiteral("00:00:00:00:00:00")) {
      QJsonObject card;
      card[QStringLiteral("mac")] = mac;
      card[QStringLiteral("wifi")] = interface.type() == QNetworkInterface::Wifi;
      card[QStringLiteral("name")] = interface.humanReadableName();
      macs.append(card);
    }
  }
  QJsonObject info;
  info[QStringLiteral("macs")] = macs;
  info[QStringLiteral("addrs")] = addresses;
  return info;
}

void PhoneLink::announcePower(const QString &state)
{
  std::vector<std::shared_ptr<Phone>> phones;
  {
    std::scoped_lock lock(m_mutex);
    for (const auto &[id, phone] : m_phones)
      phones.push_back(phone);
  }
  QJsonObject message;
  message[QStringLiteral("t")] = QStringLiteral("power");
  message[QStringLiteral("state")] = state;
  for (const auto &phone : phones)
    sendTo(phone, message);
  if (!phones.empty())
    LOG_INFO("phone link: told %d phone(s): %s", static_cast<int>(phones.size()), qPrintable(state));
}

void PhoneLink::start(bool ownListener)
{
  platform::watchPower([this](const QString &state) {
    if (state != QStringLiteral("resume"))
      announcePower(state);
  });

  m_discovery = new QUdpSocket(this);
  if (m_discovery->bind(QHostAddress::AnyIPv4, static_cast<quint16>(m_port + 1), QUdpSocket::ShareAddress)) {
    connect(m_discovery, &QUdpSocket::readyRead, this, &PhoneLink::answerDiscovery);
  } else {
    LOG_WARN("phone link: cannot answer phones looking for computers on port %d", m_port + 1);
  }

  QDir().mkpath(outboxDir());
  m_outboxTimer = new QTimer(this);
  connect(m_outboxTimer, &QTimer::timeout, this, &PhoneLink::pollOutbox);
  m_outboxTimer->start(1000);

  m_progressTimer = new QTimer(this);
  connect(m_progressTimer, &QTimer::timeout, this, &PhoneLink::updatePopup);
  connect(m_popup, &ProgressPopup::cancelRequested, this, [this] {
    std::scoped_lock lock(m_mutex);
    if (m_receiving)
      m_receiving->cancelled = true;
    m_putCv.notify_all();
  });

  if (ownListener) {
    m_listener = std::make_unique<Listener>();
    QString error;
    if (!m_listener->listen(m_port, m_tls, error)) {
      LOG_ERR("phone link: %s", qPrintable(error));
      m_listener.reset();
    } else {
      m_spawn([this] { acceptLoop(); });
    }
  }
  LOG_INFO("phone link: ready (pairing code base %s)", qPrintable(QString::fromLatin1(m_fingerprint.toHex().left(8))));
}

void PhoneLink::stop()
{
  if (!m_stopping)
    announcePower(platform::systemShuttingDown() ? QStringLiteral("shutdown") : QStringLiteral("closed"));
  m_stopping = true;
  if (m_listener)
    m_listener->close();
  std::scoped_lock lock(m_mutex);
  for (const auto &conn : m_conns)
    conn->close();
  if (m_receiving)
    m_receiving->cancelled = true;
  m_putCv.notify_all();
}

void PhoneLink::acceptLoop()
{
  while (!m_stopping && m_listener && !m_listener->isClosed()) {
    auto accepted = m_listener->accept(500);
    if (!accepted)
      continue;
    std::shared_ptr<Conn> conn(accepted.release());
    m_spawn([this, conn] {
      QByteArray line;
      if (!conn->readLine(line, 10000)) {
        conn->close();
        return;
      }
      const QJsonObject message = parseMessage(line);
      if (isPhoneMessage(message))
        handleConnection(conn, message); // closes it, or keeps it for a transfer
      else
        conn->close();
    });
  }
}

void PhoneLink::handleConnection(const std::shared_ptr<Conn> &conn, const QJsonObject &message)
{
  {
    std::scoped_lock lock(m_mutex);
    if (m_stopping)
      return;
    m_conns.insert(conn);
  }

  const QByteArray fingerprint = conn->peerFingerprint();
  const QString phoneId = QString::fromLatin1(fingerprint.toHex());
  const bool trusted = isTrustedFingerprint(m_trustedPhonesDb, fingerprint);
  const QString type = message.value(QStringLiteral("t")).toString();

  if (type == QStringLiteral("hello")) {
    const QString name = message.value(QStringLiteral("name")).toString().left(80);
    bool allowed = trusted;
    if (!allowed && fingerprint.isEmpty()) {
      QJsonObject error;
      error[QStringLiteral("t")] = QStringLiteral("error");
      error[QStringLiteral("err")] = QStringLiteral("o celular não enviou um certificado");
      conn->writeLine(toLine(error));
    } else if (!allowed && message.value(QStringLiteral("pair")).toBool()) {
      allowed = pair(conn, name, fingerprint);
    } else if (!allowed) {
      QJsonObject error;
      error[QStringLiteral("t")] = QStringLiteral("error");
      error[QStringLiteral("code")] = QStringLiteral("unpaired");
      error[QStringLiteral("err")] = QStringLiteral("este celular não está pareado com %1").arg(m_localName);
      conn->writeLine(toLine(error));
    }
    if (allowed)
      controlSession(conn, phoneId, name);
  } else if (trusted && type == QStringLiteral("pget")) {
    serveGet(conn, message);
  } else if (trusted && type == QStringLiteral("pput")) {
    std::scoped_lock lock(m_mutex);
    m_putConns[message.value(QStringLiteral("req")).toString()] = conn;
    m_conns.erase(conn);
    m_putCv.notify_all();
    return; // the receiving worker owns the connection now
  }

  conn->close();
  std::scoped_lock lock(m_mutex);
  m_conns.erase(conn);
}

QString PhoneLink::pairingCode(const QByteArray &phoneFingerprint) const
{
  // both sides compute it from the two certificates, so a different code
  // means someone is in the middle
  const QByteArray hash = QCryptographicHash::hash(m_fingerprint + phoneFingerprint, QCryptographicHash::Sha256);
  const quint32 value = (static_cast<quint8>(hash[0]) << 24) | (static_cast<quint8>(hash[1]) << 16) |
                        (static_cast<quint8>(hash[2]) << 8) | static_cast<quint8>(hash[3]);
  const QString digits = QStringLiteral("%1").arg(value % 1000000, 6, 10, QLatin1Char('0'));
  return digits.left(3) + QLatin1Char(' ') + digits.mid(3);
}

bool PhoneLink::pair(const std::shared_ptr<Conn> &conn, const QString &phoneName, const QByteArray &fingerprint)
{
  const QString code = pairingCode(fingerprint);
  QJsonObject pending;
  pending[QStringLiteral("t")] = QStringLiteral("pairing");
  pending[QStringLiteral("code")] = code;
  pending[QStringLiteral("name")] = m_localName;
  if (!conn->writeLine(toLine(pending)))
    return false;

  // ask in a separate process (the MKF app in pairing mode): a window that
  // takes focus inside the core deadlocks with Deskflow's input threads
#if defined(Q_OS_WIN)
  const QString gui = QCoreApplication::applicationDirPath() + QStringLiteral("/%1.exe").arg(kAppId);
#elif defined(Q_OS_MACOS)
  const QString gui = QCoreApplication::applicationDirPath() + QStringLiteral("/%1").arg(kAppName);
#else
  const QString gui = QCoreApplication::applicationDirPath() + QStringLiteral("/%1").arg(kAppId);
#endif
  const QString shownName = phoneName.isEmpty() ? QStringLiteral("Android") : phoneName;
  const bool accepted =
      platform::runUserProgram(gui, {QStringLiteral("--pair-dialog"), shownName, code, m_localName}, 90000) == 0;

  if (!accepted) {
    QJsonObject error;
    error[QStringLiteral("t")] = QStringLiteral("error");
    error[QStringLiteral("code")] = QStringLiteral("refused");
    error[QStringLiteral("err")] = QStringLiteral("o pareamento foi recusado em %1").arg(m_localName);
    conn->writeLine(toLine(error));
    return false;
  }
  if (!addTrustedFingerprint(m_trustedPhonesDb, fingerprint)) {
    LOG_ERR("phone link: could not save the paired phone in %s", qPrintable(m_trustedPhonesDb));
    return false;
  }
  LOG_INFO("phone link: paired with %s", qPrintable(phoneName));
  return true;
}

bool PhoneLink::sendTo(const std::shared_ptr<Phone> &phone, const QJsonObject &message)
{
  std::scoped_lock lock(phone->writeMutex);
  return phone->conn->writeLine(toLine(message));
}

void PhoneLink::controlSession(const std::shared_ptr<Conn> &conn, const QString &phoneId, const QString &phoneName)
{
  auto phone = std::make_shared<Phone>();
  phone->id = phoneId;
  phone->name = phoneName.isEmpty() ? QStringLiteral("celular") : phoneName;
  phone->conn = conn;
  {
    std::scoped_lock lock(m_mutex);
    if (auto old = m_phones.find(phoneId); old != m_phones.end())
      old->second->conn->close();
    m_phones[phoneId] = phone;
  }

  QJsonObject hello;
  hello[QStringLiteral("t")] = QStringLiteral("hello");
  hello[QStringLiteral("v")] = 1;
  hello[QStringLiteral("name")] = m_localName;
  hello[QStringLiteral("os")] = platform::osName();
  hello[QStringLiteral("fp")] = QString::fromLatin1(m_fingerprint.toHex());
  const QJsonObject network = networkInfo();
  hello[QStringLiteral("macs")] = network.value(QStringLiteral("macs"));
  hello[QStringLiteral("addrs")] = network.value(QStringLiteral("addrs"));
  hello[QStringLiteral("power")] = QJsonArray::fromStringList(platform::powerActions());
  sendTo(phone, hello);
  LOG_INFO("phone link: %s connected from %s", qPrintable(phone->name), qPrintable(conn->peerAddress()));
  QMetaObject::invokeMethod(this, [this] { announcePushes(); }, Qt::QueuedConnection);
  announceClip();

  QByteArray line;
  while (!m_stopping && conn->readLine(line, 60000)) {
    const QJsonObject message = parseMessage(line);
    const QString type = message.value(QStringLiteral("t")).toString();
    if (type == QStringLiteral("ping")) {
      QJsonObject pong;
      pong[QStringLiteral("t")] = QStringLiteral("pong");
      sendTo(phone, pong);
    } else if (type == QStringLiteral("text") && m_allowClipboard) {
      const QString text = message.value(QStringLiteral("text")).toString().left(kMaxTextLength);
      {
        std::scoped_lock lock(m_mutex);
        m_textFromPhone = text;
      }
      QMetaObject::invokeMethod(
          this,
          [this, text, name = phone->name] {
            platform::writeClipboardText(text);
            m_popup->showMessage(QStringLiteral("Texto recebido de %1").arg(name), text.left(120).simplified(), 4000);
          },
          Qt::QueuedConnection
      );
    } else if (type == QStringLiteral("powerdo")) {
      // a paired phone asks the computer to sleep or hibernate
      const QString action = message.value(QStringLiteral("action")).toString();
      const bool ok = m_allowPower && platform::requestPower(action);
      LOG_INFO("phone link: %s asked to %s%s", qPrintable(phone->name), qPrintable(action), ok ? "" : " (not possible here)");
      QJsonObject reply;
      reply[QStringLiteral("t")] = QStringLiteral("powerdo");
      reply[QStringLiteral("action")] = action;
      reply[QStringLiteral("ok")] = ok;
      sendTo(phone, reply);
      if (ok) {
        QMetaObject::invokeMethod(
            this,
            [this, action, name = phone->name] {
              m_popup->showMessage(
                  action == QStringLiteral("hibernate") ? QStringLiteral("Hibernando") : QStringLiteral("Dormindo"),
                  QStringLiteral("a pedido de %1").arg(name), 3000
              );
            },
            Qt::QueuedConnection
        );
      }
    } else if (type == QStringLiteral("send")) {
      m_spawn([this, phone, message] { receiveFromPhone(phone, message); });
    } else if (type == QStringLiteral("received")) {
      const QString id = message.value(QStringLiteral("id")).toString();
      QStringList names;
      {
        std::scoped_lock lock(m_mutex);
        if (auto push = m_pushes.find(id); push != m_pushes.end()) {
          names = push->second.names;
          m_pushes.erase(push);
        }
      }
      if (!names.isEmpty()) {
        QMetaObject::invokeMethod(
            this,
            [this, names, name = phone->name] {
              m_popup->showMessage(QStringLiteral("Enviado para %1").arg(name), describe(names), 4000);
            },
            Qt::QueuedConnection
        );
      }
    }
  }

  {
    std::scoped_lock lock(m_mutex);
    if (auto it = m_phones.find(phoneId); it != m_phones.end() && it->second == phone)
      m_phones.erase(it);
    // announce again to this phone when it comes back
    for (auto &[id, push] : m_pushes)
      push.announcedTo.erase(phoneId);
  }
  LOG_INFO("phone link: %s disconnected", qPrintable(phone->name));
}

void PhoneLink::serveGet(const std::shared_ptr<Conn> &conn, const QJsonObject &message)
{
  QStringList files;
  {
    std::scoped_lock lock(m_mutex);
    const QString id = message.value(QStringLiteral("id")).toString();
    if (auto push = m_pushes.find(id); push != m_pushes.end())
      files = push->second.files;
    else if (!id.isEmpty() && id == m_clip.id)
      files = m_clip.files;
  }
  if (files.isEmpty()) {
    QJsonObject header;
    header[QStringLiteral("ok")] = false;
    header[QStringLiteral("err")] = QStringLiteral("o envio não está mais disponível");
    conn->writeLine(toLine(header));
    return;
  }
  bool sent = false;
  // read the files as the logged in user, not as SYSTEM
  platform::runAsUser([&] {
    sent = sendStream(
        *conn, files, message.value(QStringLiteral("index")).toInt(), message.value(QStringLiteral("offset")).toInteger()
    );
  });
  if (sent)
    drainUntilClosed(*conn);
}

void PhoneLink::receiveFromPhone(const std::shared_ptr<Phone> &phone, const QJsonObject &offer)
{
  const QString offerId = offer.value(QStringLiteral("id")).toString();
  auto job = std::make_shared<ReceiveJob>();
  job->offerId = offerId;
  job->stagingDir = QDir(platform::stagingRoot()).filePath(QStringLiteral("phone-") + newId());
  job->filesTotal = offer.value(QStringLiteral("count")).toInt();
  job->bytesTotal = offer.value(QStringLiteral("bytes")).toInteger();
  {
    std::scoped_lock lock(m_mutex);
    if (m_receiving) {
      // one transfer at a time: tell the phone to try again later
      QJsonObject busy;
      busy[QStringLiteral("t")] = QStringLiteral("failed");
      busy[QStringLiteral("id")] = offerId;
      busy[QStringLiteral("err")] = QStringLiteral("%1 está recebendo outro envio, tente de novo").arg(m_localName);
      sendTo(phone, busy);
      return;
    }
    m_receiving = job;
    m_receivingFrom = phone->name;
  }
  QMetaObject::invokeMethod(
      this,
      [this, name = phone->name] {
        m_popup->showProgress(QStringLiteral("Recebendo de %1").arg(name));
        m_progressTimer->start(250);
      },
      Qt::QueuedConnection
  );

  ReceiveResult result = ReceiveResult::Retry;
  for (int attempt = 0; attempt < kMaxAttempts && result == ReceiveResult::Retry && !job->cancelled && !m_stopping;
       ++attempt) {
    if (attempt > 0)
      std::this_thread::sleep_for(std::chrono::seconds(std::min(attempt * 2, 8)));

    const QString request = newId();
    QJsonObject pull;
    pull[QStringLiteral("t")] = QStringLiteral("pull");
    pull[QStringLiteral("req")] = request;
    pull[QStringLiteral("id")] = offerId;
    pull[QStringLiteral("index")] = job->index;
    pull[QStringLiteral("offset")] = job->offset;
    if (!sendTo(phone, pull))
      break;

    std::shared_ptr<Conn> data;
    {
      std::unique_lock lock(m_mutex);
      m_putCv.wait_for(lock, std::chrono::seconds(20), [&] {
        return m_putConns.count(request) > 0 || job->cancelled || m_stopping;
      });
      if (auto it = m_putConns.find(request); it != m_putConns.end()) {
        data = it->second;
        m_putConns.erase(it);
      }
    }
    if (!data)
      continue;
    {
      std::scoped_lock lock(job->resultMutex);
      job->activeConn = data.get();
    }
    platform::runAsUser([&] { result = receiveStream(*data, *job); });
    {
      std::scoped_lock lock(job->resultMutex);
      job->activeConn = nullptr;
    }
    data->close();
  }

  QStringList saved;
  QString error;
  if (result == ReceiveResult::Done && !job->cancelled) {
    // move the received items from the staging folder to Downloads
    platform::runAsUser([&] {
      const QString downloads = platform::downloadsDir();
      QDir().mkpath(downloads);
      for (const auto &item : std::as_const(job->topLevel)) {
        const QString source = QDir::fromNativeSeparators(item);
        const QString target = uniquePath(downloads, QFileInfo(source).fileName());
        if (QFile::rename(source, target) || QDir().rename(source, target))
          saved.append(QFileInfo(target).fileName());
        else
          error = QStringLiteral("não foi possível salvar %1 em Downloads").arg(QFileInfo(source).fileName());
      }
      QDir(job->stagingDir).removeRecursively();
    });
  } else {
    std::scoped_lock lock(job->resultMutex);
    error = job->cancelled ? QStringLiteral("cancelado") : job->error;
    if (error.isEmpty())
      error = QStringLiteral("a conexão com o celular caiu");
    platform::runAsUser([&] { QDir(job->stagingDir).removeRecursively(); });
  }

  QJsonObject reply;
  reply[QStringLiteral("t")] = saved.isEmpty() ? QStringLiteral("failed") : QStringLiteral("received");
  reply[QStringLiteral("id")] = offerId;
  if (!error.isEmpty())
    reply[QStringLiteral("err")] = error;
  sendTo(phone, reply);

  {
    std::scoped_lock lock(m_mutex);
    m_receiving.reset();
  }
  QMetaObject::invokeMethod(
      this,
      [this, saved, error, name = phone->name] {
        m_progressTimer->stop();
        if (!saved.isEmpty())
          m_popup->showMessage(QStringLiteral("Recebido de %1").arg(name), describe(saved) + QStringLiteral(" — em Downloads"), 6000);
        else
          m_popup->showMessage(QStringLiteral("Não foi possível receber de %1").arg(name), error, 6000);
      },
      Qt::QueuedConnection
  );
}

void PhoneLink::updatePopup()
{
  std::shared_ptr<ReceiveJob> job;
  {
    std::scoped_lock lock(m_mutex);
    job = m_receiving;
  }
  if (job)
    m_popup->updateProgress(job->bytesDone, job->bytesTotal, job->filesDone, job->filesTotal);
}

void PhoneLink::pollOutbox()
{
  const QDir outbox(outboxDir());
  const auto requests = outbox.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Time | QDir::Reversed);
  bool added = false;
  for (const auto &request : requests) {
    QFile file(request.absoluteFilePath());
    QJsonObject object;
    if (file.open(QIODevice::ReadOnly))
      object = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QFile::remove(request.absoluteFilePath());

    Push push;
    push.id = newId();
    push.created = nowMs();
    for (const auto &value : object.value(QStringLiteral("files")).toArray()) {
      const QString path = QDir::cleanPath(QDir::fromNativeSeparators(value.toString()));
      if (!path.isEmpty() && QFileInfo::exists(path)) {
        push.files.append(path);
        push.names.append(QFileInfo(path).fileName());
      }
    }
    if (push.files.isEmpty())
      continue;
    LOG_INFO("phone link: sending %d item(s) to the phone", static_cast<int>(push.files.size()));
    std::scoped_lock lock(m_mutex);
    m_pushes[push.id] = push;
    added = true;
  }

  {
    std::scoped_lock lock(m_mutex);
    for (auto it = m_pushes.begin(); it != m_pushes.end();) {
      if (nowMs() - it->second.created > kPushLifetimeMs)
        it = m_pushes.erase(it);
      else
        ++it;
    }
  }
  if (added)
    announcePushes();
}

void PhoneLink::announcePushes()
{
  std::vector<std::pair<std::shared_ptr<Phone>, QJsonObject>> messages;
  QStringList waiting;
  bool anyPhone = false;
  {
    std::scoped_lock lock(m_mutex);
    anyPhone = !m_phones.empty();
    for (auto &[id, push] : m_pushes) {
      bool announced = false;
      for (const auto &[phoneId, phone] : m_phones) {
        if (push.announcedTo.count(phoneId) > 0) {
          announced = true;
          continue;
        }
        QJsonObject message;
        message[QStringLiteral("t")] = QStringLiteral("push");
        message[QStringLiteral("id")] = id;
        message[QStringLiteral("names")] = QJsonArray::fromStringList(push.names);
        message[QStringLiteral("count")] = static_cast<int>(push.files.size());
        messages.emplace_back(phone, message);
        push.announcedTo.insert(phoneId);
        announced = true;
      }
      if (!announced)
        waiting.append(push.names);
    }
  }

  for (const auto &[phone, message] : messages) {
    sendTo(phone, message);
    QStringList names;
    for (const auto &name : message.value(QStringLiteral("names")).toArray())
      names.append(name.toString());
    m_popup->showMessage(QStringLiteral("Enviando para %1").arg(phone->name), describe(names), 4000);
  }
  if (!anyPhone && !waiting.isEmpty()) {
    m_popup->showMessage(
        QStringLiteral("Nenhum celular conectado"),
        QStringLiteral("%1 será enviado quando o MKF do celular conectar (tela ligada)").arg(describe(waiting)), 6000
    );
  }
}

void PhoneLink::clipboardChanged(const platform::ClipboardContent &content)
{
  if (!m_allowClipboard)
    return;
  Clip clip;
  clip.id = newId();
  clip.created = nowMs();
  if (!content.files.isEmpty()) {
    clip.kind = QStringLiteral("files");
    clip.files = content.files;
    for (const auto &file : content.files)
      clip.names.append(QFileInfo(file).fileName());
  } else if (!content.text.isEmpty()) {
    std::scoped_lock lock(m_mutex);
    if (content.text == m_textFromPhone)
      return; // it came from a phone
    clip.kind = QStringLiteral("text");
    clip.text = content.text;
  } else if (!content.png.isEmpty()) {
    // a file the phone downloads (pget), like the files sent to it
    const QString name = QStringLiteral("imagem-%1.png").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = QDir(clipboardFolder()).filePath(name);
    bool written = false;
    platform::runAsUser([&] {
      QDir folder(clipboardFolder());
      folder.removeRecursively(); // only the latest image is kept
      QDir().mkpath(folder.path());
      QFile file(path);
      written = file.open(QIODevice::WriteOnly) && file.write(content.png) == content.png.size();
    });
    if (!written) {
      LOG_WARN("phone link: could not keep the copied image for the phones");
      return;
    }
    clip.kind = QStringLiteral("image");
    clip.files = {path};
    clip.names = {name};
  } else {
    return;
  }
  {
    std::scoped_lock lock(m_mutex);
    m_clip = clip;
  }
  announceClip();
}

void PhoneLink::announceClip()
{
  std::vector<std::shared_ptr<Phone>> phones;
  QJsonObject message;
  {
    std::scoped_lock lock(m_mutex);
    if (m_clip.id.isEmpty() || nowMs() - m_clip.created > kClipLifetimeMs)
      return;
    for (const auto &[phoneId, phone] : m_phones) {
      if (m_clip.announcedTo.insert(phoneId).second)
        phones.push_back(phone);
    }
    message[QStringLiteral("t")] = QStringLiteral("clip");
    message[QStringLiteral("id")] = m_clip.id;
    message[QStringLiteral("kind")] = m_clip.kind;
    message[QStringLiteral("age")] = nowMs() - m_clip.created;
    if (m_clip.kind == QStringLiteral("text")) {
      message[QStringLiteral("text")] = m_clip.text;
    } else {
      message[QStringLiteral("names")] = QJsonArray::fromStringList(m_clip.names.mid(0, 20));
      message[QStringLiteral("count")] = static_cast<int>(m_clip.files.size());
    }
  }
  for (const auto &phone : phones)
    sendTo(phone, message);
  if (!phones.empty())
    LOG_DEBUG("phone link: copied %s sent to %d phone(s)", qPrintable(message.value(QStringLiteral("kind")).toString()),
              static_cast<int>(phones.size()));
}

void PhoneLink::answerDiscovery()
{
  while (m_discovery->hasPendingDatagrams()) {
    const QNetworkDatagram datagram = m_discovery->receiveDatagram(4096);
    const QJsonObject request = QJsonDocument::fromJson(datagram.data()).object();
    if (request.value(QStringLiteral("t")).toString() != QStringLiteral("discover"))
      continue;
    QJsonObject reply;
    reply[QStringLiteral("t")] = QStringLiteral("mkf");
    reply[QStringLiteral("v")] = 1;
    reply[QStringLiteral("name")] = m_localName;
    reply[QStringLiteral("os")] = platform::osName();
    reply[QStringLiteral("port")] = m_port;
    reply[QStringLiteral("fp")] = QString::fromLatin1(m_fingerprint.toHex());
    reply[QStringLiteral("macs")] = networkInfo().value(QStringLiteral("macs"));
    m_discovery->writeDatagram(toLine(reply), datagram.senderAddress(), static_cast<quint16>(datagram.senderPort()));
  }
}

} // namespace deskflow::fileshare
