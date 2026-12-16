/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

//! Audio for lending a microphone from one computer to another: 48 kHz,
//! mono, 16-bit PCM. The computer without a microphone (Windows) plays what
//! it receives into the VB-Cable virtual cable ("CABLE Input"), so apps record
//! it from "CABLE Output"; the other computer (macOS) captures its microphone.
namespace deskflow::fileshare::audio {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 1;

//! Windows: VB-Cable is installed.
bool cableInstalled();

//! Windows: some app is recording from "CABLE Output" right now.
bool micInUse();

//! Windows: makes "CABLE Output" the default recording device (console,
//! multimedia and communications). Returns false when it could not.
bool makeCableDefaultMic();

//! Plays received audio into "CABLE Input", keeping the delay low.
class Player
{
public:
  virtual ~Player() = default;
  //! Raw 16-bit little endian samples, any length (a split sample is kept).
  virtual void write(const char *data, std::size_t bytes) = 0;

  static std::unique_ptr<Player> open(QString &error);
};

//! Captures the current input device (macOS: with voice processing, i.e.
//! noise and echo reduction) as 48 kHz mono 16-bit samples.
class Capture
{
public:
  using Callback = std::function<void(const int16_t *samples, std::size_t count)>;

  //! What happens with the microphone: \p log for the log of both computers
  //! and, when the user can do something about it, \p notice (else empty).
  using Report = std::function<void(const QString &log, const QString &notice)>;

  virtual ~Capture() = default;

  //! Starts capturing; \p callback runs on an audio thread, \p report on any thread.
  static std::unique_ptr<Capture> start(Callback callback, Report report, QString &error);
};

} // namespace deskflow::fileshare::audio
