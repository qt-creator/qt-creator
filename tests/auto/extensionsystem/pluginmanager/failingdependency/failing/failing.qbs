import qbs
import "../../../plugin.qbs" as Plugin

Plugin {
    name: "failingdependency_failing"
    files: ["failing.cpp"]
}
