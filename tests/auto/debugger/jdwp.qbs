import qbs

QtcAutotest {
    name: "Debugger JDWP autotest"
    Depends { name: "Debugger" }
    Depends { name: "Utils" }
    Depends { name: "Qt.network" }
    Group {
        name: "Test sources"
        files: "tst_jdwp.cpp"
    }
    Group {
        name: "Inferior sources"
        prefix: "jdwp/org/qtproject/jdwptest/"
        files: ["Bare.java", "Helper.java", "Inferior.java", "NativeCall.java",
                "other/Helper.java"]
    }
    Group {
        name: "Inferior native sources"
        prefix: "jdwp/"
        files: ["nativecall.cpp"]
        fileTags: []
    }
    cpp.defines: base.concat(['JDWP_TEST_SOURCE_DIR="' + path + '/jdwp"',
                              'JDWP_TEST_CXX_COMPILER="' + cpp.compilerPath + '"'])
}
