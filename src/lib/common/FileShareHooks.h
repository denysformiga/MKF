/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <atomic>
#include <cstdint>

//! Tiny bridge between the low level input code (platform / deskflow libs)
//! and the file sharing service (fileshare lib), so the low level libs do
//! not need to link against the service.
namespace deskflow::fileshare::hooks {

//! Marker put in dwExtraInfo (Windows) / event user data (macOS) on the key
//! events the file sharing service injects itself, so its own filter ignores them.
inline constexpr std::uintptr_t kInjectedMarker = 0x46534450; // "FSDP"

//! Windows low level keyboard filter. Called from the keyboard hook for every
//! key event while the cursor is on this computer. Return true to swallow the event.
using WindowsKeyFilter = bool (*)(unsigned long vkCode, bool keyUp, std::uintptr_t extraInfo);

inline std::atomic<WindowsKeyFilter> &windowsKeyFilter()
{
  static std::atomic<WindowsKeyFilter> filter{nullptr};
  return filter;
}

//! True while the cursor is on this computer (updated on enter/leave).
inline std::atomic<bool> &cursorHere()
{
  static std::atomic<bool> here{true};
  return here;
}

//! True when this computer is the primary (server) computer.
inline std::atomic<bool> &isPrimary()
{
  static std::atomic<bool> primary{false};
  return primary;
}

//! macOS: change count of the clipboard when the file sharing service last
//! wrote to it (what it received), so it is not sent back as a copy made here.
inline std::atomic<std::int64_t> &receivedClipboardCount()
{
  static std::atomic<std::int64_t> count{-1};
  return count;
}

} // namespace deskflow::fileshare::hooks
