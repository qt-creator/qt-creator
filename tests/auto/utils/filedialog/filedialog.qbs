import qbs

QtcAutotest {
    name: "FileDialog autotest"
    Depends { name: "Utils" }
    files: "tst_filedialog.cpp"
}
