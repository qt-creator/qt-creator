import qbs
import "../../../plugin.qbs" as Plugin

Plugin {
    name: "soft_softplugin3"
    files: ["plugin3.h", "plugin3.cpp"]
    cpp.defines: base.concat(["SOFTPLUGIN3_LIBRARY"])
}
