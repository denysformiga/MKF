/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "fileshare/Conn.h"
#include "fileshare/Platform.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>

class QTimer;

namespace deskflow::fileshare {

struct ReceiveJob;
class AwayNotice;
class MicShare;
class PhoneLink;
class ProgressPopup;

//! Copy files on one computer and paste them in the file manager of the other.
//!
//! The server listens on the Deskflow port + 2; the client keeps a control
//! connection to it. Whenever files are copied, the computer announces an
//! "offer" to the other one. When the paste shortcut is pressed in the file
//! manager and the newest copied files are on the other computer, the files
//! are downloaded into a staging folder, put on the local clipboard and the
//! paste is replayed, so the file manager itself does the final copy/move.
//! Every connection is opened by the client, so only the server listens.
class FileShareService : public QObject
{
  Q_OBJECT
public:
  enum class Role
  {
    Server,
    Client
  };

  explicit FileShareService(Role role, QObject *parent = nullptr);
  ~FileShareService() override;

  void start();
  void stop();

private:
  // any thread
  bool onPasteShortcut(const platform::PasteTarget &target);
  bool isArmed() const;
  void sendControl(const QJsonObject &message);
  void spawn(std::function<void()> work);
  qint64 nowMs() const;

  // main thread
  void pollClipboard();
  void handleControlMessage(const QJsonObject &message);
  //! this computer goes to sleep, shuts down or has woken up
  void onPower(const QString &state);
  void startPaste(const platform::PasteTarget &target);
  void finishJob(const std::shared_ptr<ReceiveJob> &job, const platform::PasteTarget &target);
  void pasteFiles(const std::shared_ptr<ReceiveJob> &job, const platform::PasteTarget &target);
  void updatePopup();
  void cleanupStaging(qint64 olderThanSecs);
  QJsonObject offerMessage() const;

  // worker threads
  void serverAcceptLoop();
  void serverHandleConnection(std::shared_ptr<Conn> conn);
  void clientControlLoop();
  void controlReadLoop(const std::shared_ptr<Conn> &conn);
  void clientPushStream(const QJsonObject &pull);
  void downloadWorker(const std::shared_ptr<ReceiveJob> &job);
  std::shared_ptr<Conn> openDownloadStream(ReceiveJob &job, QString &error);
  void trackConn(const std::shared_ptr<Conn> &conn, bool add);

  const Role m_role;
  TlsConfig m_tls;
  QString m_serverHost;
  int m_port = 24802;
  QString m_localName;

  std::atomic<bool> m_stopping{false};
  std::atomic<bool> m_fileCopy{true};
  std::atomic<bool> m_keepAwake{true};
  std::atomic<int> m_activeThreads{0};
  std::unique_ptr<Listener> m_listener;

  std::mutex m_controlMutex;
  std::mutex m_controlWriteMutex;
  std::shared_ptr<Conn> m_control;
  std::atomic<bool> m_connected{false};

  std::mutex m_connsMutex;
  std::set<std::shared_ptr<Conn>> m_conns;

  // offers (guarded by m_stateMutex)
  mutable std::mutex m_stateMutex;
  QString m_localOfferId;
  QStringList m_localFiles;
  qint64 m_localCopiedAt = 0;
  QString m_remoteOfferId;
  QStringList m_remoteNames;
  int m_remoteCount = 0;
  qint64 m_remoteCopiedAt = 0;
  QString m_peerName;

  // server role: data connections the client opened for our pull requests
  std::mutex m_pullMutex;
  std::condition_variable m_pullCv;
  std::map<QString, std::shared_ptr<Conn>> m_pullConns;

  // main thread state
  QElapsedTimer m_clock;
  QTimer *m_clipboardTimer = nullptr;
  QTimer *m_pingTimer = nullptr;
  QTimer *m_cleanupTimer = nullptr;
  QTimer *m_progressTimer = nullptr;
  quint64 m_clipboardCount = 0;
  quint64 m_ownClipboardCount = 0;
  bool m_clipboardInitialized = false;
  std::atomic<bool> m_busy{false};
  std::shared_ptr<ReceiveJob> m_job;
  std::shared_ptr<ReceiveJob> m_readyJob;
  platform::PasteTarget m_readyTarget;
  ProgressPopup *m_popup = nullptr;
  QWidget *m_cursorTrail = nullptr;
  PhoneLink *m_phoneLink = nullptr;
  AwayNotice *m_away = nullptr;
  std::unique_ptr<MicShare> m_mic;
};

} // namespace deskflow::fileshare
