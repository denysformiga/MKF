/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "platform/MSWindowsClipboard.h"

//! "Rich Text Format": the document bytes, as they are (RTF is 7-bit text)
class MSWindowsClipboardRTFConverter : public IMSWindowsClipboardConverter
{
public:
  MSWindowsClipboardRTFConverter() : m_format(RegisterClipboardFormat(L"Rich Text Format"))
  {
  }

  IClipboard::Format getFormat() const override
  {
    return IClipboard::Format::RTF;
  }

  UINT getWin32Format() const override
  {
    return m_format;
  }

  HANDLE fromIClipboard(const std::string &data) const override
  {
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, data.size() + 1);
    if (handle == nullptr)
      return nullptr;
    if (auto *bytes = static_cast<char *>(GlobalLock(handle)); bytes != nullptr) {
      memcpy(bytes, data.data(), data.size());
      bytes[data.size()] = '\0';
      GlobalUnlock(handle);
    }
    return handle;
  }

  std::string toIClipboard(HANDLE data) const override
  {
    const auto *bytes = static_cast<const char *>(GlobalLock(data));
    if (bytes == nullptr)
      return {};
    const SIZE_T size = GlobalSize(data);
    std::string result(bytes, strnlen(bytes, size));
    GlobalUnlock(data);
    return result;
  }

private:
  UINT m_format;
};
