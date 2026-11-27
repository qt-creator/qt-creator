import qbs

QtcAutotest {
    name: "DetachableWidget autotest"
    Depends { name: "Utils" }
    files: "tst_detachablewidget.cpp"
}
