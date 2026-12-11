/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QStringList>

//! Asks the core to send files to the paired phones: writes a request to the
//! outbox folder, which the core watches (see fileshare/PhoneLink).
bool requestSendToPhone(const QStringList &files);

#if defined(Q_OS_MACOS)
//! Registers the Finder service "Enviar para o celular (MKF)" declared in
//! the app's Info.plist.
void registerSendToPhoneService();
#endif
