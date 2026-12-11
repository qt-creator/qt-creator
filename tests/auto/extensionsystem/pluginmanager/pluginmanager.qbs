import qbs

Project {
    name: "PluginManager autotests"
    references: [
        "circularplugins/circularplugins.qbs",
        "correctplugins1/correctplugins1.qbs",
        "slowplugins/slowplugins.qbs",
        "softloadableplugins/softloadableplugins.qbs",
        "failingdependency/failingdependency.qbs",
        "test.qbs"
    ]
}
