import qbs
import "../../../plugin.qbs" as Plugin

Plugin {
    name: "slow_slowbase"
    files: ["slowbase.h", "slowbase.cpp"]
    cpp.defines: base.concat(["SLOWBASE_LIBRARY"])
}
