/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "fileshare/Conn.h"
#include "fileshare/Platform.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>

class QTimer;
class QUdpSocket;

namespace deskflow::fileshare {

class ProgressPopup;
struct ReceiveJob;

//! Sends files to and receives files and text from the MKF Android app.
//!
//! Phones find computers with a UDP broadcast on the file share port + 1 and
//! then open TLS connections to the file share port (the computer never
//! connects to a phone, whose address changes and which is only online while
//! its screen is on). A phone is paired once: both sides show a code that
//! the user confirms on the computer, and the phone's certificate fingerprint
//! is kept in tls/trusted-phones.
//!
//! "Send to phone" (Explorer's Send To menu, the Finder service) writes a
//! small JSON file to the outbox folder; the files are offered to the phones
//! connected now or as soon as one connects. Files sent from a phone are
//! saved in the user's Downloads folder; text goes to the clipboard.
//!
//! What is copied on the computer goes to the connected phones on its own
//! (and to a phone that connects in the next minutes): text and images go
//! straight to the phone's clipboard, copied files are offered for download.
class PhoneLink : public QObject
{
  Q_OBJECT
public:
  //! What the user lets phones do. Call before start().
  //! tells the connected phones that this computer goes to sleep or shuts down
  void announcePower(const QString &state);

  void allow(bool clipboard, bool power)
  {
    m_allowClipboard = clipboard;
    m_allowPower = power;
  }

  using SpawnFunction = std::function<void(std::function<void()>)>;

  PhoneLink(
      const TlsConfig &tls, int port, const QString &localName, const QString &trustedPhonesDb, ProgressPopup *popup,
      SpawnFunction spawn, QObject *parent = nullptr
  );
  ~PhoneLink() override;

  //! Main thread. With ownListener, also listens on the port (computers that
  //! are not the file share server).
  void start(bool ownListener);
  //! Any thread: closes every connection.
  void stop();

  //! Main thread: something new was copied on this computer.
  void clipboardChanged(const platform::ClipboardContent &content);

  //! True for the first message of a connection opened by a phone.
  static bool isPhoneMessage(const QJsonObject &message);
  //! Worker thread: serves a connection opened by a phone, until it closes.
  void handleConnection(const std::shared_ptr<Conn> &conn, const QJsonObject &message);

private:
  bool m_allowClipboard = true;
  bool m_allowPower = true;
  struct Phone
  {
    QString id; //!< certificate fingerprint, hex
    QString name;
    std::shared_ptr<Conn> conn;
    std::mutex writeMutex;
  };

  struct Push
  {
    QString id;
    QStringList files;
    QStringList names;
    qint64 created = 0;
    std::set<QString> announcedTo; //!< phone ids
  };

  //! The latest thing copied on this computer, for the phones.
  struct Clip
  {
    QString id;
    QString kind; //!< "text", "image" or "files"
    QString text;
    QStringList files;
    QStringList names;
    qint64 created = 0;
    std::set<QString> announcedTo; //!< phone ids
  };

  // worker threads
  void acceptLoop();
  void controlSession(const std::shared_ptr<Conn> &conn, const QString &phoneId, const QString &phoneName);
  bool pair(const std::shared_ptr<Conn> &conn, const QString &phoneName, const QByteArray &fingerprint);
  bool sendTo(const std::shared_ptr<Phone> &phone, const QJsonObject &message);
  void serveGet(const std::shared_ptr<Conn> &conn, const QJsonObject &message);
  void receiveFromPhone(const std::shared_ptr<Phone> &phone, const QJsonObject &offer);

  //! Tells the connected phones that the computer is going to sleep, shutting
  //! down or that MKF is closing (any thread; quick).
  //! What the phone needs to wake us and to reach us from outside the
  //! local network: wired MAC addresses and IP addresses (Tailscale included).
  static QJsonObject networkInfo();

  // main thread
  void pollOutbox();
  void announcePushes();
  //! Sends the latest copied thing to the phones that do not have it yet (any thread).
  void announceClip();
  void answerDiscovery();
  void updatePopup();
  QString pairingCode(const QByteArray &phoneFingerprint) const;

  TlsConfig m_tls;
  int m_port;
  QString m_localName;
  QString m_trustedPhonesDb;
  QByteArray m_fingerprint; //!< of our own certificate
  ProgressPopup *m_popup;
  SpawnFunction m_spawn;

  std::atomic<bool> m_stopping{false};
  std::unique_ptr<Listener> m_listener;
  QUdpSocket *m_discovery = nullptr;
  QTimer *m_outboxTimer = nullptr;
  QTimer *m_progressTimer = nullptr;

  std::mutex m_mutex; // guards the members below
  std::map<QString, std::shared_ptr<Phone>> m_phones;
  std::map<QString, Push> m_pushes;
  std::set<std::shared_ptr<Conn>> m_conns;
  std::map<QString, std::shared_ptr<Conn>> m_putConns; //!< by request id
  std::condition_variable m_putCv;
  std::shared_ptr<ReceiveJob> m_receiving;
  QString m_receivingFrom;
  Clip m_clip;
  QString m_textFromPhone; //!< not sent back to the phones
};

} // namespace deskflow::fileshare
