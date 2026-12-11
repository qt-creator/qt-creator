import qbs

QtcAutotest {
    name: "Debugger qtcwait autotest"
    Depends { name: "Qt.network" }
    files: "tst_qtcwait.cpp"
    cpp.defines: base.concat([
        'QTCWAIT_SOURCE="' + project.ide_source_tree + '/share/qtcreator/harmonyos/qtcwait.cpp"',
        'QTCWAIT_TEST_CXX_COMPILER="' + cpp.compilerPath + '"'
    ])
}
