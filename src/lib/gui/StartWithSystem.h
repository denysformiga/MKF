/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

//! Whether the MKF app opens when the user logs in (Windows: the user's Run
//! key; macOS: a login item). The core itself already starts with Windows as
//! a service; this is for the app and its tray icon.
namespace startWithSystem {
bool isEnabled();
bool setEnabled(bool enabled);
} // namespace startWithSystem
