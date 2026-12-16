/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "fileshare/Conn.h"

#include <QJsonObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace deskflow::fileshare {

//! Lends the microphone of the other computer to this one.
//!
//! The computer without a microphone (the "sink": the Windows file share
//! server, with VB-Cable) watches whether an app records from "CABLE Output".
//! When one starts, it sends {"t":"mic","on":true} on the control connection;
//! the other computer (the "source": the Mac) then captures its microphone
//! and opens a connection {"t":"audio"} streaming 48 kHz mono 16-bit PCM,
//! which the sink plays into "CABLE Input". A few seconds after the app stops
//! recording, {"t":"mic","on":false} stops the capture, so the Mac's
//! microphone is only on while it is used.
class MicShare
{
public:
  using SendControl = std::function<void(const QJsonObject &)>;
  using Spawn = std::function<void(std::function<void()>)>;
  using Connect = std::function<std::unique_ptr<Conn>(QString &error)>;
  using Notify = std::function<void(const QString &title, const QString &detail)>;

  //! \p defaultMarker: a file created once "CABLE Output" was made the default microphone
  MicShare(bool sink, const QString &defaultMarker, SendControl sendControl, Spawn spawn, Connect connect, Notify notify);
  ~MicShare();

  void start();
  void stop();

  //! Sink: the other computer (re)connected; tell it whether the mic is wanted.
  void peerConnected();
  //! A "mic" control message. Source: the microphone is wanted or not. Sink:
  //! what the source says about its microphone, {"t":"mic","log":...,"notice":...}.
  void handleControl(const QJsonObject &message);
  //! Sink, worker thread: an {"t":"audio"} connection, until it closes.
  void serveAudio(const std::shared_ptr<Conn> &conn);

private:
  void watchLoop();
  void sourceLoop();
  void report(const QString &log, const QString &notice);

  const bool m_sink;
  QString m_defaultMarker;
  SendControl m_sendControl;
  Spawn m_spawn;
  Connect m_connect;
  Notify m_notify;

  std::atomic<bool> m_stopping{false};
  std::atomic<bool> m_inUse{false};

  // source state
  std::mutex m_mutex;
  std::condition_variable m_cv;
  bool m_wanted = false;
  bool m_running = false;
  std::vector<char> m_queue;
  std::shared_ptr<Conn> m_audioConn;
};

} // namespace deskflow::fileshare
