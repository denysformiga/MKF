/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "StartWithSystem.h"

#import <ServiceManagement/ServiceManagement.h>

namespace startWithSystem {

bool isEnabled()
{
  if (@available(macOS 13.0, *))
    return SMAppService.mainAppService.status == SMAppServiceStatusEnabled;
  return false;
}

bool setEnabled(bool enabled)
{
  if (@available(macOS 13.0, *)) {
    NSError *error = nil;
    if (enabled)
      return [SMAppService.mainAppService registerAndReturnError:&error];
    return [SMAppService.mainAppService unregisterAndReturnError:&error];
  }
  return false;
}

} // namespace startWithSystem
