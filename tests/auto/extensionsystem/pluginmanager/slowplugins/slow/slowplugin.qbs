import qbs
import "../../../plugin.qbs" as Plugin

Plugin {
    name: "slow_slowplugin"
    files: ["slowplugin.h", "slowplugin.cpp"]
    cpp.defines: base.concat(["SLOWPLUGIN_LIBRARY"])
}
