/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "StartWithSystem.h"

#include "common/Constants.h"

#include <QCoreApplication>
#include <QDir>
#include <QSettings>

#if !defined(Q_OS_MACOS)

namespace startWithSystem {

#if defined(Q_OS_WIN)
namespace {
QSettings &runKey()
{
  static QSettings key(
      QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"), QSettings::NativeFormat
  );
  return key;
}
} // namespace

bool isEnabled()
{
  return runKey().contains(kAppName);
}

bool setEnabled(bool enabled)
{
  if (enabled) {
    runKey().setValue(
        kAppName, QStringLiteral("\"%1\"").arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()))
    );
  } else {
    runKey().remove(kAppName);
  }
  runKey().sync();
  return runKey().status() == QSettings::NoError;
}
#else
bool isEnabled()
{
  return false;
}

bool setEnabled(bool)
{
  return false;
}
#endif

} // namespace startWithSystem

#endif
