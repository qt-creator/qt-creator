QtcLibrary {
    name: "QtDesignStyle"

    cpp.defines: base.concat("QTDESIGNSTYLE_LIBRARY")

    Depends { name: "Qt.widgets" }

    files: [
        "qtdesignicons.cpp",
        "qtdesignicons.h",
        "qtdesignpainter.cpp",
        "qtdesignpainter.h",
        "qtdesignstyle.cpp",
        "qtdesignstyle.h",
        "qtdesignstyle_global.h",
        "qtdesigntokens.cpp",
        "qtdesigntokens.h",
    ]

    Export {
        Depends { name: "Qt.widgets" }
    }
}
