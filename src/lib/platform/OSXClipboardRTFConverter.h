/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "platform/OSXClipboard.h"

//! public.rtf: the document bytes, as they are
class OSXClipboardRTFConverter : public IOSXClipboardConverter
{
public:
  IClipboard::Format getFormat() const override
  {
    return IClipboard::Format::RTF;
  }

  CFStringRef getOSXFormat() const override
  {
    return CFSTR("public.rtf");
  }

  std::string fromIClipboard(const std::string &data) const override
  {
    return data;
  }

  std::string toIClipboard(const std::string &data) const override
  {
    return data;
  }
};
