import qbs 1.0

QtcPlugin {

    name: "LanguageClient"

    Depends { name: "Qt.core" }
    Depends { name: "Qt.testlib"; condition: qtc.withPluginTests }

    Depends { name: "Utils" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "LanguageServerProtocol" }

    Depends { name: "Core" }
    Depends { name: "TextEditor" }
    Depends { name: "McpServerLib" }

    files: [
        "callandtypehierarchy.cpp",
        "callandtypehierarchy.h",
        "client.cpp",
        "client.h",
        "clientrequest.cpp",
        "clientrequest.h",
        "currentdocumentsymbolsrequest.cpp",
        "currentdocumentsymbolsrequest.h",
        "diagnosticmanager.cpp",
        "diagnosticmanager.h",
        "documentsymbolcache.cpp",
        "documentsymbolcache.h",
        "dynamiccapabilities.cpp",
        "dynamiccapabilities.h",
        "foldingrangesupport.cpp",
        "foldingrangesupport.h",
        "inlayhintsupport.cpp",
        "inlayhintsupport.h",
        "languageclient_global.h",
        "languageclienttr.h",
        "languageclientformatter.cpp",
        "languageclientformatter.h",
        "languageclienthoverhandler.cpp",
        "languageclienthoverhandler.h",
        "languageclientfunctionhint.cpp",
        "languageclientfunctionhint.h",
        "languageclientinterface.cpp",
        "languageclientinterface.h",
        "languageclientcompletionassist.cpp",
        "languageclientcompletionassist.h",
        "languageclientmanager.cpp",
        "languageclientmanager.h",
        "languageclientoutline.cpp",
        "languageclientoutline.h",
        "languageclientplugin.cpp",
        "languageclientquickfix.cpp",
        "languageclientquickfix.h",
        "languageclientsettings.cpp",
        "languageclientsettings.h",
        "languageclientsymbolsupport.cpp",
        "languageclientsymbolsupport.h",
        "languageclientutils.cpp",
        "languageclientutils.h",
        "locatorfilter.cpp",
        "locatorfilter.h",
        "lspinspector.cpp",
        "lspinspector.h",
        "mcptools.cpp",
        "mcptools.h",
        "mimetypesaspect.cpp",
        "mimetypesaspect.h",
        "progressmanager.cpp",
        "progressmanager.h",
        "semantichighlightsupport.cpp",
        "semantichighlightsupport.h",
        "snippet.cpp",
        "snippet.h",
        "workspaceeditpreview.cpp",
        "workspaceeditpreview.h",
    ]

    QtcTestFiles {
        files: [
            "languageclientmanager_test.cpp",
            "languageclientmanager_test.h",
            "requiresprojectorfile_test.cpp",
            "requiresprojectorfile_test.h",
        ]
    }

    Group {
        name: "images"
        prefix: "images/"
        fileTags: "qt.core.resource_data"
        files: [
            "languageclient.png",
            "languageclient@2x.png",
            "settingscategory_languageclient.png",
            "settingscategory_languageclient@2x.png",
        ]
    }

    Export {
        Depends { name: "LanguageServerProtocol" }
    }
}
