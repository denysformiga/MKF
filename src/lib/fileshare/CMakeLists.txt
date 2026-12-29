# SPDX-FileCopyrightText: (C) 2026 Deskflow file copy fork
# SPDX-License-Identifier: MIT

# Like src/lib/net: link OpenSSL statically on macOS, otherwise deskflow-core
# depends on the build machine's Homebrew OpenSSL and fails to start.
if(APPLE)
  set(OPENSSL_USE_STATIC_LIBS TRUE)
endif()

find_package(Qt6 ${REQUIRED_QT_VERSION} REQUIRED COMPONENTS Widgets Network)
find_package(OpenSSL ${REQUIRED_OPENSSL_VERSION} REQUIRED COMPONENTS SSL Crypto)

add_library(fileshare STATIC
  Audio.h
  AwayNotice.cpp
  AwayNotice.h
  Conn.cpp
  Conn.h
  CursorTrail.cpp
  CursorTrail.h
  FileShareService.cpp
  FileShareService.h
  MicShare.cpp
  MicShare.h
  PhoneLink.cpp
  PhoneLink.h
  Platform.h
  ProgressPopup.cpp
  ProgressPopup.h
  ShakeDetector.h
  Transfer.cpp
  Transfer.h
)

if(WIN32)
  target_sources(fileshare PRIVATE PlatformWin.cpp AudioWin.cpp)
  target_link_libraries(fileshare PRIVATE ws2_32 wtsapi32 userenv shell32 user32 advapi32 ole32 uuid powrprof iphlpapi)
elseif(APPLE)
  target_sources(fileshare PRIVATE PlatformMac.mm AudioMac.mm)
  # per-buffer audio objects need ARC (the rest of the project does not use it)
  set_source_files_properties(AudioMac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  find_library(FILESHARE_AVFOUNDATION AVFoundation)
  find_library(FILESHARE_COREAUDIO CoreAudio)
  find_library(FILESHARE_COREMEDIA CoreMedia)
  target_link_libraries(fileshare PRIVATE ${FILESHARE_AVFOUNDATION} ${FILESHARE_COREAUDIO} ${FILESHARE_COREMEDIA})
  find_library(FILESHARE_COCOA Cocoa)
  find_library(FILESHARE_APPSERVICES ApplicationServices)
  find_library(FILESHARE_IOKIT IOKit)
  target_link_libraries(fileshare PRIVATE ${FILESHARE_COCOA} ${FILESHARE_APPSERVICES} ${FILESHARE_IOKIT})
else()
  target_sources(fileshare PRIVATE PlatformStub.cpp AudioStub.cpp)
endif()

target_link_libraries(fileshare
  PUBLIC
    common
    base
    net
    Qt6::Widgets
    Qt6::Network
    OpenSSL::SSL
    OpenSSL::Crypto
)

option(BUILD_FILESHARE_SELFTEST "Build the file share self test" OFF)
if(BUILD_FILESHARE_SELFTEST)
  add_executable(fileshare-selftest selftest/fileshare-selftest.cpp)
  target_link_libraries(fileshare-selftest fileshare net mt io base arch ${libs})
  if(WIN32)
    target_link_libraries(fileshare-selftest version)
  endif()
endif()
