import qbs 1.0

QtcPlugin {
    name: "QtApplicationManagerIntegration"

    Depends { name: "Core" }
    Depends { name: "Debugger" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "QtSupport" }
    Depends { name: "Remote" }
    Depends { name: "Utils" }
    Depends { name: "Qt"; submodules: ["widgets", "network"] }
    Depends { name: "YamlCpp" }

    files: [
        "appmanagerconstants.h",
        "appmanagercmakepackagestep.cpp",
        "appmanagercmakepackagestep.h",
        "appmanagercreatepackagestep.cpp",
        "appmanagercreatepackagestep.h",
        "appmanagerdeployconfigurationautoswitcher.cpp",
        "appmanagerdeployconfigurationautoswitcher.h",
        "appmanagerdeployconfigurationfactory.cpp",
        "appmanagerdeployconfigurationfactory.h",
        "appmanagerdeploypackagestep.cpp",
        "appmanagerdeploypackagestep.h",
        "appmanagerinstallpackagestep.cpp",
        "appmanagerinstallpackagestep.h",
        "appmanagermanifest.cpp",
        "appmanagermanifest.h",
        "appmanagermanifestcache.cpp",
        "appmanagermanifestcache.h",
        "appmanagerplugin.cpp",
        "appmanagerrunconfiguration.cpp",
        "appmanagerrunconfiguration.h",
        "appmanagerruncontrol.cpp",
        "appmanagerruncontrol.h",
        "appmanagerstringaspect.cpp",
        "appmanagerstringaspect.h",
        "appmanagertargetinformation.cpp",
        "appmanagertargetinformation.h",
        "appmanagertr.h",
        "appmanagerutilities.cpp",
        "appmanagerutilities.h",
    ]

    QtcTestFiles {
        files: [
            "appmanager_test.cpp",
            "appmanager_test.h",
        ]
    }
}
