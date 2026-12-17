import qbs.Utilities

QtcTool {
    name: "svg2code"
    condition: Qt.svg.present && Utilities.versionCompare(Qt.core.version, "6.9.0") >= 0
    install: false

    Depends { name: "Qt.gui" }
    Depends { name: "Qt.svg"; required: false }

    files: [
        "codegenerator.cpp",
        "codegenerator.h",
        "main.cpp",
    ]
}
