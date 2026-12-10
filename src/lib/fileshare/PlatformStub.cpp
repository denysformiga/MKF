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

namespace deskflow::fileshare::platform {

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

QStringList clipboardFiles()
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
  return QDir::tempPath() + QStringLiteral("/deskflow-incoming");
}

QString pasteShortcutText()
{
  return QStringLiteral("Ctrl+V");
}

void runAsUser(const std::function<void()> &work)
{
  work();
}

} // namespace deskflow::fileshare::platform
