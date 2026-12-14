import qbs 1.0

QtcPlugin {
    name: "QmlJSEditor"

    Depends { name: "Qt"; submodules: ["widgets"] }
    Depends { name: "Utils" }
    Depends { name: "QmlEditorWidgets" }
    Depends { name: "QmlJS" }

    Depends { name: "Core" }
    Depends { name: "TextEditor" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "QmlJSTools" }
    Depends { name: "QtSupport" }
    Depends { name: "LanguageClient" }

    files: [
        "qmlexpressionundercursor.cpp",
        "qmlexpressionundercursor.h",
        "qmllsclient.cpp",
        "qmllsclient.h",
        "qmllsclientsettings.cpp",
        "qmllsclientsettings.h",
        "qmllsmovecomponent.cpp",
        "qmllsmovecomponent.h",
        "qmljsautocompleter.cpp",
        "qmljsautocompleter.h",
        "qmljscompletionassist.cpp",
        "qmljscompletionassist.h",
        "qmljscomponentfromobjectdef.cpp",
        "qmljscomponentfromobjectdef.h",
        "qmljscomponentnamedialog.cpp",
        "qmljscomponentnamedialog.h",
        "qmljseditorsettings.cpp",
        "qmljseditorsettings.h",
        "qmljseditor.cpp",
        "qmljseditor.h",
        "qmljseditor_global.h", "qmljseditortr.h",
        "qmljseditorconstants.h",
        "qmljseditordocument.cpp",
        "qmljseditordocument.h",
        "qmljseditordocument_p.h",
        "qmljseditorplugin.cpp",
        "qmljseditorplugin.h",
        "qmljsfilecomponentrenamehandler.cpp",
        "qmljsfilecomponentrenamehandler.h",
        "qmljsfindreferences.cpp",
        "qmljsfindreferences.h",
        "qmljshighlighter.cpp",
        "qmljshighlighter.h",
        "qmljshoverhandler.cpp",
        "qmljshoverhandler.h",
        "qmljsoutline.cpp",
        "qmljsoutline.h",
        "qmljsoutlinetreeview.cpp",
        "qmljsoutlinetreeview.h",
        "qmljsquickfix.cpp",
        "qmljsquickfix.h",
        "qmljsquickfixassist.cpp",
        "qmljsquickfixassist.h",
        "qmljsquickfixes.cpp",
        "qmljsreuse.cpp",
        "qmljsreuse.h",
        "qmljssemantichighlighter.cpp",
        "qmljssemantichighlighter.h",
        "qmljssemanticinfoupdater.cpp",
        "qmljssemanticinfoupdater.h",
        "qmljstextmark.cpp",
        "qmljstextmark.h",
        "qmljswrapinloader.cpp",
        "qmljswrapinloader.h",
        "qmloutlinemodel.cpp",
        "qmloutlinemodel.h",
        "qmltaskmanager.cpp",
        "qmltaskmanager.h",
        "quicktoolbar.cpp",
        "quicktoolbar.h",
    ]

    QtcTestFiles {
        files: [
            "qmljsindenter_test.cpp",
            "qmljsindenter_test.h",
            "qmllsclientsettings_test.cpp",
            "qmllsclientsettings_test.h",
            "qmljsquickfix_test.cpp",
            "qmljsquickfix_test.h",
            "qmljsreformat_test.cpp",
            "qmljsreformat_test.h",
            "qmljsscopeend_test.cpp",
            "qmljsscopeend_test.h",
        ]
    }

    Export {
        Depends { name: "QmlJSTools" }
    }
}
