import qbs

QtcAutotest {
    name: "InfoBar autotest"
    Depends { name: "Utils" }
    files: "tst_infobar.cpp"
}
