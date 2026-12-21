import qbs

QtcAutotest {
    name: "FileIconProvider autotest"
    Depends { name: "Utils" }
    files: "tst_fileiconprovider.cpp"
}
