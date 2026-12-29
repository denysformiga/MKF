/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/FileShareService.h"

#include "base/Log.h"
#include "fileshare/AwayNotice.h"
#include "common/Constants.h"
#include "common/FileShareHooks.h"
#include "common/Settings.h"
#include "common/VersionInfo.h"
#include "fileshare/CursorTrail.h"
#include "fileshare/MicShare.h"
#include "fileshare/PhoneLink.h"
#include "fileshare/ProgressPopup.h"
#include "fileshare/Transfer.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSysInfo>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <chrono>
#include <thread>

namespace deskflow::fileshare {

namespace {

constexpr int kPortOffset = 2;
constexpr int kMaxAttempts = 6;
const QString kCancelled = QStringLiteral("cancelado");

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

void setJobError(ReceiveJob &job, const QString &error)
{
  std::scoped_lock lock(job.resultMutex);
  if (job.error.isEmpty())
    job.error = error;
}

bool isInside(const QString &path, const QString &folder)
{
#if defined(Q_OS_WIN)
  constexpr auto cs = Qt::CaseInsensitive;
#else
  constexpr auto cs = Qt::CaseSensitive;
#endif
  const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(path));
  return clean.startsWith(folder + QLatin1Char('/'), cs) || clean.compare(folder, cs) == 0;
}

//! Waits until the peer closes the connection, so that it has read everything.
void drainUntilClosed(Conn &conn)
{
  char buffer[256];
  while (conn.readSome(buffer, sizeof(buffer), 30000) > 0) {
    // discard
  }
}

} // namespace

FileShareService::FileShareService(Role role, QObject *parent) : QObject(parent), m_role(role)
{
  m_clock.start();
}

FileShareService::~FileShareService()
{
  stop();
}

qint64 FileShareService::nowMs() const
{
  // never 0, so that "copied at 0" means "copied before we started"
  return m_clock.elapsed() + 1000;
}

void FileShareService::start()
{
  using deskflow::fileshare::hooks::isPrimary;
  isPrimary() = m_role == Role::Server;

  m_localName = QSysInfo::machineHostName();
  // the main computer decides; on the others these stay on and it simply doesn't ask
  m_fileCopy = m_role == Role::Client || Settings::value(Settings::Mkf::FileCopy).toBool();
  m_keepAwake = m_role == Role::Client || Settings::value(Settings::Mkf::KeepAwake).toBool();
  m_port = Settings::value(Settings::Core::Port).toInt() + kPortOffset;
  m_serverHost = Settings::value(Settings::Client::RemoteHost).toString();

  m_tls.enabled = Settings::value(Settings::Security::TlsEnabled).toBool();
  m_tls.certificatePath = Settings::value(Settings::Security::Certificate).toString();
  if (QFile certificate(m_tls.certificatePath); m_tls.enabled && certificate.open(QIODevice::ReadOnly)) {
    m_tls.certificatePem = certificate.readAll();
  }
  if (m_role == Role::Server) {
    m_tls.trustedPeersDb = Settings::tlsTrustedClientsDb();
    m_tls.checkPeer = Settings::value(Settings::Security::CheckPeers).toBool();
  } else {
    m_tls.trustedPeersDb = Settings::tlsTrustedServersDb();
    m_tls.checkPeer = true;
  }
  if (!m_tls.enabled) {
    LOG_WARN("file share: TLS is disabled, files will be sent without encryption");
  }

  m_popup = new ProgressPopup();
  {
    auto *trail = new CursorTrail();
    trail->configure(
        Settings::value(Settings::Mkf::CursorTrail).toBool(),
        QColor(Settings::value(Settings::Mkf::CursorTrailColor).toString())
    );
    if (qEnvironmentVariableIsSet("MKF_TEST_TRAIL"))
      QTimer::singleShot(qEnvironmentVariableIntValue("MKF_TEST_TRAIL"), trail, &CursorTrail::trigger);
    m_cursorTrail = trail;
  }
  connect(m_popup, &ProgressPopup::cancelRequested, this, [this] {
    if (!m_job)
      return;
    m_job->cancelled = true;
    {
      std::scoped_lock lock(m_job->resultMutex);
      if (m_job->activeConn != nullptr)
        m_job->activeConn->close();
    }
    m_pullCv.notify_all();
  });

  m_clipboardTimer = new QTimer(this);
  connect(m_clipboardTimer, &QTimer::timeout, this, &FileShareService::pollClipboard);
  m_clipboardTimer->start(400);

  m_pingTimer = new QTimer(this);
  connect(m_pingTimer, &QTimer::timeout, this, [this] {
    QJsonObject ping;
    ping[QStringLiteral("t")] = QStringLiteral("ping");
    // someone works here: the other computer keeps its display awake meanwhile
    // (its screen does not lock or turn off while it is only being looked at)
    if (const int idle = platform::secondsSinceInput(); m_keepAwake && idle >= 0 && idle < 60)
      ping[QStringLiteral("active")] = true;
    sendControl(ping);
  });
  m_pingTimer->start(15000);

  m_cleanupTimer = new QTimer(this);
  connect(m_cleanupTimer, &QTimer::timeout, this, [this] { cleanupStaging(3600); });
  m_cleanupTimer->start(10 * 60 * 1000);

  m_progressTimer = new QTimer(this);
  connect(m_progressTimer, &QTimer::timeout, this, &FileShareService::updatePopup);

  cleanupStaging(0);
  platform::init([this](const platform::PasteTarget &target) { return onPasteShortcut(target); });

  platform::watchPower([this](const QString &state) { onPower(state); });
  if (m_role == Role::Server && Settings::value(Settings::Mkf::MacAwayNotice).toBool()) {
    m_away = new AwayNotice(
        Settings::settingsPath(), [this] { return m_connected.load(); },
        [this] {
          m_popup->showMessage(
              QStringLiteral("O MacBook não conectou"),
              QStringLiteral("Ele responde na rede, mas o MKF dele não. Se reiniciou, pode estar esperando a senha "
                             "do FileVault: digite nele."),
              60000
          );
        },
        this
    );
  }

  // the MKF Android app: needs TLS, which is how phones are paired
  if (!Settings::value(Settings::Mkf::Phones).toBool()) {
    platform::removeSendTo();
  } else if (m_tls.enabled && !m_tls.certificatePem.isEmpty()) {
    m_phoneLink = new PhoneLink(
        m_tls, m_port, m_localName, Settings::tlsDir() + QStringLiteral("/trusted-phones"), m_popup,
        [this](std::function<void()> work) { spawn(std::move(work)); }, this
    );
    m_phoneLink->allow(
        Settings::value(Settings::Mkf::PhoneClipboard).toBool(), Settings::value(Settings::Mkf::PhonePower).toBool()
    );
    // only the file share server already listens on the port
    m_phoneLink->start(m_role == Role::Client);
    platform::installSendTo(QCoreApplication::applicationDirPath() + QStringLiteral("/%1.exe").arg(kAppId));
  } else {
    LOG_WARN("file share: TLS is disabled, the phone app cannot connect");
  }

  // the Mac's microphone in apps on the PC (the PC has VB-Cable, the Mac the microphone)
  if (m_role == Role::Client || Settings::value(Settings::Mkf::MacMic).toBool()) {
    m_mic = std::make_unique<MicShare>(
      m_role == Role::Server, Settings::settingsPath() + QStringLiteral("/mic-default-set"),
      [this](const QJsonObject &message) { sendControl(message); },
      [this](std::function<void()> work) { spawn(std::move(work)); },
      [this](QString &error) { return Conn::connectTo(m_serverHost, m_port, m_tls, error); },
      [this](const QString &title, const QString &detail) {
        QMetaObject::invokeMethod(this, [this, title, detail] { m_popup->showMessage(title, detail, 8000); });
      }
    );
    m_mic->start();
  }

  if (m_role == Role::Server) {
    m_listener = std::make_unique<Listener>();
    QString error;
    // peers are checked after their first message: computers against the
    // trusted clients, phones against the paired phones
    TlsConfig listenerTls = m_tls;
    listenerTls.checkPeer = false;
    if (!m_listener->listen(m_port, listenerTls, error)) {
      LOG_ERR("file share: %s", qPrintable(error));
      m_listener.reset();
    } else {
      spawn([this] { serverAcceptLoop(); });
    }
  } else if (m_serverHost.isEmpty()) {
    LOG_WARN("file share: no server address configured");
  } else {
    spawn([this] { clientControlLoop(); });
  }

  LOG_INFO(
      "file share: ready as %s on port %d (%s)", m_role == Role::Server ? "server" : "client", m_port,
      m_tls.enabled ? "TLS" : "no TLS"
  );
}

void FileShareService::stop()
{
  if (m_stopping.exchange(true))
    return;

  if (m_role == Role::Client) {
    platform::setLidAwake(false);
    QJsonObject bye;
    bye[QStringLiteral("t")] = QStringLiteral("bye");
    bye[QStringLiteral("why")] =
        platform::systemShuttingDown() ? QStringLiteral("shutdown") : QStringLiteral("quit");
    sendControl(bye);
  } else if (platform::systemShuttingDown()) {
    onPower(QStringLiteral("shutdown"));
  }

  platform::shutdown();
  if (m_phoneLink)
    m_phoneLink->stop();
  if (m_mic)
    m_mic->stop();
  if (m_listener)
    m_listener->close();
  {
    std::scoped_lock lock(m_controlMutex);
    if (m_control)
      m_control->close();
  }
  {
    std::scoped_lock lock(m_connsMutex);
    for (const auto &conn : m_conns)
      conn->close();
  }
  if (m_job) {
    m_job->cancelled = true;
  }
  m_pullCv.notify_all();

  // worker threads check m_stopping at least every 200ms
  for (int i = 0; i < 100 && m_activeThreads > 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

  delete m_cursorTrail;
  m_cursorTrail = nullptr;
  delete m_popup;
  m_popup = nullptr;
}

void FileShareService::spawn(std::function<void()> work)
{
  ++m_activeThreads;
  std::thread([this, work = std::move(work)] {
    work();
    --m_activeThreads;
  }).detach();
}

void FileShareService::trackConn(const std::shared_ptr<Conn> &conn, bool add)
{
  std::scoped_lock lock(m_connsMutex);
  if (add) {
    m_conns.insert(conn);
    if (m_stopping)
      conn->close();
  } else {
    m_conns.erase(conn);
  }
}

bool FileShareService::isArmed() const
{
  std::scoped_lock lock(m_stateMutex);
  return m_connected && !m_remoteOfferId.isEmpty() && m_remoteCopiedAt > m_localCopiedAt;
}

bool FileShareService::onPasteShortcut(const platform::PasteTarget &target)
{
  if (m_stopping || !m_fileCopy)
    return false;
  // on the server the keyboard belongs to the other computer while the cursor is there
  if (hooks::isPrimary() && !hooks::cursorHere())
    return false;
  if (!isArmed())
    return false;

  QMetaObject::invokeMethod(this, [this, target] { startPaste(target); }, Qt::QueuedConnection);
  return true;
}

void FileShareService::sendControl(const QJsonObject &message)
{
  if (message.isEmpty())
    return;
  std::shared_ptr<Conn> conn;
  {
    std::scoped_lock lock(m_controlMutex);
    conn = m_control;
  }
  if (!conn)
    return;
  std::scoped_lock lock(m_controlWriteMutex);
  if (!conn->writeLine(toLine(message)))
    conn->close();
}

QJsonObject FileShareService::offerMessage() const
{
  std::scoped_lock lock(m_stateMutex);
  if (m_localOfferId.isEmpty())
    return {};
  QJsonArray names;
  for (const auto &path : m_localFiles) {
    if (names.size() >= 20)
      break;
    names.append(QFileInfo(path).fileName());
  }
  QJsonObject offer;
  offer[QStringLiteral("t")] = QStringLiteral("offer");
  offer[QStringLiteral("id")] = m_localOfferId;
  offer[QStringLiteral("names")] = names;
  offer[QStringLiteral("count")] = static_cast<int>(m_localFiles.size());
  offer[QStringLiteral("age")] = nowMs() - m_localCopiedAt;
  return offer;
}

void FileShareService::pollClipboard()
{
  const quint64 count = platform::clipboardChangeCount();
  if (m_clipboardInitialized && count == m_clipboardCount)
    return;
  const bool first = !m_clipboardInitialized;
  m_clipboardInitialized = true;
  m_clipboardCount = count;
  if (count == m_ownClipboardCount)
    return;

  const QString staging = QDir::cleanPath(QDir::fromNativeSeparators(platform::stagingRoot()));
  platform::ClipboardContent content = platform::clipboardContent();
  QStringList files;
  for (const auto &file : std::as_const(content.files)) {
    if (!isInside(file, staging))
      files.append(file);
  }
  LOG_DEBUG(
      "file share: clipboard changed, %d file(s), %d outside the incoming folder, %d characters, %d bytes of image",
      static_cast<int>(content.files.size()), static_cast<int>(files.size()), static_cast<int>(content.text.size()),
      static_cast<int>(content.png.size())
  );
  // what was copied here also goes to the phones (not what was there when MKF started)
  if (m_phoneLink != nullptr && !first && (content.files.isEmpty() || !files.isEmpty())) {
    content.files = files;
    m_phoneLink->clipboardChanged(content);
  }
  if (files.isEmpty() || !m_fileCopy)
    return;

  {
    std::scoped_lock lock(m_stateMutex);
    m_localOfferId = newId();
    m_localFiles = files;
    m_localCopiedAt = first ? 0 : nowMs();
  }
  LOG_INFO("file share: %d item(s) copied on this computer", static_cast<int>(files.size()));
  sendControl(offerMessage());
}

void FileShareService::onPower(const QString &state)
{
  if (state == QStringLiteral("resume"))
    return;
  if (m_phoneLink && !m_stopping)
    m_phoneLink->announcePower(state);

  QJsonObject message;
  if (m_role == Role::Client) {
    message[QStringLiteral("t")] = QStringLiteral("bye");
    message[QStringLiteral("why")] = state;
    sendControl(message);
  } else if (m_connected && Settings::value(Settings::Mkf::MacSleepWithPc).toBool()) {
    // the Mac sleeps along with this computer
    message[QStringLiteral("t")] = QStringLiteral("power");
    message[QStringLiteral("state")] = state;
    sendControl(message);
    if (m_away != nullptr)
      m_away->expectAway();
    LOG_INFO("file share: told the other computer to sleep (%s here)", qPrintable(state));
  }
}

void FileShareService::handleControlMessage(const QJsonObject &message)
{
  const QString type = message.value(QStringLiteral("t")).toString();
  if (type == QStringLiteral("mic")) {
    if (m_mic)
      m_mic->handleControl(message);
  } else if (type == QStringLiteral("power")) {
    if (m_role == Role::Client) {
      LOG_INFO("file share: the main computer goes to sleep, sleeping too");
      platform::setLidAwake(false);
      platform::requestPower(QStringLiteral("sleep"));
    }
  } else if (type == QStringLiteral("bye")) {
    // after a restart it should come back by itself, anything else is on purpose
    if (m_away != nullptr && message.value(QStringLiteral("why")).toString() != QStringLiteral("shutdown"))
      m_away->expectAway();
  } else if (type == QStringLiteral("hello")) {
    if (m_role == Role::Client)
      platform::setLidAwake(message.value(QStringLiteral("lidAwake")).toBool());
    // the main computer's choice for the cursor trail applies here too
    if (m_role == Role::Client && message.contains(QStringLiteral("trail"))) {
      if (auto *trail = qobject_cast<CursorTrail *>(m_cursorTrail)) {
        trail->configure(
            message.value(QStringLiteral("trail")).toBool(),
            QColor(message.value(QStringLiteral("trailColor")).toString())
        );
      }
    }
    std::scoped_lock lock(m_stateMutex);
    m_peerName = message.value(QStringLiteral("name")).toString();
    const QString version = message.value(QStringLiteral("version")).toString().left(40).simplified();
    LOG_INFO(
        "file share: the other computer runs MKF %s%s",
        version.isEmpty() ? "older than 1.35.4" : qPrintable(version),
        message.value(QStringLiteral("paste")).toBool(true)
            ? ""
            : ", but cannot see its paste shortcut (Accessibility permission missing there)"
    );
  } else if (type == QStringLiteral("offer") && m_fileCopy) {
    QStringList names;
    for (const auto &name : message.value(QStringLiteral("names")).toArray())
      names.append(name.toString());
    const qint64 age = std::max<qint64>(0, message.value(QStringLiteral("age")).toInteger());
    std::scoped_lock lock(m_stateMutex);
    m_remoteOfferId = message.value(QStringLiteral("id")).toString();
    m_remoteNames = names;
    m_remoteCount = message.value(QStringLiteral("count")).toInt();
    m_remoteCopiedAt = std::max<qint64>(1, nowMs() - age);
    LOG_INFO("file share: %d item(s) copied on the other computer", m_remoteCount);
  }
}

void FileShareService::startPaste(const platform::PasteTarget &target)
{
  if (m_busy) {
    m_popup->show();
    return;
  }

  QString offerId;
  QString peerName;
  QStringList names;
  int count = 0;
  {
    std::scoped_lock lock(m_stateMutex);
    offerId = m_remoteOfferId;
    peerName = m_peerName.isEmpty() ? QStringLiteral("outro computador") : m_peerName;
    names = m_remoteNames;
    count = m_remoteCount;
  }
  if (offerId.isEmpty())
    return;

  if (m_readyJob && m_readyJob->offerId == offerId) {
    const auto job = m_readyJob;
    m_readyJob.reset();
    pasteFiles(job, target);
    return;
  }
  if (m_readyJob) {
    QDir(m_readyJob->stagingDir).removeRecursively();
    m_readyJob.reset();
  }

  auto job = std::make_shared<ReceiveJob>();
  job->offerId = offerId;
  job->stagingDir = QDir(platform::stagingRoot()).absoluteFilePath(newId().left(12));
  m_job = job;
  m_busy = true;

  const QString title = count == 1 && !names.isEmpty()
                            ? QStringLiteral("Copiando “%1” de %2").arg(names.first(), peerName)
                            : QStringLiteral("Copiando %1 itens de %2").arg(count).arg(peerName);
  m_popup->showProgress(title);
  m_progressTimer->start(250);
  LOG_INFO("file share: pasting %d item(s) from the other computer", count);

  spawn([this, job, target] {
    platform::runAsUser([this, &job] { downloadWorker(job); });
    QMetaObject::invokeMethod(this, [this, job, target] { finishJob(job, target); }, Qt::QueuedConnection);
  });
}

void FileShareService::updatePopup()
{
  if (!m_job)
    return;
  m_popup->updateProgress(m_job->bytesDone, m_job->bytesTotal, m_job->filesDone, m_job->filesTotal);
}

void FileShareService::finishJob(const std::shared_ptr<ReceiveJob> &job, const platform::PasteTarget &target)
{
  m_progressTimer->stop();
  m_busy = false;
  if (m_job == job)
    m_job.reset();

  QString error;
  {
    std::scoped_lock lock(job->resultMutex);
    error = job->error;
  }
  if (m_stopping)
    return;
  if (!error.isEmpty()) {
    LOG_WARN("file share: paste failed: %s", qPrintable(error));
    if (error == kCancelled)
      m_popup->hide();
    else
      m_popup->showMessage(QStringLiteral("Não foi possível colar os arquivos"), error, 10000);
    QDir(job->stagingDir).removeRecursively();
    return;
  }

  if (hooks::isPrimary() && !hooks::cursorHere()) {
    // the cursor went to the other computer meanwhile: replaying the paste now
    // would send it there, so wait for the next paste shortcut on this computer
    m_readyJob = job;
    m_readyTarget = target;
    m_popup->showMessage(
        QStringLiteral("Arquivos prontos para colar"),
        QStringLiteral("Volte a este computador e pressione %1 na pasta.").arg(platform::pasteShortcutText()), 0
    );
    return;
  }
  pasteFiles(job, target);
}

void FileShareService::pasteFiles(const std::shared_ptr<ReceiveJob> &job, const platform::PasteTarget &target)
{
  QStringList paths;
  {
    std::scoped_lock lock(job->resultMutex);
    for (const auto &path : job->topLevel) {
      if (QFileInfo::exists(path))
        paths.append(path);
    }
  }
  if (paths.isEmpty()) {
    m_popup->showMessage(QStringLiteral("Não foi possível colar os arquivos"), QStringLiteral("nada foi recebido"), 8000);
    return;
  }

  m_ownClipboardCount = platform::writeClipboardFiles(paths);
  m_clipboardCount = m_ownClipboardCount;
  platform::sendPaste(target);

  // Windows moves the files out of the staging folder: drop it once it is empty
  // (rmdir never removes a folder that still has files, e.g. on macOS which copies)
  const QString stagingDir = job->stagingDir;
  QTimer::singleShot(60000, this, [stagingDir] { QDir().rmdir(stagingDir); });

  const qint64 total = job->bytesTotal;
  const QString title = paths.size() == 1 ? QStringLiteral("“%1” colado").arg(QFileInfo(paths.first()).fileName())
                                          : QStringLiteral("%1 itens colados").arg(paths.size());
  m_popup->showMessage(title, ProgressPopup::formatBytes(total), 2500);
  LOG_INFO("file share: pasted %d item(s), %lld bytes", static_cast<int>(paths.size()), static_cast<long long>(total));
}

void FileShareService::cleanupStaging(qint64 olderThanSecs)
{
  const QDir root(platform::stagingRoot());
  if (!root.exists())
    return;
  const auto now = QDateTime::currentDateTime();
  for (const auto &info : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
    const QString path = info.absoluteFilePath();
    if ((m_job && QDir(m_job->stagingDir) == QDir(path)) || (m_readyJob && QDir(m_readyJob->stagingDir) == QDir(path)))
      continue;
    if (info.lastModified().secsTo(now) >= olderThanSecs)
      QDir(path).removeRecursively();
  }
}

// ---------------------------------------------------------------------------
// worker threads

void FileShareService::serverAcceptLoop()
{
  while (!m_stopping && m_listener && !m_listener->isClosed()) {
    auto accepted = m_listener->accept(500);
    if (!accepted)
      continue;
    std::shared_ptr<Conn> conn(accepted.release());
    spawn([this, conn] { serverHandleConnection(conn); });
  }
}

void FileShareService::serverHandleConnection(std::shared_ptr<Conn> conn)
{
  trackConn(conn, true);
  QByteArray line;
  if (!conn->readLine(line, 10000)) {
    trackConn(conn, false);
    return;
  }
  const QJsonObject message = parseMessage(line);
  const QString type = message.value(QStringLiteral("t")).toString();

  if (m_phoneLink != nullptr && PhoneLink::isPhoneMessage(message)) {
    trackConn(conn, false);
    m_phoneLink->handleConnection(conn, message);
    return;
  }
  if (m_tls.enabled && m_tls.checkPeer && !isTrustedFingerprint(m_tls.trustedPeersDb, conn->peerFingerprint())) {
    LOG_WARN("file share: %s is not a trusted computer", qPrintable(conn->peerAddress()));
    conn->close();
    trackConn(conn, false);
    return;
  }

  if (type == QStringLiteral("hello")) {
    {
      std::scoped_lock lock(m_controlMutex);
      if (m_control)
        m_control->close();
      m_control = conn;
    }
    QMetaObject::invokeMethod(this, [this, message] { handleControlMessage(message); }, Qt::QueuedConnection);
    m_connected = true;
    LOG_INFO("file share: connected to %s", qPrintable(conn->peerAddress()));

    // remembered so the app can wake this computer later
    if (const QString mac = platform::macAddressOf(conn->peerAddress()); !mac.isEmpty()) {
      QFile file(Settings::settingsPath() + QStringLiteral("/peer-mac"));
      if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString name = message.value(QStringLiteral("name")).toString().left(80).simplified();
        QStringList peer{mac, conn->peerAddress(), name};
        if (message.value(QStringLiteral("bye")).toBool())
          peer << QStringLiteral("bye");
        file.write(peer.join(QLatin1Char('\n')).toUtf8());
      }
    }
    QFile::remove(Settings::settingsPath() + QStringLiteral("/peer-away"));

    QJsonObject hello;
    hello[QStringLiteral("t")] = QStringLiteral("hello");
    hello[QStringLiteral("v")] = 1;
    hello[QStringLiteral("name")] = m_localName;
    hello[QStringLiteral("version")] = QString::fromLatin1(kVersion);
    hello[QStringLiteral("paste")] = platform::pasteShortcutWatched();
    hello[QStringLiteral("trail")] = Settings::value(Settings::Mkf::CursorTrail).toBool();
    hello[QStringLiteral("trailColor")] = Settings::value(Settings::Mkf::CursorTrailColor).toString();
    hello[QStringLiteral("lidAwake")] = Settings::value(Settings::Mkf::MacLidAwake).toBool();
    sendControl(hello);
    sendControl(offerMessage());
    if (m_mic)
      m_mic->peerConnected();

    controlReadLoop(conn);
    {
      std::scoped_lock lock(m_controlMutex);
      if (m_control == conn) {
        m_control.reset();
        m_connected = false;
        LOG_INFO("file share: disconnected from %s", qPrintable(conn->peerAddress()));
      }
    }
  } else if (type == QStringLiteral("get")) {
    QString offerId;
    QStringList files;
    {
      std::scoped_lock lock(m_stateMutex);
      offerId = m_localOfferId;
      files = m_localFiles;
    }
    if (message.value(QStringLiteral("offer")).toString() != offerId) {
      QJsonObject header;
      header[QStringLiteral("ok")] = false;
      header[QStringLiteral("err")] = QStringLiteral("a cópia mudou no outro computador, copie de novo");
      conn->writeLine(toLine(header));
    } else if (LOG_INFO("file share: the other computer is pasting %d item(s) from here", static_cast<int>(files.size()));
               sendStream(
                   *conn, files, message.value(QStringLiteral("index")).toInt(),
                   message.value(QStringLiteral("offset")).toInteger()
               )) {
      drainUntilClosed(*conn);
    }
  } else if (type == QStringLiteral("audio")) {
    if (m_mic)
      m_mic->serveAudio(conn);
  } else if (type == QStringLiteral("put")) {
    {
      std::scoped_lock lock(m_pullMutex);
      m_pullConns[message.value(QStringLiteral("req")).toString()] = conn;
    }
    m_pullCv.notify_all();
    trackConn(conn, false);
    return; // the downloader owns the connection now
  }

  conn->close();
  trackConn(conn, false);
}

void FileShareService::clientControlLoop()
{
  bool reportedFailure = false;
  while (!m_stopping) {
    QString error;
    auto connected = Conn::connectTo(m_serverHost, m_port, m_tls, error);
    if (!connected) {
      if (!reportedFailure)
        LOG_INFO("file share: waiting for %s:%d (%s)", qPrintable(m_serverHost), m_port, qPrintable(error));
      reportedFailure = true;
      for (int i = 0; i < 30 && !m_stopping; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      continue;
    }
    reportedFailure = false;

    std::shared_ptr<Conn> conn(connected.release());
    trackConn(conn, true);
    {
      std::scoped_lock lock(m_controlMutex);
      m_control = conn;
    }
    QJsonObject hello;
    hello[QStringLiteral("t")] = QStringLiteral("hello");
    hello[QStringLiteral("v")] = 1;
    hello[QStringLiteral("name")] = m_localName;
    hello[QStringLiteral("version")] = QString::fromLatin1(kVersion);
    hello[QStringLiteral("paste")] = platform::pasteShortcutWatched();
    hello[QStringLiteral("bye")] = true; // says when it goes to sleep
    sendControl(hello);
    m_connected = true;
    sendControl(offerMessage());
    LOG_INFO("file share: connected to %s", qPrintable(m_serverHost));

    controlReadLoop(conn);

    {
      std::scoped_lock lock(m_controlMutex);
      if (m_control == conn)
        m_control.reset();
    }
    m_connected = false;
    trackConn(conn, false);
    LOG_INFO("file share: disconnected from %s", qPrintable(m_serverHost));
    for (int i = 0; i < 20 && !m_stopping; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

void FileShareService::controlReadLoop(const std::shared_ptr<Conn> &conn)
{
  QByteArray line;
  // the other side pings every 15 s
  while (!m_stopping && conn->readLine(line, 45000)) {
    const QJsonObject message = parseMessage(line);
    const QString type = message.value(QStringLiteral("t")).toString();
    if (type == QStringLiteral("pull")) {
      if (m_role == Role::Client)
        spawn([this, message] { clientPushStream(message); });
    } else if (type == QStringLiteral("ping")) {
      if (m_keepAwake && message.value(QStringLiteral("active")).toBool())
        platform::declareUserActivity();
    } else {
      QMetaObject::invokeMethod(this, [this, message] { handleControlMessage(message); }, Qt::QueuedConnection);
    }
  }
  conn->close();
}

void FileShareService::clientPushStream(const QJsonObject &pull)
{
  QString error;
  auto connected = Conn::connectTo(m_serverHost, m_port, m_tls, error);
  if (!connected) {
    LOG_WARN("file share: %s", qPrintable(error));
    return;
  }
  std::shared_ptr<Conn> conn(connected.release());
  trackConn(conn, true);

  QJsonObject put;
  put[QStringLiteral("t")] = QStringLiteral("put");
  put[QStringLiteral("req")] = pull.value(QStringLiteral("req")).toString();
  if (conn->writeLine(toLine(put))) {
    QString offerId;
    QStringList files;
    {
      std::scoped_lock lock(m_stateMutex);
      offerId = m_localOfferId;
      files = m_localFiles;
    }
    if (pull.value(QStringLiteral("offer")).toString() != offerId) {
      QJsonObject header;
      header[QStringLiteral("ok")] = false;
      header[QStringLiteral("err")] = QStringLiteral("a cópia mudou no outro computador, copie de novo");
      conn->writeLine(toLine(header));
    } else if (sendStream(
                   *conn, files, pull.value(QStringLiteral("index")).toInt(),
                   pull.value(QStringLiteral("offset")).toInteger()
               )) {
      drainUntilClosed(*conn);
    }
  }
  conn->close();
  trackConn(conn, false);
}

std::shared_ptr<Conn> FileShareService::openDownloadStream(ReceiveJob &job, QString &error)
{
  QJsonObject request;
  request[QStringLiteral("offer")] = job.offerId;
  request[QStringLiteral("index")] = job.index;
  request[QStringLiteral("offset")] = job.offset;

  if (m_role == Role::Client) {
    auto connected = Conn::connectTo(m_serverHost, m_port, m_tls, error);
    if (!connected)
      return nullptr;
    std::shared_ptr<Conn> conn(connected.release());
    request[QStringLiteral("t")] = QStringLiteral("get");
    if (!conn->writeLine(toLine(request))) {
      error = QStringLiteral("a conexão caiu");
      return nullptr;
    }
    return conn;
  }

  // server: ask the client to open a connection and push the files to us
  if (!m_connected) {
    error = QStringLiteral("o outro computador está desconectado");
    return nullptr;
  }
  const QString requestId = newId();
  request[QStringLiteral("t")] = QStringLiteral("pull");
  request[QStringLiteral("req")] = requestId;
  sendControl(request);

  std::unique_lock lock(m_pullMutex);
  m_pullCv.wait_for(lock, std::chrono::seconds(15), [&] {
    return m_stopping || job.cancelled || m_pullConns.count(requestId) > 0;
  });
  const auto it = m_pullConns.find(requestId);
  if (it == m_pullConns.end()) {
    error = QStringLiteral("o outro computador não respondeu");
    return nullptr;
  }
  auto conn = it->second;
  m_pullConns.erase(it);
  return conn;
}

void FileShareService::downloadWorker(const std::shared_ptr<ReceiveJob> &job)
{
  if (!QDir().mkpath(job->stagingDir)) {
    setJobError(*job, QStringLiteral("não foi possível criar a pasta temporária %1").arg(job->stagingDir));
    return;
  }

  QString lastError;
  for (int attempt = 1;; ++attempt) {
    if (job->cancelled || m_stopping) {
      setJobError(*job, kCancelled);
      return;
    }

    QString error;
    const auto conn = openDownloadStream(*job, error);
    ReceiveResult result = ReceiveResult::Retry;
    if (conn) {
      trackConn(conn, true);
      {
        std::scoped_lock lock(job->resultMutex);
        job->activeConn = conn.get();
      }
      result = receiveStream(*conn, *job);
      {
        std::scoped_lock lock(job->resultMutex);
        job->activeConn = nullptr;
      }
      conn->close();
      trackConn(conn, false);
      lastError = QStringLiteral("a conexão com o outro computador caiu");
    } else {
      lastError = error;
      LOG_WARN("file share: %s", qPrintable(error));
    }

    if (result != ReceiveResult::Retry)
      return; // done, or failed with job->error set
    if (job->cancelled || m_stopping) {
      setJobError(*job, kCancelled);
      return;
    }
    if (attempt >= kMaxAttempts) {
      setJobError(*job, lastError);
      return;
    }
    LOG_INFO("file share: transfer interrupted, resuming (attempt %d)", attempt + 1);
    for (int i = 0; i < attempt * 10 && !job->cancelled && !m_stopping; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

} // namespace deskflow::fileshare
