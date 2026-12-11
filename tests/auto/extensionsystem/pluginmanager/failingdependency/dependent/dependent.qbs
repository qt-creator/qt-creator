import qbs
import "../../../plugin.qbs" as Plugin

Plugin {
    name: "failingdependency_dependent"
    files: ["dependent.cpp"]
}
