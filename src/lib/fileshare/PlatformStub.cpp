/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// File sharing is only implemented for Windows and macOS; elsewhere the
// service still serves files copied on the other computer's side but
// never intercepts the paste shortcut.

#include "fileshare/Platform.h"

#include <QDir>
#include <QProcess>
#include <QStandardPaths>

namespace deskflow::fileshare::platform {

int secondsSinceInput()
{
  return -1;
}

void declareUserActivity()
{
}

bool pasteShortcutWatched()
{
  return true;
}

void init(PasteRequestHandler)
{
}

void shutdown()
{
}

quint64 clipboardChangeCount()
{
  return 0;
}

ClipboardContent clipboardContent()
{
  return {};
}

quint64 writeClipboardFiles(const QStringList &)
{
  return 0;
}

void sendPaste(const PasteTarget &)
{
}

QString stagingRoot()
{
  return QDir::tempPath() + QStringLiteral("/mkf-incoming");
}

QString pasteShortcutText()
{
  return QStringLiteral("Ctrl+V");
}

QString downloadsDir()
{
  return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
}

quint64 writeClipboardText(const QString &)
{
  return 0;
}

QString osName()
{
  return QStringLiteral("linux");
}

void watchPower(std::function<void(const QString &)>)
{
}

QStringList powerActions()
{
  return {};
}

bool requestPower(const QString &)
{
  return false;
}

bool systemShuttingDown()
{
  return false;
}

QString macAddressOf(const QString &)
{
  return {};
}

void setLidAwake(bool)
{
}

void removeSendTo()
{
}

void installSendTo(const QString &)
{
}

void runAsUser(const std::function<void()> &work)
{
  work();
}

int runUserProgram(const QString &program, const QStringList &arguments, int timeoutMs)
{
  QProcess process;
  process.start(program, arguments);
  if (!process.waitForStarted(5000))
    return -1;
  if (!process.waitForFinished(timeoutMs)) {
    process.kill();
    process.waitForFinished(2000);
    return -1;
  }
  return process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
}

} // namespace deskflow::fileshare::platform
