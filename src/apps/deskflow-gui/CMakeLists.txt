# SPDX-FileCopyrightText: (C) 2024 - 2025 Chris Rizzitello <sithlord48@gmail.com>
# SPDX-FileCopyrightText: (C) 2024 Symless Ltd
# SPDX-License-Identifier: MIT

if(APPLE)
  set(target ${CMAKE_PROJECT_PROPER_NAME})
else()
  set(target ${CMAKE_PROJECT_NAME})
endif()

set(CMAKE_INCLUDE_CURRENT_DIR ON)

if(WIN32)
  set(EXE_DESCRIPTION "${CMAKE_PROJECT_PROPER_NAME} GUI configuration tool")
  set(EXE_ICON "IDI_ICON1 ICON DISCARDABLE \"${CMAKE_SOURCE_DIR}/src/apps/res/deskflow.ico\" ")
  configure_file(${CMAKE_SOURCE_DIR}/src/apps/res/windows.rc.in deskflow.rc)
  set(platform_extra deskflow.rc)
elseif(BUILD_OSX_BUNDLE)
  #setup our bundle plist file
  set(BUNDLE_EXECUTABLE_NAME "${target}")
  set(BUNDLE_BUNDLE_NAME "${target}")
  set(BUNDLE_DISPLAY_NAME "${target}")
  set(BUNDLE_GUI_IDENTIFIER "${CMAKE_PROJECT_REV_FQDN}")
  set(BUNDLE_ICON_FILE ${target}.icns)
  set(BUNDLE_INFO_STRING "${CMAKE_PROJECT_DESCRIPTION}")
  set(BUNDLE_COPYRIGHT "${CMAKE_PROJECT_COPYRIGHT}")
  # the plist is XML: an unescaped & made it invalid, and macOS then showed
  # no icon, called the app damaged and could not keep its permissions
  foreach(_var BUNDLE_INFO_STRING BUNDLE_COPYRIGHT BUNDLE_BUNDLE_NAME BUNDLE_DISPLAY_NAME)
    string(REPLACE "&" "&amp;" ${_var} "${${_var}}")
    string(REPLACE "<" "&lt;" ${_var} "${${_var}}")
    string(REPLACE ">" "&gt;" ${_var} "${${_var}}")
  endforeach()

  configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/../res/deskflow.plist.in
    ${CMAKE_CURRENT_BINARY_DIR}/deskflow.plist
    @ONLY
  )

  # build the .icns with Apple's own tools: macOS shows no icon for some
  # .icns files written by other tools
  set(_icon_png ${CMAKE_SOURCE_DIR}/src/apps/res/mkf-icon-1024.png)
  set(_iconset ${CMAKE_CURRENT_BINARY_DIR}/${target}.iconset)
  set(platform_extra ${CMAKE_CURRENT_BINARY_DIR}/${target}.icns)
  set(_icon_commands)
  foreach(_size 16 32 128 256 512)
    math(EXPR _double "${_size} * 2")
    list(APPEND _icon_commands
      COMMAND sips -z ${_size} ${_size} ${_icon_png} --out ${_iconset}/icon_${_size}x${_size}.png
      COMMAND sips -z ${_double} ${_double} ${_icon_png} --out ${_iconset}/icon_${_size}x${_size}@2x.png
    )
  endforeach()
  add_custom_command(
    OUTPUT ${platform_extra}
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${_iconset}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${_iconset}
    ${_icon_commands}
    COMMAND iconutil -c icns ${_iconset} -o ${platform_extra}
    DEPENDS ${_icon_png}
    VERBATIM
  )
  set_source_files_properties(${platform_extra} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources" GENERATED TRUE)
endif()

add_executable(${target} WIN32 MACOSX_BUNDLE
  ${platform_extra}
  ../res/deskflow.qrc
  deskflow-gui.cpp
)

target_link_libraries(
  ${target}
  gui
  common
  Qt6::Core
  Qt6::Widgets
  Qt6::Network)

install(
  TARGETS ${target}
  RUNTIME_DEPENDENCY_SET guiDeps
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  BUNDLE DESTINATION .
)

if(WIN32)
  set_target_properties(${target} PROPERTIES LINK_FLAGS "/NODEFAULTLIB:LIBCMT")

  install(RUNTIME_DEPENDENCY_SET guiDeps
    ${WIN32_RUNTIME_DEPENDENCY_SET_ARGS}
    PRE_EXCLUDE_REGEXES ${WIN32_PRE_EXCLUDE_REGEXES}
    POST_EXCLUDE_REGEXES ${WIN32_POST_EXCLUDE_REGEXES}
    RUNTIME DESTINATION ${CMAKE_INSTALL_LIBDIR}
  )

  set(QT_DEPENDS_DIR ${CMAKE_BINARY_DIR}/qt-depends)

  add_custom_command(
    TARGET ${target} POST_BUILD
    COMMAND ${DEPLOYQT}
      --no-compiler-runtime
      --no-system-d3d-compiler
      --no-opengl-sw
      --no-quick-import
      --dir "${QT_DEPENDS_DIR}"
      --plugindir "${QT_DEPENDS_DIR}/plugins"
      $<TARGET_FILE:${target}>
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
      ${QT_DEPENDS_DIR}
      $<TARGET_FILE_DIR:${target}>
  )

  install(
    DIRECTORY ${QT_DEPENDS_DIR}/
    DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PATTERN "dx*.dll" EXCLUDE
    PATTERN "icu*.dll" EXCLUDE
  )

elseif(APPLE)
  if (BUILD_OSX_BUNDLE)
    set_target_properties(${target} PROPERTIES
      INSTALL_RPATH "@loader_path/../Libraries;@loader_path/../Frameworks"
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/deskflow.plist"
      XCODE_ATTRIBUTE_ENABLE_HARDENED_RUNTIME YES
    )
    if (APPLE_CODESIGN_DEV)
      configure_mac_codesign(${target})
    endif()
  else()
    set_target_properties(${target} PROPERTIES MACOSX_BUNDLE FALSE)
  endif()
else()
  generate_app_man(${target} "${CMAKE_PROJECT_DESCRIPTION} \\(GUI\\)")
endif()
