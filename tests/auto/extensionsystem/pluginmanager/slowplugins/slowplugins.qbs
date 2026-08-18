import qbs

Project {
    name: "ExtensionSystem slow-stopping plugins autotests"
    references: [
        "base/slowbase.qbs",
        "optional/slowoptional.qbs",
        "slow/slowplugin.qbs"
    ]
}
