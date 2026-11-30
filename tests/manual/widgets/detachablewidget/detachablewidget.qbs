import "../common/common.qbs" as Common

CppApplication {
    name: "Manual Test Utils DetachableWidget"

    Depends { name: "Core" }
    Depends { name: "Utils" }

    files: "tst_manual_widgets_detachablewidget.cpp"

    Common {}
}
