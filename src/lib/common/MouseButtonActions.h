/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "common/Settings.h"
#include "deskflow/KeyTypes.h"
#include "deskflow/MouseTypes.h"

#include <cstdint>

//! What each extra mouse button does, and the keystroke that does it
/*!
An action is one number so it fits a settings value and a protocol option. It is
either one of the Action values, or kCustom with a shortcut packed into it:
modifiers in bits 24 to 27, the key in bits 0 to 23.
*/
namespace mkf::buttons {

// stored in settings and sent to other computers: only add at the end
enum Action : uint32_t
{
  Default = 0,
  Nothing,
  Copy,
  Paste,
  Cut,
  Undo,
  Redo,
  SelectAll,
  Enter,
  Escape,
  Delete,
  Back,
  Forward,
  NewTab,
  CloseTab,
  ReopenTab,
  ShowDesktop,
  TaskView,
  Screenshot,
  PlayPause,
  NextTrack,
  PreviousTrack,
  Mute,
  VolumeUp,
  VolumeDown,
  ActionCount
};

constexpr uint32_t kCustom = 0x80000000u;

// modifiers of a custom shortcut
constexpr uint32_t kCtrl = 1;
constexpr uint32_t kShift = 2;
constexpr uint32_t kAlt = 4;
constexpr uint32_t kWin = 8;

// the left button is never remapped, it is needed to undo a mistake
constexpr ButtonID kFirstButton = kButtonMiddle;
constexpr ButtonID kLastButton = kButtonExtra1;

struct Shortcut
{
  KeyID key = 0; //!< 0 when there is nothing to press
  KeyModifierMask mods = 0;
};

inline uint32_t custom(uint32_t mods, KeyID key)
{
  return kCustom | ((mods & 0xfu) << 24) | (key & 0xffffffu);
}

//! The setting that holds the action of a button
inline QString settingKey(ButtonID button)
{
  return QStringLiteral("server/mouseButton%1").arg(static_cast<int>(button));
}

//! The action chosen for a button on this computer
inline uint32_t configured(ButtonID button)
{
  const auto value = Settings::value(settingKey(button));
  if (value.isValid())
    return value.toUInt();
  // MKF 1.37.0 only had "side buttons copy and paste"
  if (Settings::value(Settings::Server::SideButtonsCopyPaste).toBool()) {
    if (button == kButtonExtra0)
      return Copy;
    if (button == kButtonExtra1)
      return Paste;
  }
  return Default;
}

//! The keystroke of an action on a Mac or on Windows/Linux
inline Shortcut shortcut(uint32_t action, bool mac)
{
  // the main command key: Command on a Mac, Control elsewhere
  const KeyModifierMask cmd = mac ? KeyModifierSuper : KeyModifierControl;

  if ((action & kCustom) != 0) {
    const uint32_t mods = (action >> 24) & 0xfu;
    Shortcut s{action & 0xffffffu, 0};
    if (mods & kCtrl)
      s.mods |= cmd;
    if (mods & kShift)
      s.mods |= KeyModifierShift;
    if (mods & kAlt)
      s.mods |= KeyModifierAlt;
    if (mods & kWin)
      s.mods |= mac ? KeyModifierControl : KeyModifierSuper;
    if ((s.mods & KeyModifierShift) != 0 && s.key >= 'a' && s.key <= 'z')
      s.key -= 'a' - 'A';
    return s;
  }

  switch (action) {
  case Copy:
    return {'c', cmd};
  case Paste:
    return {'v', cmd};
  case Cut:
    return {'x', cmd};
  case Undo:
    return {'z', cmd};
  case Redo:
    return mac ? Shortcut{'Z', cmd | KeyModifierShift} : Shortcut{'y', cmd};
  case SelectAll:
    return {'a', cmd};
  case Enter:
    return {kKeyReturn, 0};
  case Escape:
    return {kKeyEscape, 0};
  case Delete:
    return {kKeyDelete, 0};
  case Back:
    return mac ? Shortcut{'[', cmd} : Shortcut{kKeyLeft, KeyModifierAlt};
  case Forward:
    return mac ? Shortcut{']', cmd} : Shortcut{kKeyRight, KeyModifierAlt};
  case NewTab:
    return {'t', cmd};
  case CloseTab:
    return {'w', cmd};
  case ReopenTab:
    return {'T', cmd | KeyModifierShift};
  case ShowDesktop:
    return mac ? Shortcut{kKeyF1 + 10, 0} : Shortcut{'d', KeyModifierSuper};
  case TaskView:
    return mac ? Shortcut{kKeyMissionControl, 0} : Shortcut{kKeyTab, KeyModifierSuper};
  case Screenshot:
    return mac ? Shortcut{'$', cmd | KeyModifierShift} : Shortcut{'S', KeyModifierSuper | KeyModifierShift};
  case PlayPause:
    return {kKeyAudioPlay, 0};
  case NextTrack:
    return {kKeyAudioNext, 0};
  case PreviousTrack:
    return {kKeyAudioPrev, 0};
  case Mute:
    return {kKeyAudioMute, 0};
  case VolumeUp:
    return {kKeyAudioUp, 0};
  case VolumeDown:
    return {kKeyAudioDown, 0};
  default:
    return {};
  }
}

} // namespace mkf::buttons
