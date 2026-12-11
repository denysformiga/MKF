/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include "platform/OSXClipboard.h"

//! Converts images on the macOS pasteboard (PNG or TIFF) to and from the
//! IClipboard bitmap format (a Windows DIB).
/*!
Screenshots and images copied on macOS are on the pasteboard as public.png
or public.tiff, never as com.microsoft.bmp, so the BMP converter alone does
not see them. Decoding and encoding use ImageIO.
*/
class OSXClipboardImageConverter : public IOSXClipboardConverter
{
public:
  //! \p uti is the pasteboard type, e.g. public.png
  explicit OSXClipboardImageConverter(CFStringRef uti);
  ~OSXClipboardImageConverter() override = default;

  IClipboard::Format getFormat() const override;
  CFStringRef getOSXFormat() const override;

  //! DIB to PNG/TIFF
  std::string fromIClipboard(const std::string &dib) const override;
  //! PNG/TIFF to a 32-bit BI_RGB DIB
  std::string toIClipboard(const std::string &image) const override;

  //! The image in a file (any type ImageIO reads: JPEG, HEIC, RAW...) as a
  //! DIB, or an empty string when the file is not an image.
  static std::string imageFileToDib(CFURLRef fileUrl);
  //! True when ImageIO can read the file as an image.
  static bool isImageFile(CFURLRef fileUrl);

private:
  CFStringRef m_uti;
};
