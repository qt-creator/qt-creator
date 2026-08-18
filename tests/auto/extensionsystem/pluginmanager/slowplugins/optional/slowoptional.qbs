import qbs
import "../../../plugin.qbs" as Plugin

Plugin {
    name: "slow_slowoptional"
    files: ["slowoptional.h", "slowoptional.cpp"]
    cpp.defines: base.concat(["SLOWOPTIONAL_LIBRARY"])
}
