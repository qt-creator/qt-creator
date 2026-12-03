add_qtc_plugin(Ios
  DEPENDS Qt::Xml
  PLUGIN_DEPENDS Core Debugger ProjectExplorer QmakeProjectManager CMakeProjectManager
  SOURCES
    devicectlutils.cpp
    devicectlutils.h
    deviceinfo.cpp deviceinfo.h
    iosbuildconfiguration.cpp iosbuildconfiguration.h
    iosbuildstep.cpp iosbuildstep.h
    iosconfigurations.cpp iosconfigurations.h
    iosconstants.h
    iosdeploystep.cpp iosdeploystep.h
    iosdevice.cpp iosdevice.h
    iosdsymbuildstep.cpp iosdsymbuildstep.h
    iosplugin.cpp
    iosprobe.cpp iosprobe.h
    iosqtversion.cpp iosqtversion.h
    iosrunconfiguration.cpp iosrunconfiguration.h
    iosrunner.cpp iosrunner.h
    iossettingspage.cpp iossettingspage.h
    iossimulator.cpp iossimulator.h
    iostoolhandler.cpp iostoolhandler.h
    iostr.h
    simulatorcontrol.cpp simulatorcontrol.h
)

extend_qtc_plugin(Ios
  CONDITION APPLE
  DEPENDS ${FWAppKit} ${FWCoreFoundation} ${FWFoundation} ${FWIOKit} ${FWIOSurface} McpServerLib
  SOURCES
    devicechrome.h devicechrome.mm
    simulatordevice.h simulatordevice.mm
    simulatorkeys.cpp simulatorkeys.h
    simulatormcp.cpp simulatormcp.h
    simulatorscreen.cpp simulatorscreen.h
    simulatorview.cpp simulatorview.h
)

extend_qtc_plugin(Ios
  CONDITION APPLE AND WITH_TESTS
  SOURCES simulator_test.cpp simulator_test.h
)

qtc_add_resources(Ios "images"
  PREFIX "/ios"
  FILES
    images/iosdevice.png
    images/iosdevice@2x.png
    images/iosdevicesmall.png
    images/iosdevicesmall@2x.png
    images/simulator_fold.png
    images/simulator_fold@2x.png
    images/simulator_keyboardlock.png
    images/simulator_keyboardlock@2x.png
    images/simulator_unfold.png
    images/simulator_unfold@2x.png
)
