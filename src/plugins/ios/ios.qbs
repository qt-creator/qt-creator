import qbs 1.0

QtcPlugin {
    name: "Ios"

    Depends { name: "Core" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "QmakeProjectManager" }
    Depends { name: "CMakeProjectManager" }
    Depends { name: "Debugger" }
    Depends { name: "McpServerLib"; condition: qbs.targetOS.contains("macos") }
    Depends { name: "QtSupport" }
    Depends { name: "Qt"; submodules: ["widgets", "xml", "network"] }

    cpp.frameworks: base.concat(qbs.targetOS.contains("macos") ? ["AppKit", "CoreFoundation", "Foundation", "IOKit", "IOSurface"] : [])

    files: [
        "devicectlutils.cpp",
        "devicectlutils.h",
        "deviceinfo.cpp",
        "deviceinfo.h",
        "iosbuildconfiguration.cpp",
        "iosbuildconfiguration.h",
        "iosbuildstep.cpp",
        "iosbuildstep.h",
        "iosconfigurations.cpp",
        "iosconfigurations.h",
        "iosconstants.h",
        "iosdeploystep.cpp",
        "iosdeploystep.h",
        "iosdevice.cpp",
        "iosdevice.h",
        "iosdsymbuildstep.cpp",
        "iosdsymbuildstep.h",
        "iosplugin.cpp",
        "iosprobe.cpp",
        "iosprobe.h",
        "iosqtversion.cpp",
        "iosqtversion.h",
        "iosrunconfiguration.cpp",
        "iosrunconfiguration.h",
        "iosrunner.cpp",
        "iosrunner.h",
        "iossettingspage.cpp",
        "iossettingspage.h",
        "iossimulator.cpp",
        "iossimulator.h",
        "iostoolhandler.cpp",
        "iostoolhandler.h",
        "iostr.h",
        "simulatorcontrol.cpp",
        "simulatorcontrol.h",
    ]

    Group {
        name: "Simulator screen"
        condition: qbs.targetOS.contains("macos")
        files: [
            "devicechrome.h",
            "devicechrome.mm",
            "simulatordevice.h",
            "simulatordevice.mm",
            "simulatorkeys.cpp",
            "simulatorkeys.h",
            "simulatormcp.cpp",
            "simulatormcp.h",
            "simulatorscreen.cpp",
            "simulatorscreen.h",
            "simulatorview.cpp",
            "simulatorview.h",
        ]
    }

    QtcTestFiles {
        condition: qtc.withPluginTests && qbs.targetOS.contains("macos")
        files: [
            "simulator_test.cpp",
            "simulator_test.h",
        ]
    }

    Group {
        name: "images"
        fileTags: "qt.core.resource_data"
        files: [
            "images/iosdevice.png",
            "images/iosdevice@2x.png",
            "images/iosdevicesmall.png",
            "images/iosdevicesmall@2x.png",
            "images/simulator_fold.png",
            "images/simulator_fold@2x.png",
            "images/simulator_keyboardlock.png",
            "images/simulator_keyboardlock@2x.png",
            "images/simulator_unfold.png",
            "images/simulator_unfold@2x.png",
        ]
    }
}
