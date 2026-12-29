/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QObject>
#include <QString>

#include <functional>

class QTcpSocket;
class QTimer;

namespace deskflow::fileshare {

//! Main computer: notices a Mac that answers on the network (Remote Login) but
//! whose MKF does not connect, which is what a Mac that restarted and waits for
//! its FileVault password looks like.
class AwayNotice : public QObject
{
  Q_OBJECT
public:
  //! \p folder holds "peer-mac" (who connected last) and "peer-away" (present
  //! while its absence is expected)
  AwayNotice(
      const QString &folder, std::function<bool()> connected, std::function<void()> notify, QObject *parent = nullptr
  );

  //! The other computer went to sleep or MKF was closed there: say nothing
  void expectAway();

private:
  void check();

  QString m_peerFile;
  QString m_awayFile;
  std::function<bool()> m_connected;
  std::function<void()> m_notify;
  QTimer *m_timer;
  QTcpSocket *m_socket = nullptr;
  int m_answers = 0;
  bool m_notified = false;
};

} // namespace deskflow::fileshare
