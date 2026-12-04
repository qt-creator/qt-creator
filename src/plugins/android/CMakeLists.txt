add_qtc_plugin(Android
  DEPENDS Qt::Xml CmdBridgeClient McpServerLib ProParser
  PLUGIN_DEPENDS Core Debugger Java ProjectExplorer QtSupport
  LONG_DESCRIPTION_MD plugindescription.md
  LICENSE_MD LICENSE.md
  SOURCES
    androidtr.h
    androidbuildapkstep.cpp androidbuildapkstep.h
    androidconfigurations.cpp androidconfigurations.h
    androidconstants.h
    androiddebugsupport.cpp androiddebugsupport.h
    androiddeployqtstep.cpp androiddeployqtstep.h
    androiddevice.cpp androiddevice.h
    androiddeviceinfo.cpp androiddeviceinfo.h
    androidlogcat.cpp androidlogcat.h
    androidjavaclasspath.cpp androidjavaclasspath.h
    androidlogcatcrashparser.cpp androidlogcatcrashparser.h
    androidmanifesteditor.cpp androidmanifesteditor.h
    androidmanifestutils.cpp androidmanifestutils.h
    androidmcpsupport.cpp androidmcpsupport.h
    androidpackageinstallationstep.cpp androidpackageinstallationstep.h
    androidplugin.cpp
    androidqmltoolingsupport.cpp androidqmltoolingsupport.h
    androidqtversion.cpp androidqtversion.h
    androidrunconfiguration.cpp androidrunconfiguration.h
    androidrunner.cpp androidrunner.h
    androidrunnerworker.cpp androidrunnerworker.h
    androidsdkdownloader.cpp androidsdkdownloader.h
    androidsdkmanager.cpp androidsdkmanager.h
    androidsdkmanagerdialog.cpp androidsdkmanagerdialog.h
    androidsdkpackage.cpp androidsdkpackage.h
    androidsettingswidget.cpp androidsettingswidget.h
    androidtoolchain.cpp androidtoolchain.h
    androidtoolmenu.cpp androidtoolmenu.h
    androidutils.cpp androidutils.h
    avdcreatordialog.cpp avdcreatordialog.h
    avdmanageroutputparser.cpp avdmanageroutputparser.h
    iconcontainerwidget.cpp iconcontainerwidget.h
    keystorecertificatedialog.cpp keystorecertificatedialog.h
    manifestwizard.cpp manifestwizard.h
    permissionscontainerwidget.h permissionscontainerwidget.cpp
    splashscreencontainerwidget.cpp splashscreencontainerwidget.h
    sdkmanageroutputparser.cpp sdkmanageroutputparser.h
)

extend_qtc_plugin(Android
  CONDITION WITH_TESTS
  SOURCES
    androidsdkmanager_test.cpp androidsdkmanager_test.h
    sdkmanageroutputparser_test.cpp sdkmanageroutputparser_test.h
    android_tst.qrc
)

qtc_add_resources(Android "images"
  PREFIX "/android"
  FILES
    images/androiddevice.png
    images/androiddevice@2x.png
    images/androiddevicesmall.png
    images/androiddevicesmall@2x.png
    images/emulator_overview.png
    images/emulator_overview@2x.png
    images/emulator_powervolumedown.png
    images/emulator_powervolumedown@2x.png
    images/emulator_powervolumeup.png
    images/emulator_powervolumeup@2x.png
    images/emulator_volumedown.png
    images/emulator_volumedown@2x.png
    images/emulator_volumeup.png
    images/emulator_volumeup@2x.png
)

find_package(Qt6 OPTIONAL_COMPONENTS Protobuf ProtobufWellKnownTypes Grpc QUIET)

if (TARGET Android)
  set(feature_text "")
  if (TARGET Qt6::Grpc AND TARGET Qt6::ProtobufWellKnownTypes
      AND TARGET WrapProtoc::WrapProtoc AND Qt6_VERSION VERSION_GREATER_EQUAL 6.10.0)
    set(ANDROID_EMULATOR_VIEW ON)
  else()
    # Without protoc the installed Qt Protobuf and Qt gRPC packages fail to
    # load, so only a package that is not installed counts as missing.
    set(missing "")
    if (Qt6_VERSION VERSION_LESS 6.10.0)
      list(APPEND missing "Qt 6.10 or newer")
    endif()
    if (NOT Qt6Grpc_DIR)
      list(APPEND missing "Qt gRPC")
    endif()
    if (NOT Qt6ProtobufWellKnownTypes_DIR)
      list(APPEND missing "Qt Protobuf")
    endif()
    if (NOT TARGET WrapProtoc::WrapProtoc)
      list(APPEND missing "protoc")
    endif()
    if (missing)
      list(JOIN missing ", " missing)
      set(feature_text "needs ${missing}")
    endif()
  endif()
  add_feature_info("Android emulator view" ANDROID_EMULATOR_VIEW "${feature_text}")
endif()

extend_qtc_plugin(Android
  CONDITION ANDROID_EMULATOR_VIEW
  DEPENDS Qt6::Grpc Qt6::Protobuf Qt6::ProtobufWellKnownTypes
  DEFINES ANDROID_EMULATOR_VIEW
  SOURCES
    emulatorconnection.cpp emulatorconnection.h
    emulatormcp.cpp emulatormcp.h
    emulatorscreen.cpp emulatorscreen.h
    emulatorskin.cpp emulatorskin.h
    emulatorview.cpp emulatorview.h
)

if (ANDROID_EMULATOR_VIEW)
  qt_add_protobuf(Android
    PROTO_FILES emulator/emulator_controller.proto
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/emulator"
  )
  qt_add_grpc(Android CLIENT
    PROTO_FILES emulator/emulator_controller.proto
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/emulator"
  )
  # On Windows and for static libraries, qt_add_protobuf puts the type
  # registration into an object library and passes it on to the users of
  # Android. That object library is in no export set, and nothing links to
  # the plugin, so build the registration into the plugin itself.
  if (TARGET Android_qtprotoreg)
    get_target_property(interface_libs Android INTERFACE_LINK_LIBRARIES)
    list(FILTER interface_libs EXCLUDE REGEX "Android_qtprotoreg")
    set_property(TARGET Android PROPERTY INTERFACE_LINK_LIBRARIES "${interface_libs}")
    target_compile_definitions(Android_qtprotoreg PRIVATE
      "$<GENEX_EVAL:$<TARGET_PROPERTY:Android,COMPILE_DEFINITIONS>>")
    target_sources(Android PRIVATE $<TARGET_OBJECTS:Android_qtprotoreg>)
  endif()
endif()

qtc_add_resources(Android "emulatorskin_testdata"
  CONDITION WITH_TESTS AND ANDROID_EMULATOR_VIEW
  PREFIX "/android"
  FILES
    testdata/emulatorskin/foldable/closed/back.png
    testdata/emulatorskin/foldable/closed/layout
    testdata/emulatorskin/foldable/default/back.png
    testdata/emulatorskin/foldable/default/layout
    testdata/emulatorskin/foldable/open/back.png
    testdata/emulatorskin/foldable/open/layout
    testdata/emulatorskin/malformed/layout
    testdata/emulatorskin/noimages/layout
    testdata/emulatorskin/phone/back.png
    testdata/emulatorskin/phone/layout
    testdata/emulatorskin/phone/mask.png
    testdata/emulatorskin/rotated/back.png
    testdata/emulatorskin/rotated/layout
)
