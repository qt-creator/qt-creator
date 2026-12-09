import "../common/common.qbs" as Common

CppApplication {
    name: "Manual Test Utils QtDesignStyle"

    Depends { name: "Core" }
    Depends { name: "Utils" }

    files: "tst_manual_widgets_qtdesignstyle.cpp"

    Common {}
}
