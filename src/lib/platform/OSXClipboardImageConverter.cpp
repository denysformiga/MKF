/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/OSXClipboardImageConverter.h"

#include "base/Log.h"
#include "platform/OSXClipboardBMPConverter.h"

#include <ApplicationServices/ApplicationServices.h>
#include <ImageIO/ImageIO.h>

#include <QtEndian>

#include <cstdint>

namespace {

constexpr quint32 kInfoHeaderSize = 40;
constexpr quint32 kBiRgb = 0;
constexpr size_t kMaxPixels = 100'000'000; // 400 MB as 32-bit pixels
// larger images are scaled down so they fit the clipboard size limit
// (4096 x 4096 x 4 bytes is 64 MB) and cross over without stalling the mouse
constexpr size_t kMaxSide = 4096;

//! Releases a Core Foundation object when it goes out of scope.
template <typename T> class CfRef
{
public:
  explicit CfRef(T ref = nullptr) : m_ref(ref)
  {
  }
  ~CfRef()
  {
    if (m_ref != nullptr)
      CFRelease(m_ref);
  }
  CfRef(const CfRef &) = delete;
  CfRef &operator=(const CfRef &) = delete;
  T get() const
  {
    return m_ref;
  }

private:
  T m_ref;
};

CFDataRef makeData(const std::string &bytes)
{
  return CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(bytes.data()), bytes.size());
}

//! Windows leaves the fourth byte of 32-bit BI_RGB pixels undefined (often
//! 0), which ImageIO would read as fully transparent: make the image opaque.
std::string opaqueDib(const std::string &dib)
{
  if (dib.size() < kInfoHeaderSize)
    return dib;
  const auto *raw = reinterpret_cast<const quint8 *>(dib.data());
  const auto headerSize = qFromLittleEndian<quint32>(raw);
  const auto bitCount = qFromLittleEndian<quint16>(raw + 14);
  const auto compression = qFromLittleEndian<quint32>(raw + 16);
  if (bitCount != 32 || compression != kBiRgb || headerSize < kInfoHeaderSize || headerSize >= dib.size())
    return dib;

  std::string result = dib;
  for (size_t i = headerSize + 3; i < result.size(); i += 4)
    result[i] = static_cast<char>(0xff);
  return result;
}

} // namespace

OSXClipboardImageConverter::OSXClipboardImageConverter(CFStringRef uti) : m_uti(uti)
{
}

IClipboard::Format OSXClipboardImageConverter::getFormat() const
{
  return IClipboard::Format::Bitmap;
}

CFStringRef OSXClipboardImageConverter::getOSXFormat() const
{
  return m_uti;
}

std::string OSXClipboardImageConverter::fromIClipboard(const std::string &dib) const
{
  // wrap the DIB as a .bmp file, which ImageIO can read
  const std::string bmp = OSXClipboardBMPConverter().fromIClipboard(opaqueDib(dib));
  if (bmp.empty())
    return std::string();

  CfRef<CFDataRef> input(makeData(bmp));
  CfRef<CGImageSourceRef> source(CGImageSourceCreateWithData(input.get(), nullptr));
  if (source.get() == nullptr)
    return std::string();
  CfRef<CGImageRef> image(CGImageSourceCreateImageAtIndex(source.get(), 0, nullptr));
  if (image.get() == nullptr) {
    LOG_DEBUG("could not decode the clipboard bitmap");
    return std::string();
  }

  CfRef<CFMutableDataRef> output(CFDataCreateMutable(kCFAllocatorDefault, 0));
  CfRef<CGImageDestinationRef> destination(CGImageDestinationCreateWithData(output.get(), m_uti, 1, nullptr));
  if (destination.get() == nullptr)
    return std::string();
  CGImageDestinationAddImage(destination.get(), image.get(), nullptr);
  if (!CGImageDestinationFinalize(destination.get())) {
    LOG_DEBUG("could not encode the clipboard image");
    return std::string();
  }

  return std::string(
      reinterpret_cast<const char *>(CFDataGetBytePtr(output.get())), static_cast<size_t>(CFDataGetLength(output.get()))
  );
}

namespace {

//! Decodes the first image of \p source into a 32-bit bottom-up DIB.
std::string sourceToDib(CGImageSourceRef source)
{
  if (source == nullptr || CGImageSourceGetCount(source) == 0)
    return std::string();

  // let ImageIO apply the EXIF orientation and scale big photos down
  const void *keys[] = {
      kCGImageSourceCreateThumbnailFromImageAlways, kCGImageSourceCreateThumbnailWithTransform,
      kCGImageSourceThumbnailMaxPixelSize
  };
  const int maxSide = static_cast<int>(kMaxSide);
  CfRef<CFNumberRef> maxSideNumber(CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &maxSide));
  const void *values[] = {kCFBooleanTrue, kCFBooleanTrue, maxSideNumber.get()};
  CfRef<CFDictionaryRef> options(CFDictionaryCreate(
      kCFAllocatorDefault, keys, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
  ));
  CfRef<CGImageRef> image(CGImageSourceCreateThumbnailAtIndex(source, 0, options.get()));
  if (image.get() == nullptr) {
    LOG_DEBUG("could not decode the pasteboard image");
    return std::string();
  }

  const size_t width = CGImageGetWidth(image.get());
  const size_t height = CGImageGetHeight(image.get());
  if (width == 0 || height == 0 || width > kMaxPixels / height) {
    LOG_DEBUG("ignoring pasteboard image of %zux%zu pixels", width, height);
    return std::string();
  }

  // 32-bit bottom-up BI_RGB DIB: BITMAPINFOHEADER followed by BGRX rows
  const size_t stride = width * 4;
  std::string dib(kInfoHeaderSize + stride * height, '\0');
  auto *header = reinterpret_cast<quint8 *>(dib.data());
  qToLittleEndian<quint32>(kInfoHeaderSize, header);
  qToLittleEndian<qint32>(static_cast<qint32>(width), header + 4);
  qToLittleEndian<qint32>(static_cast<qint32>(height), header + 8);
  qToLittleEndian<quint16>(1, header + 12);  // planes
  qToLittleEndian<quint16>(32, header + 14); // bits per pixel
  qToLittleEndian<quint32>(kBiRgb, header + 16);
  qToLittleEndian<quint32>(static_cast<quint32>(stride * height), header + 20);
  qToLittleEndian<qint32>(2835, header + 24); // 72 dpi
  qToLittleEndian<qint32>(2835, header + 28);

  // draw into the pixel area: little endian premultiplied ARGB is BGRA in
  // memory, and flipping the context stores the rows bottom-up
  CfRef<CGColorSpaceRef> colorSpace(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
  CfRef<CGContextRef> context(CGBitmapContextCreate(
      header + kInfoHeaderSize, width, height, 8, stride, colorSpace.get(),
      static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Little)
  ));
  if (context.get() == nullptr)
    return std::string();

  const CGRect rect = CGRectMake(0, 0, static_cast<CGFloat>(width), static_cast<CGFloat>(height));
  CGContextTranslateCTM(context.get(), 0, static_cast<CGFloat>(height));
  CGContextScaleCTM(context.get(), 1, -1);
  // transparent areas become white, as most apps on Windows would show them
  CGContextSetRGBFillColor(context.get(), 1, 1, 1, 1);
  CGContextFillRect(context.get(), rect);
  CGContextDrawImage(context.get(), rect, image.get());

  LOG_DEBUG("converted pasteboard image %zux%zu to a bitmap", width, height);
  return dib;
}

} // namespace

std::string OSXClipboardImageConverter::toIClipboard(const std::string &bytes) const
{
  CfRef<CFDataRef> input(makeData(bytes));
  CfRef<CGImageSourceRef> source(CGImageSourceCreateWithData(input.get(), nullptr));
  return sourceToDib(source.get());
}

bool OSXClipboardImageConverter::isImageFile(CFURLRef fileUrl)
{
  if (fileUrl == nullptr)
    return false;
  CfRef<CGImageSourceRef> source(CGImageSourceCreateWithURL(fileUrl, nullptr));
  return source.get() != nullptr && CGImageSourceGetType(source.get()) != nullptr &&
         CGImageSourceGetCount(source.get()) > 0;
}

std::string OSXClipboardImageConverter::imageFileToDib(CFURLRef fileUrl)
{
  if (fileUrl == nullptr)
    return std::string();
  CfRef<CGImageSourceRef> source(CGImageSourceCreateWithURL(fileUrl, nullptr));
  return sourceToDib(source.get());
}
