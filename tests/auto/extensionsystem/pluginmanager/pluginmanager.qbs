import qbs

Project {
    name: "PluginManager autotests"
    references: [
        "circularplugins/circularplugins.qbs",
        "correctplugins1/correctplugins1.qbs",
        "failingdependency/failingdependency.qbs",
        "test.qbs"
    ]
}
