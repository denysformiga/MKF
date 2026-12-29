# SPDX-FileCopyrightText: (C) 2024 Chris Rizzitello <sithlord48@gmail.com>
# SPDX-License-Identifier: MIT

# HACK This is set when the files is included so its the real path
# calling CMAKE_CURRENT_LIST_DIR after include would return the wrong scope var
set(MY_DIR ${CMAKE_CURRENT_LIST_DIR})
set(OSX_BUNDLE ${BUILD_OSX_BUNDLE})

set(OS_STRING "macos-${BUILD_ARCHITECTURE}")

# MKF: what signs the .app when there is no Developer ID; "-" is ad hoc
set(MKF_CODESIGN_IDENTITY "-" CACHE STRING "Identity that signs MKF.app")

if (OSX_BUNDLE)
  if (APPLE_CODESIGN_DEV)
    install(CODE "execute_process(COMMAND
      ${DEPLOYQT}
      \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
      -hardened-runtime -timestamp \"-codesign=${APPLE_CODESIGN_DEV}\"
    )")
  else()
    # Without a Developer ID the app is signed ad hoc, or with the local
    # certificate of build-local.sh. The Qt frameworks keep the Qt Team ID
    # signature, and dyld refuses to load them into a hardened binary without
    # that ID ("different Team IDs"), so sign the whole bundle again without
    # the hardened runtime.
    install(CODE "execute_process(COMMAND
      ${DEPLOYQT}
      \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
    )
    execute_process(COMMAND codesign --force --deep --sign \"${MKF_CODESIGN_IDENTITY}\"
      \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
      COMMAND_ERROR_IS_FATAL ANY
    )
    # informative only: an ad hoc signature can fail the designated
    # requirement check while the app is signed correctly
    execute_process(COMMAND codesign --verify --deep --verbose=2
      \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_PROJECT_PROPER_NAME}.app\"
    )")
  endif()
  # the app icon, built by src/apps/deskflow-gui
  set(CPACK_PACKAGE_ICON "${CMAKE_BINARY_DIR}/src/apps/deskflow-gui/${CMAKE_PROJECT_PROPER_NAME}.icns")
  set(CPACK_DMG_BACKGROUND_IMAGE "${MY_DIR}/dmg-background.tiff")
  set(CPACK_DMG_DS_STORE_SETUP_SCRIPT "${MY_DIR}/generate_ds_store.applescript")
  set(CPACK_DMG_VOLUME_NAME "${CMAKE_PROJECT_PROPER_NAME}")
  set(CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE ON)
  set(CPACK_GENERATOR "DragNDrop")
endif()
