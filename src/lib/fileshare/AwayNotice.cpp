/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/AwayNotice.h"

#include "base/Log.h"

#include <QFile>
#include <QTcpSocket>
#include <QTimer>

namespace deskflow::fileshare {

namespace {
// two minutes of answers without MKF: a Mac that is only starting up connects sooner
constexpr int kAnswersNeeded = 4;
constexpr int kIntervalMs = 30000;
} // namespace

AwayNotice::AwayNotice(
    const QString &folder, std::function<bool()> connected, std::function<void()> notify, QObject *parent
)
    : QObject(parent),
      m_peerFile(folder + QStringLiteral("/peer-mac")),
      m_awayFile(folder + QStringLiteral("/peer-away")),
      m_connected(std::move(connected)),
      m_notify(std::move(notify)),
      m_timer(new QTimer(this))
{
  connect(m_timer, &QTimer::timeout, this, &AwayNotice::check);
  const int test = qEnvironmentVariableIntValue("MKF_TEST_AWAY_MS");
  m_timer->start(test > 0 ? test : kIntervalMs);
}

void AwayNotice::expectAway()
{
  QFile file(m_awayFile);
  if (file.open(QIODevice::WriteOnly))
    file.write("quiet");
}

void AwayNotice::check()
{
  if (m_connected()) {
    m_answers = 0;
    m_notified = false;
    return;
  }
  if (m_notified || QFile::exists(m_awayFile) || m_socket != nullptr)
    return;

  QFile file(m_peerFile);
  if (!file.open(QIODevice::ReadOnly))
    return;
  // MAC address, IP address, name, and "bye" if it says when it goes to sleep
  const QStringList peer = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
  if (peer.size() < 4 || !peer.at(2).contains(QStringLiteral("Mac"), Qt::CaseInsensitive))
    return;

  m_socket = new QTcpSocket(this);
  const auto done = [this](bool answered) {
    if (m_socket == nullptr)
      return;
    m_socket->disconnect(this);
    m_socket->abort();
    m_socket->deleteLater();
    m_socket = nullptr;
    m_answers = answered ? m_answers + 1 : 0;
    if (m_answers >= kAnswersNeeded && !m_connected()) {
      m_notified = true;
      LOG_INFO("file share: the Mac answers on the network but its MKF does not connect");
      m_notify();
    }
  };
  connect(m_socket, &QTcpSocket::connected, this, [done] { done(true); });
  connect(m_socket, &QTcpSocket::errorOccurred, this, [done] { done(false); });
  QTimer::singleShot(3000, m_socket, [done] { done(false); });
  // the Mac's Remote Login, which also listens while it waits for the password
  m_socket->connectToHost(peer.at(1).trimmed(), 22);
}

} // namespace deskflow::fileshare
