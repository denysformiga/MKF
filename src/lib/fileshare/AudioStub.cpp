/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Audio.h"

namespace deskflow::fileshare::audio {

bool cableInstalled()
{
  return false;
}

bool micInUse()
{
  return false;
}

bool makeCableDefaultMic()
{
  return false;
}

std::unique_ptr<Player> Player::open(QString &error)
{
  error = QStringLiteral("receber o microfone não é suportado neste sistema");
  return nullptr;
}

std::unique_ptr<Capture> Capture::start(Callback, Report, QString &error)
{
  error = QStringLiteral("emprestar o microfone não é suportado neste sistema");
  return nullptr;
}

} // namespace deskflow::fileshare::audio
