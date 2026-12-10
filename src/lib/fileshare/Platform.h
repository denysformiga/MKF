/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QString>
#include <QStringList>

#include <functional>

namespace deskflow::fileshare::platform {

//! Where the paste shortcut was pressed (the file manager window).
struct PasteTarget
{
  quintptr window = 0;
};

//! Called by the platform key interceptor (from any thread) when the paste
//! shortcut is pressed in the file manager. Return true to take over the paste.
using PasteRequestHandler = std::function<bool(const PasteTarget &target)>;

//! Prepares the process (macOS: no Dock icon) and installs the paste
//! shortcut interceptor. Must be called from the main thread.
void init(PasteRequestHandler handler);
void shutdown();

//! Changes every time the system clipboard changes.
quint64 clipboardChangeCount();

//! The files currently on the clipboard, or an empty list.
QStringList clipboardFiles();

//! Command line argument of deskflow-core for printClipboardFiles().
inline constexpr char kClipboardHelperArg[] = "--fileshare-clipboard-files";

//! Helper mode (Windows): prints the files on the clipboard, one per line in
//! UTF-8, and returns the exit code. The elevated core runs it as the logged
//! on user, because SYSTEM does not see the files copied in Explorer.
int printClipboardFiles();

//! Puts files on the clipboard as if they had been copied (Windows: cut) in
//! the file manager. Returns the clipboard change count after the write.
quint64 writeClipboardFiles(const QStringList &paths);

//! Replays the paste shortcut into the file manager window.
void sendPaste(const PasteTarget &target);

//! Folder for files being received (same volume as the user's files).
QString stagingRoot();

//! Name of the paste shortcut on this system, for messages.
QString pasteShortcutText();

//! Runs a callable with the identity of the logged in user (Windows: the
//! core may run as SYSTEM; files must be created as the user).
void runAsUser(const std::function<void()> &work);

} // namespace deskflow::fileshare::platform
