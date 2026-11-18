import qbs 1.0

QtcPlugin {
    name: "Git"

    Depends { name: "Qt"; submodules: ["widgets", "network"] }
    Depends { name: "Utils" }
    Depends { name: "KSyntaxHighlighting" }

    Depends { name: "Core" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "TextEditor" }
    Depends { name: "VcsBase" }
    Depends { name: "DiffEditor" }
    Depends { name: "McpServerLib" }

    cpp.defines: base.concat(["QT_NO_FOREACH"])

    Group {
        name: "long description"
        files: "GitDescription.md"
        fileTags: "pluginjson.longDescription"
    }

    files: [
        "annotationhighlighter.cpp",
        "annotationhighlighter.h",
        "branchadddialog.cpp",
        "branchadddialog.h",
        "branchcheckoutdialog.cpp",
        "branchcheckoutdialog.h",
        "branchmodel.cpp",
        "branchmodel.h",
        "branchview.cpp",
        "branchview.h",
        "changeselectiondialog.cpp",
        "changeselectiondialog.h",
        "commitdata.cpp",
        "commitdata.h",
        "git_global.h", "gittr.h",
        "gitclient.cpp",
        "gitclient.h",
        "gitconstants.h",
        "giteditor.cpp",
        "giteditor.h",
        "gitgraphmodel.cpp",
        "gitgraphmodel.h",
        "gitgraphview.cpp",
        "gitgraphview.h",
        "gitgrep.cpp",
        "gitgrep.h",
        "githighlighters.cpp",
        "githighlighters.h",
        "gitplugin.cpp",
        "gitplugin.h",
        "gitsettings.cpp",
        "gitsettings.h",
        "gitsubmiteditor.cpp",
        "gitsubmiteditor.h",
        "gitsubmiteditorwidget.cpp",
        "gitsubmiteditorwidget.h",
        "gitutils.cpp",
        "gitutils.h",
        "instantblame.cpp",
        "instantblame.h",
        "logchangedialog.cpp",
        "logchangedialog.h",
        "mcpsupport.cpp",
        "mcpsupport.h",
        "mergetool.cpp",
        "mergetool.h",
        "remotedialog.cpp",
        "remotedialog.h",
        "remotemodel.cpp",
        "remotemodel.h",
        "stashdialog.cpp",
        "stashdialog.h",
        "temporarypatchfile.cpp",
        "temporarypatchfile.h",
    ]

    Group {
        name: "Gerrit"
        prefix: "gerrit/"
        files: [
            "authenticationdialog.cpp",
            "authenticationdialog.h",
            "branchcombobox.cpp",
            "branchcombobox.h",
            "gerritdialog.cpp",
            "gerritdialog.h",
            "gerritmodel.cpp",
            "gerritmodel.h",
            "gerritoptionspage.cpp",
            "gerritoptionspage.h",
            "gerritparameters.cpp",
            "gerritparameters.h",
            "gerritplugin.cpp",
            "gerritplugin.h",
            "gerritremotechooser.cpp",
            "gerritremotechooser.h",
            "gerritserver.cpp",
            "gerritserver.h",
            "gerritpushdialog.cpp",
            "gerritpushdialog.h",
        ]
    }

    Group {
        name: "images"
        fileTags: "qt.core.resource_data"
        files: [
            "images/arrowup.png",
        ]
    }
}
