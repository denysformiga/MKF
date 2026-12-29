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

//! The MAC address ("AA:BB:CC:DD:EE:FF") of a computer of the local network,
//! given its IPv4 address. Empty if unknown, and elsewhere than on Windows.
QString macAddressOf(const QString &address);

//! macOS: keeps the computer awake with the lid closed while it is on its
//! charger. Needs the administrator password once, asked in a window there.
//! No effect on other systems.
void setLidAwake(bool wanted);

//! Seconds since the last keyboard or mouse input on this computer, -1 if unknown.
int secondsSinceInput();

//! Tells the system the user is active (macOS: wakes the display and keeps it
//! and the screen lock from turning on because of idleness).
void declareUserActivity();

//! Whether the paste shortcut can be seen (macOS: needs the Accessibility permission).
bool pasteShortcutWatched();
void shutdown();

//! Changes every time the system clipboard changes.
quint64 clipboardChangeCount();

//! What is on the clipboard: files, else text, else an image. Content that
//! password managers mark as private (not for clipboard history) is left out.
struct ClipboardContent
{
  QStringList files;
  QString text;
  QByteArray png; //!< the image, as PNG
};

//! Reads the clipboard (Windows: as the logged on user, see printClipboard()).
ClipboardContent clipboardContent();

//! Command line argument of deskflow-core for printClipboard().
inline constexpr char kClipboardHelperArg[] = "--fileshare-clipboard";

//! Helper mode (Windows): prints what is on the clipboard and returns the exit
//! code. The elevated core runs it as the logged on user, because SYSTEM does
//! not see what Explorer and other apps put on the clipboard.
int printClipboard();

//! Puts files on the clipboard as if they had been copied (Windows: cut) in
//! the file manager. Returns the clipboard change count after the write.
quint64 writeClipboardFiles(const QStringList &paths);

//! Replays the paste shortcut into the file manager window.
void sendPaste(const PasteTarget &target);

//! Folder for files being received (same volume as the user's files).
QString stagingRoot();

//! Name of the paste shortcut on this system, for messages.
QString pasteShortcutText();

//! The logged in user's Downloads folder.
QString downloadsDir();

//! Puts text on the clipboard. Returns the clipboard change count after the write.
quint64 writeClipboardText(const QString &text);

//! "windows", "macos" or "linux", for the phone app.
QString osName();

//! Windows: adds "Celular (MKF)" to the user's Send To menu, which runs
//! \p guiExe --send-to-phone with the selected files. No-op elsewhere
//! (macOS uses a Finder service declared by the app bundle).
void installSendTo(const QString &guiExe);

//! Takes "Celular (MKF)" out of the Send To menu again.
void removeSendTo();

//! Calls \p callback with "sleep", "resume" or "shutdown" when the computer is
//! about to sleep, has woken up or is shutting down (on the main thread, or
//! on a system thread right before sleeping: keep it short).
void watchPower(std::function<void(const QString &state)> callback);

//! What a paired phone may ask the computer to do: "sleep", and "hibernate"
//! where it is enabled (Windows).
QStringList powerActions();

//! Puts the computer to sleep or hibernation in a moment (returns at once).
//! False if \p action is not possible here. MKF_POWER_DRY_RUN only logs it.
bool requestPower(const QString &action);

//! True while the computer is shutting down or restarting.
bool systemShuttingDown();

//! Runs a program as the logged in user (Windows: the core may run as SYSTEM)
//! and waits at most \p timeoutMs. Returns its exit code, or -1.
int runUserProgram(const QString &program, const QStringList &arguments, int timeoutMs);

//! Runs a callable with the identity of the logged in user (Windows: the
//! core may run as SYSTEM; files must be created as the user).
void runAsUser(const std::function<void()> &work);

} // namespace deskflow::fileshare::platform
