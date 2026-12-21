configure_file(app_version.h.cmakein app_version.h ESCAPE_QUOTES)

if(NOT IS_ABSOLUTE "${IDE_ICON_PATH}")
  set(IDE_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/${IDE_ICON_PATH}")
endif()

if (NOT IS_ABSOLUTE ${IDE_LOGO_PATH})
  set(IDE_LOGO_PATH "${CMAKE_CURRENT_SOURCE_DIR}/${IDE_LOGO_PATH}")
endif()
configure_file(app_logo.qrc.cmakein app_logo_cmake.qrc)

# This needs to be explicit like this, to avoid issues with the path
# to the binary in generated SBOMs.
set(qtcreator_props "")
if(APPLE)
  list(APPEND qtcreator_props MACOSX_BUNDLE ON)
endif()
if(WIN32)
  list(APPEND qtcreator_props WIN32_EXECUTABLE ON)
endif()
add_qtc_executable(qtcreator
  DEFINES
    IDE_APP_ID=\"${IDE_APP_ID}\"
  DEPENDS ExtensionSystem Qt::Core Qt::Widgets Utils shared_qtsingleapplication app_version
  SOURCES
    main.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/app_logo_cmake.qrc
    ../tools/qtcreatorcrashhandler/crashhandlersetup.cpp ../tools/qtcreatorcrashhandler/crashhandlersetup.h
  PROPERTIES
    ${qtcreator_props}
    OUTPUT_NAME "${IDE_APP_TARGET}"
  DESTINATION "${IDE_APP_PATH}"
  QTC_RUNNABLE
  QT_APP
)

extend_qtc_executable(qtcreator
  CONDITION APPLE
  DEPENDS ${FWFoundation}
  SOURCES
    main_mac.mm
)

extend_qtc_executable(qtcreator
  CONDITION SHOW_BUILD_DATE
  DEFINES QTC_SHOW_BUILD_DATE
)

# The linker merges the manifest into the one that it generates
extend_qtc_executable(qtcreator
  CONDITION MSVC
  SOURCES qtcreator.manifest
)

if (NOT TARGET qtcreator)
  return()
endif()

# A HAP has nothing next to the application: every library is flattened into libs/<arch>
# and everything else lives among the module's resource files, while this build assumes
# ../lib/qtcreator/plugins and ../share/qtcreator next to the executable. Qt Creator can be
# told both, so the package carries its resources as a resource file directory and the run
# passes the two paths as arguments. The deploy steps of the HarmonyOS plugin read this.
if (OHOS)
  # An IDE on the device has to reach the user's own files, which is what this permission
  # is for; the provisioning profile has to allow it as well.
  qt_add_harmonyos_permission(qtcreator
    NAME ohos.permission.READ_WRITE_USER_FILE
    REASON "Open and save the files you work on"
    USED_SCENE_WHEN always
  )

  # Qt Creator packages what it builds on the device and installs it there with bm, which
  # an application may call with this permission. The profile has to allow it as well.
  qt_add_harmonyos_permission(qtcreator NAME ohos.permission.ALLOW_USE_BM)

  # The default sandbox refuses some command-line tools, such as aa and those in the user's
  # folders. The profile has to allow this permission as well.
  qt_add_harmonyos_permission(qtcreator NAME ohos.permission.CUSTOM_SANDBOX)

  # In that sandbox READ_WRITE_USER_FILE does not open Documents and Download.
  qt_add_harmonyos_permission(qtcreator
    NAME ohos.permission.READ_WRITE_DOCUMENTS_DIRECTORY
    REASON "Open and save the files you work on in Documents"
    USED_SCENE_WHEN always
  )
  qt_add_harmonyos_permission(qtcreator
    NAME ohos.permission.READ_WRITE_DOWNLOAD_DIRECTORY
    REASON "Open and save the files you work on in Download"
    USED_SCENE_WHEN always
  )

  qt_add_harmonyos_permission(qtcreator NAME ohos.permission.PRINT)

  # The device refuses to replace an installed package with one of a lower version code.
  # The project version is IDE_VERSION.
  math(EXPR _harmonyos_version_code "${PROJECT_VERSION_MAJOR} * 1000000 \
+ ${PROJECT_VERSION_MINOR} * 1000 + ${PROJECT_VERSION_PATCH}")
  if (PROJECT_VERSION_MINOR GREATER_EQUAL 1000
      OR PROJECT_VERSION_PATCH GREATER_EQUAL 1000
      OR _harmonyos_version_code GREATER 2147483647)
    message(FATAL_ERROR "The version ${PROJECT_VERSION} has no HarmonyOS version code: \
minor and patch versions must be below 1000, and the code below 2^31")
  endif()
  # A version name consists of letters, digits, '_', '.', '{' and '}' only.
  string(REGEX REPLACE "[^A-Za-z0-9_.{}]" "_" _harmonyos_version_name "${IDE_VERSION_DISPLAY}")
  set_target_properties(qtcreator PROPERTIES
    QT_HARMONYOS_APP_LABEL "${IDE_DISPLAY_NAME}"
    QT_HARMONYOS_APP_VENDOR "${IDE_PUBLISHER}"
    QT_HARMONYOS_APP_VERSION_NAME "${_harmonyos_version_name}"
    QT_HARMONYOS_APP_VERSION_CODE ${_harmonyos_version_code}
    QT_HARMONYOS_APP_ICON "${IDE_LOGO_PATH}/images/logo/256/QtProject-${IDE_ID}.png")

  set(QTC_HARMONYOS_TARGET_SDK_VERSION "" CACHE STRING
    "targetSdkVersion of Qt Creator's HarmonyOS package, as build-profile.json5 names it, \
for example 6.1.0(23) or 26.0.0")
  if (QTC_HARMONYOS_TARGET_SDK_VERSION)
    set_target_properties(qtcreator PROPERTIES
      QT_HARMONYOS_TARGET_SDK_VERSION "${QTC_HARMONYOS_TARGET_SDK_VERSION}")
  endif()

  set(QTC_HARMONYOS_NATIVE_PACKAGE_FILES "" CACHE STRING
    "Files to put into the native package of Qt Creator's HarmonyOS package, \
for example an ssh client and its libraries")

  # Runs what a project built on the device, which needs a process the debugger may trace:
  # the device refuses to execute a file Qt Creator wrote and grants tracing per
  # application, so this goes into the native package, which Qt Creator may execute.
  set(_harmonyos_host_dir "${CMAKE_CURRENT_BINARY_DIR}/harmonyos")
  add_executable(qtchost
    "${PROJECT_SOURCE_DIR}/share/qtcreator/harmonyos/qtchost.cpp"
    "${PROJECT_SOURCE_DIR}/share/qtcreator/harmonyos/qtcload.cpp"
  )
  target_include_directories(qtchost
    PRIVATE "${PROJECT_SOURCE_DIR}/share/qtcreator/harmonyos")
  target_link_libraries(qtchost PRIVATE ${CMAKE_DL_LIBS})
  # In the application's context only what the application itself brought is on the
  # library path, so this depends on the C library alone.
  target_link_options(qtchost PRIVATE -static-libstdc++)
  # What the project on the device built links against is the Qt of the native package,
  # and without a run path of its own the loader offers the bundle's Qt instead, where a
  # module built against another version does not resolve.
  target_link_options(qtchost PRIVATE
    "-Wl,-rpath,/data/app/qtctools.org/qtctools_1.0/lib")
  set_target_properties(qtchost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_harmonyos_host_dir}")

  set(_harmonyos_native_files "\"${_harmonyos_host_dir}/qtchost\"")
  # The Qt a project on the device builds against brings its tools, but not in a package,
  # so they run through qtchost, which a copy under the tool's name turns into that tool.
  # Plain copies, because the package keeps no links.
  foreach(_tool IN ITEMS moc qmake rcc uic cmake_automoc_parser qlalr qtpaths
                         qmltyperegistrar qmlcachegen qmlimportscanner qmlls)
    add_custom_command(TARGET qtchost POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:qtchost>" "${_harmonyos_host_dir}/${_tool}")
    string(APPEND _harmonyos_native_files ",\n        \"${_harmonyos_host_dir}/${_tool}\"")
  endforeach()
  foreach(_file IN LISTS QTC_HARMONYOS_NATIVE_PACKAGE_FILES)
    if(_harmonyos_native_files)
      string(APPEND _harmonyos_native_files ",\n        ")
    endif()
    string(APPEND _harmonyos_native_files "\"${_file}\"")
  endforeach()

  set(_harmonyos_resources "/data/storage/el1/bundle/entry/resources/resfile")
  set(_harmonyos_launch_arguments
    "\"-pluginpath\", \"/data/storage/el1/bundle/libs/arm64\",
        \"-resourcepath\", \"${_harmonyos_resources}/qtcreator\",
        \"-load\", \"HarmonyOS\"")

  # A Qt Creator that runs on a device is of little use without something to build with,
  # and the device executes only what a package brought. The plugin assembles the
  # toolchain out of the device-hosted SDK set in Preferences and puts it into the same
  # native package, which is around 500 MB, so it can be turned off.
  option(QTC_HARMONYOS_DEVICE_TOOLCHAIN
    "Carry a toolchain for building on the device in Qt Creator's HarmonyOS package" ON)

  # Nothing on the device starts Qt Creator with arguments, so an instance that is to be
  # driven from the outside has to be told the port when it is packaged.
  set(QTC_HARMONYOS_MCP_PORT "" CACHE STRING
    "Port Qt Creator's MCP server listens on when it runs on a HarmonyOS device, \
empty to not load the server at all")
  if (QTC_HARMONYOS_MCP_PORT)
    string(APPEND _harmonyos_launch_arguments
      ",\n        \"-load\", \"McpServer\",
        \"-mcp-port\", \"${QTC_HARMONYOS_MCP_PORT}\"")
  endif()

  if (QTC_HARMONYOS_DEVICE_TOOLCHAIN)
    set(_harmonyos_device_toolchain "true")
  else()
    set(_harmonyos_device_toolchain "false")
  endif()

  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/qtcreator-harmonyos-extras.json"
"{
    \"resource-directories\": [
        \"${PROJECT_BINARY_DIR}/${IDE_DATA_PATH}\"
    ],
    \"native-package-files\": [
        ${_harmonyos_native_files}
    ],
    \"launch-arguments\": [
        ${_harmonyos_launch_arguments}
    ],
    \"device-toolchain\": ${_harmonyos_device_toolchain}
}
")
endif()

if (QTC_STATIC_BUILD)
  set(plugins_to_import "")
  set(source_file_content "#include <QtPlugin>\n")
  foreach(plugin IN LISTS __QTC_PLUGINS)
    if(TARGET ${plugin})
      list(APPEND plugins_to_import "${plugin}")
      # TODO ${plugin}Plugin is not correct for all plugins as the class name
      get_target_property(plugin_class ${plugin} QTC_PLUGIN_CLASS_NAME)
      string(APPEND source_file_content "Q_IMPORT_PLUGIN(${plugin_class})\n")
    endif()
  endforeach()

  string(APPEND source_file_content
    "struct ResourcesInitializer {\n"
    "  ResourcesInitializer() {\n")
  foreach(resource_file IN LISTS __QTC_RESOURCE_FILES)
     string(APPEND source_file_content "    Q_INIT_RESOURCE(${resource_file});\n")
  endforeach()
  string(APPEND source_file_content
    "  }\n"
    "} g_resources_initializer;\n")

  file(GENERATE
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/plugin_imports.cpp"
    CONTENT "${source_file_content}"
  )
  extend_qtc_target(qtcreator
    DEPENDS ${plugins_to_import}
    SOURCES "${CMAKE_CURRENT_BINARY_DIR}/plugin_imports.cpp"
  )

  if (TARGET QmlDesigner)
    qt6_import_qml_plugins(qtcreator
      PATH_TO_SCAN "${CMAKE_CURRENT_SOURCE_DIR}/../../share/qtcreator/qmldesigner")
  endif()
endif()

if (WIN32)
  # qtcreator.rc adds the icons Explorer shows on the file types Qt Creator opens
  qtc_add_version_resource(qtcreator "${IDE_DISPLAY_NAME}" ICON
    RESOURCE_FILE qtcreator.rc)
endif()

if (APPLE)
  if (CMAKE_OSX_DEPLOYMENT_TARGET)
    set(MACOSX_DEPLOYMENT_TARGET ${CMAKE_OSX_DEPLOYMENT_TARGET})
  endif()
  set_target_properties(qtcreator PROPERTIES
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/app-Info.plist"
  )
  # Qt asks for permissions through static plugins that qt_finalize_target()
  # links for the usage descriptions in the Info.plist. The chat's voice input
  # needs the microphone.
  if (TARGET Qt6::QDarwinMicrophonePermissionPlugin)
    set_target_properties(qtcreator PROPERTIES
      _qt_has_QDarwinMicrophonePermissionPlugin_usage_description TRUE)
    qt_import_plugins(qtcreator INCLUDE Qt6::QDarwinMicrophonePermissionPlugin)
  endif()
  # The profiler's call-stack sampler attaches with task_for_pid(), which the
  # kernel only grants to a binary carrying the debugger entitlement. Packaging
  # signs a release with the file below (see scripts/common.py); a build from the
  # source tree is signed ad-hoc without entitlements, so native sampling does not
  # work there. Sign it with the same file that packaging uses - the whole list,
  # not the debugger entitlement alone - so a source build behaves like a released
  # one.
  qtc_sign_with_entitlements(qtcreator
    "${QtCreator_SOURCE_DIR}/dist/installer/mac/Qt Creator.entitlements")
  # icon
  ## Roughly check for Xcode 26 tools for the default icon generation method
  if(${CMAKE_C_COMPILER_ID} STREQUAL "AppleClang"
      AND ${CMAKE_C_COMPILER_VERSION} VERSION_GREATER_EQUAL 17.0.0.17000319)
    set(QTC_USE_XCODE_26_FOR_APPICON_DEFAULT ON)
  else()
    set(QTC_USE_XCODE_26_FOR_APPICON_DEFAULT OFF)
  endif()
  option(QTC_USE_XCODE_26_FOR_APPICON
    "Use Xcode 26 tools to generate the app icon from Icon Composer"
    ${QTC_USE_XCODE_26_FOR_APPICON_DEFAULT}
  ) # switch to ON to disable legacy mode
  if(QTC_USE_XCODE_26_FOR_APPICON)
    set(QTCREATOR_APP_ICON "${CMAKE_CURRENT_BINARY_DIR}/qtcreator.icns")
    set(QTCREATOR_ACTOOL_APP_ICON_OUTPUT "${QTCREATOR_APP_ICON}")
    set(QTCREATOR_APP_ICON_ASSET "${IDE_ICON_PATH}/macos/qtcreator.icon")
    set(QTCREATOR_APP_ICON_FILES
      macos/qtcreator.icon/icon.json
      macos/qtcreator.icon/Assets/icon.png
    )
  else()
    set(QTCREATOR_APP_ICON "${IDE_ICON_PATH}/macos/legacy/qtcreator.icns")
    set(QTCREATOR_ACTOOL_APP_ICON_OUTPUT)
    set(QTCREATOR_APP_ICON_ASSET "${CMAKE_CURRENT_BINARY_DIR}/qtcreator-appicon.xcassets")
    set(QTCREATOR_APP_ICON_FILES
      ${QTCREATOR_APP_ICON_ASSET}/qtcreator.iconset/icon_16x16.png
      ${QTCREATOR_APP_ICON_ASSET}/qtcreator.iconset/icon_16x16@2x.png
      ${QTCREATOR_APP_ICON_ASSET}/qtcreator.iconset/icon_128x128.png
      ${QTCREATOR_APP_ICON_ASSET}/qtcreator.iconset/icon_128x128@2x.png
    )
    add_custom_command(
      OUTPUT ${QTCREATOR_APP_ICON_FILES}
      COMMAND
        iconutil -c iconset
        "${QTCREATOR_APP_ICON}"
        -o "${QTCREATOR_APP_ICON_ASSET}/qtcreator.iconset"
      DEPENDS
        "${QTCREATOR_APP_ICON}"
      VERBATIM
    )
  endif()
  set(QTCREATOR_PROJECT_ICONSET_FILES
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_128x128.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_128x128@2x.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_16x16.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_16x16@2x.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_256x256.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_256x256@2x.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_32x32.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_32x32@2x.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_512x512.png
    macos/qtcreator.xcassets/qtcreator-project.iconset/icon_512x512@2x.png
  )
  add_custom_command(
    OUTPUT Assets.car ${QTCREATOR_ACTOOL_APP_ICON_OUTPUT}
    COMMAND
      xcrun actool --app-icon qtcreator --output-partial-info-plist "${CMAKE_CURRENT_BINARY_DIR}/qtcreator.Info.plist"
      --platform macosx --target-device mac --minimum-deployment-target 11.0 --compile "${CMAKE_CURRENT_BINARY_DIR}"
      --bundle-identifier "${IDE_BUNDLE_IDENTIFIER}"
      "${IDE_ICON_PATH}/macos/qtcreator.xcassets" "${QTCREATOR_APP_ICON_ASSET}"
      > /dev/null
    BYPRODUCTS qtcreator.Info.plist
    DEPENDS
      ${QTCREATOR_PROJECT_ICONSET_FILES}
      ${QTCREATOR_APP_ICON_FILES}
    VERBATIM
  )
  add_custom_command(
    OUTPUT qtcreator-project.icns
    COMMAND
      iconutil -c icns
      "${IDE_ICON_PATH}/macos/qtcreator.xcassets/qtcreator-project.iconset"
      -o "${CMAKE_CURRENT_BINARY_DIR}/qtcreator-project.icns"
    DEPENDS
      ${QTCREATOR_PROJECT_ICONSET_FILES}
    VERBATIM
  )
  target_sources(qtcreator
    PRIVATE
      "${CMAKE_CURRENT_BINARY_DIR}/Assets.car"
      ${QTCREATOR_APP_ICON}
      "${CMAKE_CURRENT_BINARY_DIR}/qtcreator-project.icns"
  )
  qtc_copy_to_builddir(copy_icns
    DESTINATION ${IDE_DATA_PATH}
    FILES
      ${CMAKE_CURRENT_BINARY_DIR}/Assets.car
      "${QTCREATOR_APP_ICON}"
      ${IDE_ICON_PATH}/macos/qtcreator.icon/Assets/icon.png
      ${CMAKE_CURRENT_BINARY_DIR}/qtcreator-project.icns
  )
  install(
    FILES
      ${CMAKE_CURRENT_BINARY_DIR}/Assets.car
      "${QTCREATOR_APP_ICON}"
      ${IDE_ICON_PATH}/macos/qtcreator.icon/Assets/icon.png
      ${CMAKE_CURRENT_BINARY_DIR}/qtcreator-project.icns
    DESTINATION ${IDE_DATA_PATH}
  )
endif()

option(QTC_FORCE_XCB "Enables that Qt Creator forces XCB on Linux if QT_QPA_PLATFORM is not set." OFF)
extend_qtc_executable(qtcreator
  CONDITION QTC_FORCE_XCB
  DEFINES
    QTC_FORCE_XCB
)

if ((NOT WIN32) AND (NOT APPLE))
  # install logo
  foreach(size 16 24 32 48 64 128 256 512)
    install(
      FILES ${IDE_LOGO_PATH}/images/logo/${size}/QtProject-${IDE_ID}.png
      DESTINATION share/icons/hicolor/${size}x${size}/apps
    )
  endforeach()
endif()
