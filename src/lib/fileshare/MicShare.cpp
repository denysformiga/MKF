/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/MicShare.h"

#include "base/Log.h"
#include "fileshare/Audio.h"

#include <QDateTime>
#include <QFile>
#include <QJsonDocument>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace deskflow::fileshare {

namespace {

constexpr int kPollMs = 300;
//! keep the microphone on a little after the app stops recording, so a
//! pause between two dictations does not cut the start of the next one
constexpr qint64 kLingerMs = 5000;
//! most audio the source keeps while the network is slow (200 ms)
constexpr std::size_t kMaxQueuedBytes = audio::kSampleRate * 2 / 5;

QByteArray toLine(const QJsonObject &object)
{
  return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject micMessage(bool on)
{
  QJsonObject message;
  message[QStringLiteral("t")] = QStringLiteral("mic");
  message[QStringLiteral("on")] = on;
  return message;
}

} // namespace

MicShare::MicShare(
    bool sink, const QString &defaultMarker, SendControl sendControl, Spawn spawn, Connect connect, Notify notify
)
    : m_sink(sink),
      m_defaultMarker(defaultMarker),
      m_sendControl(std::move(sendControl)),
      m_spawn(std::move(spawn)),
      m_connect(std::move(connect)),
      m_notify(std::move(notify))
{
}

MicShare::~MicShare()
{
  stop();
}

void MicShare::start()
{
  if (m_sink)
    m_spawn([this] { watchLoop(); });
}

void MicShare::stop()
{
  m_stopping = true;
  std::scoped_lock lock(m_mutex);
  if (m_audioConn)
    m_audioConn->close();
  m_cv.notify_all();
}

// ------------------------------------------------------------------ sink

void MicShare::watchLoop()
{
  bool installed = false;
  qint64 lastActive = 0;
  for (int tick = 0; !m_stopping; ++tick) {
    // looking for the cable is slower than checking it: every 3 s
    if (tick % 10 == 0) {
      const bool nowInstalled = audio::cableInstalled();
      if (nowInstalled && !installed) {
        LOG_INFO("microphone: VB-Cable found, the Mac's microphone can be used here");
        if (!QFile::exists(m_defaultMarker)) {
          // once: "CABLE Output" becomes the default microphone (the user can change it later)
          if (audio::makeCableDefaultMic()) {
            QFile marker(m_defaultMarker);
            if (marker.open(QIODevice::WriteOnly))
              marker.write("set\n");
            LOG_INFO("microphone: CABLE Output is now the default microphone");
          }
        }
      } else if (!nowInstalled && tick == 0) {
        LOG_INFO("microphone: VB-Cable is not installed, the Mac's microphone cannot be used here");
      }
      installed = nowInstalled;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (installed && audio::micInUse())
      lastActive = now;
    const bool wanted = lastActive > 0 && now - lastActive < kLingerMs;
    if (wanted != m_inUse) {
      m_inUse = wanted;
      LOG_INFO("microphone: %s", wanted ? "an app is recording, asking for the Mac's microphone" : "released");
      m_sendControl(micMessage(wanted));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
  }
}

void MicShare::peerConnected()
{
  if (m_sink && m_inUse)
    m_sendControl(micMessage(true));
}

void MicShare::serveAudio(const std::shared_ptr<Conn> &conn)
{
  QString error;
  auto player = audio::Player::open(error);
  if (!player) {
    LOG_WARN("microphone: %s", qPrintable(error));
    return;
  }
  LOG_INFO("microphone: receiving the Mac's microphone");
  char buffer[4096];
  long long received = 0;
  int peak = 0;
  while (!m_stopping) {
    const auto n = conn->readSome(buffer, sizeof(buffer), 5000);
    if (n == -2)
      continue; // silence is fine, the source closes when done
    if (n <= 0)
      break;
    // how loud the received audio is, for the log (samples may straddle reads)
    for (int64_t i = (received % 2 == 0 ? 0 : 1); i + 1 < n; i += 2) {
      const int sample = static_cast<int16_t>(static_cast<uint8_t>(buffer[i]) | (static_cast<uint8_t>(buffer[i + 1]) << 8));
      peak = std::max(peak, std::abs(sample));
    }
    received += n;
    player->write(buffer, static_cast<std::size_t>(n));
  }
  LOG_INFO("microphone: stream ended (%lld KB received, peak %d)", received / 1024, peak);
}

// ---------------------------------------------------------------- source

void MicShare::handleControl(const QJsonObject &message)
{
  if (message.value(QStringLiteral("t")).toString() != QStringLiteral("mic"))
    return;
  if (m_sink) {
    // the other computer's side of the story, so one log is enough to see what failed
    const QString log = message.value(QStringLiteral("log")).toString().left(500).simplified();
    const QString notice = message.value(QStringLiteral("notice")).toString().left(500).simplified();
    if (!log.isEmpty())
      LOG_INFO("microphone: on the other computer: %s", qPrintable(log));
    if (!notice.isEmpty())
      m_notify(QStringLiteral("Microfone do Mac"), notice);
    return;
  }
  const bool on = message.value(QStringLiteral("on")).toBool();
  std::scoped_lock lock(m_mutex);
  m_wanted = on;
  if (on && !m_running) {
    m_running = true;
    m_spawn([this] { sourceLoop(); });
  }
  m_cv.notify_all();
}

void MicShare::report(const QString &log, const QString &notice)
{
  LOG_INFO("microphone: %s", qPrintable(log));
  QJsonObject message;
  message[QStringLiteral("t")] = QStringLiteral("mic");
  message[QStringLiteral("log")] = log;
  if (!notice.isEmpty())
    message[QStringLiteral("notice")] = notice;
  m_sendControl(message);
}

void MicShare::sourceLoop()
{
  while (true) {
    {
      std::scoped_lock lock(m_mutex);
      if (!m_wanted || m_stopping) {
        m_running = false;
        return;
      }
    }

    QString error;
    std::shared_ptr<Conn> conn(m_connect(error).release());
    if (!conn) {
      LOG_WARN("microphone: %s", qPrintable(error));
      std::unique_lock lock(m_mutex);
      m_cv.wait_for(lock, std::chrono::seconds(2), [this] { return !m_wanted || m_stopping; });
      continue;
    }
    QJsonObject header;
    header[QStringLiteral("t")] = QStringLiteral("audio");
    header[QStringLiteral("rate")] = audio::kSampleRate;
    header[QStringLiteral("ch")] = audio::kChannels;
    header[QStringLiteral("fmt")] = QStringLiteral("s16le");
    conn->writeLine(toLine(header));
    {
      std::scoped_lock lock(m_mutex);
      m_audioConn = conn;
      m_queue.clear();
    }

    auto capture = audio::Capture::start(
        [this](const int16_t *samples, std::size_t count) {
          std::scoped_lock lock(m_mutex);
          const auto *bytes = reinterpret_cast<const char *>(samples);
          m_queue.insert(m_queue.end(), bytes, bytes + count * sizeof(int16_t));
          if (m_queue.size() > kMaxQueuedBytes) // slow network: drop the oldest audio
            m_queue.erase(m_queue.begin(), m_queue.begin() + static_cast<long>(m_queue.size() - kMaxQueuedBytes));
          m_cv.notify_all();
        },
        [this](const QString &log, const QString &notice) { report(log, notice); }, error
    );
    if (!capture) {
      report(QStringLiteral("could not capture: %1").arg(error), error);
      m_notify(QStringLiteral("Não foi possível emprestar o microfone"), error);
      conn->close();
      std::scoped_lock lock(m_mutex);
      m_audioConn.reset();
      m_wanted = false;
      m_running = false;
      return;
    }
    LOG_INFO("microphone: lending the microphone to the other computer");

    bool sent = true;
    while (sent) {
      std::vector<char> chunk;
      {
        std::unique_lock lock(m_mutex);
        m_cv.wait_for(lock, std::chrono::milliseconds(500), [this] {
          return !m_queue.empty() || !m_wanted || m_stopping;
        });
        if (!m_wanted || m_stopping)
          break;
        chunk.swap(m_queue);
      }
      if (!chunk.empty())
        sent = conn->writeAll(chunk.data(), static_cast<int64_t>(chunk.size()));
    }
    capture.reset();
    conn->close();
    {
      std::scoped_lock lock(m_mutex);
      m_audioConn.reset();
    }
    LOG_INFO("microphone: %s", sent ? "stopped" : "connection lost");
    if (!sent)
      std::this_thread::sleep_for(std::chrono::seconds(1)); // then reconnect while still wanted
  }
}

} // namespace deskflow::fileshare
