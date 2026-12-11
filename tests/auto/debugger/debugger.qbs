import qbs

Project {
    name: "Debugger autotests"
    property path debuggerDir: project.ide_source_tree + "/src/plugins/debugger/"
    references: [
        "backends.qbs",
        "bridge.qbs",
        "dapclient.qbs",
        "disassembler.qbs",
        "dumpers.qbs",
        "gdb.qbs",
        "jdwp.qbs",
        "pdb.qbs",
        "protocol.qbs",
        "qtcwait.qbs",
        "offsets.qbs",
        "simplifytypes.qbs",
        "uvsc.qbs",
    ]
}
