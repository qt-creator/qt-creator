import qbs.FileInfo
import qbs.Utilities

QtcPlugin {
    name: "Core"

    // Unity LauncherEntry D-Bus API for task bar progress (KDE Plasma etc.).
    property bool useUnityLauncher: qbs.targetOS.contains("unix")
                                    && !qbs.targetOS.contains("macos")

    Depends {
        name: "Qt"
        submodules: ["gui-private", "network", "printsupport", "widgets", "xml"]
    }

    Properties {
        condition: project.qtprofilerWasm
        cpp.defines: base.concat("QTPROFILER_STANDALONE")
    }

    Depends { name: "Utils" }
    Depends { name: "Spinner" }
    Depends { name: "TerminalLib" }
    Depends { name: "qtkeychain" }
    Depends { name: "Qt.dbus"; condition: useUnityLauncher }
    Depends { name: "quickjsng" }

    pluginTestDepends: [
        "BinEditor",
        "TextEditor"
    ]

    cpp.dynamicLibraries: {
        var libs = []
        if (qbs.targetOS.contains("windows")) {
            libs.push("ole32", "user32");
            if (qbs.toolchain.contains("mingw"))
                libs.push("uuid");
        }
        return libs;
    }

    cpp.frameworks: qbs.targetOS.contains("macos") ? ["AppKit"] : undefined

    Properties {
        condition: useUnityLauncher
        cpp.defines: base.concat("QTC_SUPPORT_UNITY_LAUNCHER")
    }

    Group {
        name: "JavaScript engine users"
        condition: !project.qtprofilerWasm
        files: [
            "jsexpander.cpp", "jsexpander.h",
            "locator/javascriptfilter.cpp", "locator/javascriptfilter.h",
        ]
    }

    Group {
        name: "General"
        files: [
            "actionsfilter.cpp",
            "actionsfilter.h",
            "aitaskbutton.cpp",
            "aitaskbutton.h",
            "basefilewizard.cpp",
            "basefilewizard.h",
            "basefilewizardfactory.cpp",
            "basefilewizardfactory.h",
            "core_global.h",
            "coreconstants.h",
            "coreicons.cpp",
            "coreicons.h",
            "corejsextensions.cpp",
            "corejsextensions.h",
            "coreplugin.cpp",
            "coreplugin.h",
            "coreplugintr.h",
            "credentialquery.cpp",
            "credentialquery.h",
            "customlanguagemodels.cpp",
            "customlanguagemodels.h",
            "designmode.cpp",
            "designmode.h",
            "designsysteminspector.cpp",
            "designsysteminspector.h",
            "diffservice.cpp",
            "diffservice.h",
            "documentmanager.cpp",
            "documentmanager.h",
            "editmode.cpp",
            "editmode.h",
            "editortoolbar.cpp",
            "editortoolbar.h",
            "envvarseparatoraspect.cpp",
            "envvarseparatoraspect.h",
            "externaltool.cpp",
            "externaltool.h",
            "externaltoolmanager.cpp",
            "externaltoolmanager.h",
            "fancyactionbar.cpp",
            "fancyactionbar.h",
            "fancytabwidget.cpp",
            "fancytabwidget.h",
            "featureprovider.cpp",
            "featureprovider.h",
            "fileutils.cpp",
            "fileutils.h",
            "findplaceholder.cpp",
            "findplaceholder.h",
            "foldernavigationwidget.cpp",
            "foldernavigationwidget.h",
            "generalsettings.cpp",
            "generalsettings.h",
            "generatedfile.cpp",
            "generatedfile.h",
            "helpitem.cpp",
            "helpitem.h",
            "helplink.h",
            "helpmanager.cpp",
            "helpmanager.h",
            "helpmanager_implementation.h",
            "icontext.cpp",
            "icontext.h",
            "icore.cpp",
            "icore.h",
            "idocument.cpp",
            "idocument.h",
            "idocumentfactory.cpp",
            "idocumentfactory.h",
            "ifilewizardextension.h",
            "imode.cpp",
            "imode.h",
            "inavigationwidgetfactory.cpp",
            "inavigationwidgetfactory.h",
            "ioutputpane.cpp",
            "ioutputpane.h",
            "iversioncontrol.cpp",
            "iversioncontrol.h",
            "iwelcomepage.cpp",
            "iwelcomepage.h",
            "iwizardfactory.cpp",
            "iwizardfactory.h",
            "jsbind.h",
            "loggingviewer.cpp",
            "loggingviewer.h",
            "manhattanstyle.cpp",
            "manhattanstyle.h",
            "messagemanager.cpp",
            "messagemanager.h",
            "mimetypemagicdialog.cpp",
            "mimetypemagicdialog.h",
            "mimetypesettings.cpp",
            "mimetypesettings.h",
            "minisplitter.cpp",
            "minisplitter.h",
            "modemanager.cpp",
            "modemanager.h",
            "navigationsubwidget.cpp",
            "navigationsubwidget.h",
            "navigationwidget.cpp",
            "navigationwidget.h",
            "opendocumentstreeview.cpp",
            "opendocumentstreeview.h",
            "outputpane.h",
            "outputpanemanager.cpp",
            "outputpanemanager.h",
            "outputwindow.cpp",
            "outputwindow.h",
            "patchtool.cpp",
            "patchtool.h",
            "perspective.cpp",
            "perspective.h",
            "plugindialog.cpp",
            "plugindialog.h",
            "plugininstallwizard.cpp",
            "plugininstallwizard.h",
            "rightpane.cpp",
            "rightpane.h",
            "session.cpp",
            "session.h",
            "sessiondialog.cpp",
            "sessiondialog.h",
            "sessionmodel.cpp",
            "sessionmodel.h",
            "sessionview.cpp",
            "sessionview.h",
            "secretaspect.cpp",
            "secretaspect.h",
            "settingsmode.cpp",
            "settingsmode.h",
            "settingstransfer.cpp",
            "settingstransfer.h",
            "sidebar.cpp",
            "sidebar.h",
            "sidebarwidget.cpp",
            "sidebarwidget.h",
            "statusbarmanager.cpp",
            "statusbarmanager.h",
            "systemsettings.cpp",
            "systemsettings.h",
            "textdocument.cpp",
            "textdocument.h",
            "themechooser.cpp",
            "themechooser.h",
            "vcsmanager.cpp",
            "vcsmanager.h",
            "versiondialog.cpp",
            "versiondialog.h",
            "welcomepagehelper.cpp",
            "welcomepagehelper.h",
            "windowsupport.cpp",
            "windowsupport.h",
        ]
    }

    Group {
        name: "studiofonts"
        prefix: "../../share/3rdparty/studiofonts/"
        files: "studiofonts.qrc"
    }

    Group {
        name: "Action Manager"
        prefix: "actionmanager/"
        files: [
            "actioncontainer.cpp", "actioncontainer.h", "actioncontainer_p.h",
            "actionmanager.cpp", "actionmanager.h", "actionmanager_p.h",
            "command.cpp", "command.h", "command_p.h",
            "commandmappings.cpp", "commandmappings.h",
        ]
    }

    Group {
        name: "Dialogs"
        prefix: "dialogs/"
        files: [
            "codecselector.cpp", "codecselector.h",
            "externaltoolconfig.cpp", "externaltoolconfig.h",
            "filepropertiesdialog.cpp", "filepropertiesdialog.h",
            "ioptionspage.cpp", "ioptionspage.h",
            "newdialog.cpp", "newdialog.h",
            "openwithdialog.cpp", "openwithdialog.h",
            "promptoverwritedialog.cpp", "promptoverwritedialog.h",
            "readonlyfilesdialog.cpp", "readonlyfilesdialog.h",
            "saveitemsdialog.cpp", "saveitemsdialog.h",
            "shortcutsettings.cpp", "shortcutsettings.h",
        ]
    }

    Group {
        name: "Editor Manager"
        prefix: "editormanager/"
        files: [
            "documentmodel.cpp", "documentmodel.h", "documentmodel_p.h",
            "editorarea.cpp", "editorarea.h",
            "editormanager.cpp", "editormanager.h", "editormanager_p.h",
            "editorview.cpp", "editorview.h",
            "editorwindow.cpp", "editorwindow.h",
            "ieditor.cpp", "ieditor.h",
            "ieditorfactory.cpp", "ieditorfactory.h", "ieditorfactory_p.h",
            "openeditorsview.cpp", "openeditorsview.h",
            "openeditorswindow.cpp", "openeditorswindow.h",
            "systemeditor.cpp", "systemeditor.h",
        ]
    }

    Group {
        name: "MCP"
        prefix: "mcp/"
        files: [
            "mcpmanager.cpp",
            "mcpmanager.h",
            "mcpregistry.cpp",
            "mcpregistry.h",
        ]
    }

    Group {
        name: "Progress Manager"
        prefix: "progressmanager/"
        files: [
            "futureprogress.cpp", "futureprogress.h",
            "processprogress.cpp", "processprogress.h",
            "progressbar.cpp", "progressbar.h",
            "progressmanager.cpp", "progressmanager.h", "progressmanager_p.h",
            "progressview.cpp", "progressview.h",
            "taskprogress.cpp", "taskprogress.h",
        ]
    }

    Group {
        name: "ProgressManager_win"
        condition: qbs.targetOS.contains("windows")
        files: [
            "progressmanager/progressmanager_win.cpp",
        ]
    }

    Group {
        name: "ProgressManager_mac"
        condition: qbs.targetOS.contains("macos")
        files: [
            "progressmanager/progressmanager_mac.mm",
        ]
    }

    Group {
        name: "ProgressManager_x11"
        condition: qbs.targetOS.contains("unix") && !qbs.targetOS.contains("macos")
        files: [
            "progressmanager/progressmanager_x11.cpp",
        ]
    }

    QtcTestFiles {
        files: [
            "actionmanager/actionmanager_test.cpp",
            "actionmanager/actionmanager_test.h",
            "aitaskbutton_test.cpp",
            "aitaskbutton_test.h",
            "basetextdocument_test.cpp",
            "basetextdocument_test.h",
            "documentmanager_test.cpp",
            "documentmanager_test.h",
            "editormanager/editormanager_test.cpp",
            "externaltool_test.cpp",
            "externaltool_test.h",
            "find/findtoolwindow_test.cpp",
            "find/findtoolwindow_test.h",
            "find/searchresult_test.cpp",
            "find/searchresult_test.h",
            "find/searchresulttreeview_test.cpp",
            "find/searchresulttreeview_test.h",
            "find/searchresultwidget_test.cpp",
            "find/searchresultwidget_test.h",
            "locator/locatorfiltertest.cpp",
            "locator/locatorfiltertest.h",
            "locator/locator_test.cpp",
            "locator/locator_test.h",
            "registries_test.cpp",
            "registries_test.h",
            "secretaspect_test.cpp",
            "secretaspect_test.h"
        ]

        cpp.defines: outer.concat(['SRCDIR="' + path + '"'])
    }

    Group {
        name: "Find"
        prefix: "find/"
        files: [
            "basetextfind.cpp",
            "basetextfind.h",
            "currentdocumentfind.cpp",
            "currentdocumentfind.h",
            "findplugin.cpp",
            "findplugin.h",
            "findtoolbar.cpp",
            "findtoolbar.h",
            "findtoolwindow.cpp",
            "findtoolwindow.h",
            "highlightscrollbarcontroller.cpp",
            "highlightscrollbarcontroller.h",
            "ifindfilter.cpp",
            "ifindfilter.h",
            "ifindsupport.cpp",
            "ifindsupport.h",
            "itemviewfind.cpp",
            "itemviewfind.h",
            "minimapcontroller.cpp",
            "minimapcontroller.h",
            "minimapoverlay.cpp",
            "minimapoverlay.h",
            "optionspopup.cpp",
            "optionspopup.h",
            "searchresulthighlighter.cpp",
            "searchresulthighlighter.h",
            "searchresulttreeitemdelegate.cpp",
            "searchresulttreeitemdelegate.h",
            "searchresulttreeitemroles.h",
            "searchresulttreeitems.cpp",
            "searchresulttreeitems.h",
            "searchresulttreemodel.cpp",
            "searchresulttreemodel.h",
            "searchresulttreeview.cpp",
            "searchresulttreeview.h",
            "searchresultwidget.cpp",
            "searchresultwidget.h",
            "searchresultwindow.cpp",
            "searchresultwindow.h",
            "textfindconstants.h",
        ]
    }

    Group {
        name: "Locator"
        prefix: "locator/"
        files: [
            "commandlocator.cpp",
            "commandlocator.h",
            "directoryfilter.cpp",
            "directoryfilter.h",
            "executefilter.cpp",
            "executefilter.h",
            "externaltoolsfilter.cpp",
            "externaltoolsfilter.h",
            "filesystemfilter.cpp",
            "filesystemfilter.h",
            "ilocatorfilter.cpp",
            "ilocatorfilter.h",
            "locatorconstants.h",
            "locatorfiltersfilter.cpp",
            "locatorfiltersfilter.h",
            "locatormanager.cpp",
            "locatormanager.h",
            "locator.cpp",
            "locator.h",
            "locatorsettingspage.cpp",
            "locatorsettingspage.h",
            "locatorwidget.cpp",
            "locatorwidget.h",
            "opendocumentsfilter.cpp",
            "opendocumentsfilter.h",
            "spotlightlocatorfilter.h",
            "spotlightlocatorfilter.cpp",
            "urllocatorfilter.cpp",
            "urllocatorfilter.h"
        ]
    }

    Group {
        name: "Terminal"
        prefix: "terminal/"
        files: [
            "searchableterminal.cpp",
            "searchableterminal.h",
        ]
    }

    Group {
        name: "images"
        files: [
            "images/expandarrow.png",
            "images/expandarrow@2x.png",
            "images/mode_settings.png",
            "images/mode_settings@2x.png",
            "images/search.png",
            "images/search@2x.png",
            "images/settingscategory_core.png",
            "images/settingscategory_core@2x.png",
            "images/settingscategory_design.png",
            "images/settingscategory_design@2x.png",
            "images/qtlogo.png",
            "images/qtlogo@2x.png",
            "images/settingscategory_help.png",
            "images/settingscategory_help@2x.png",
            "images/settingscategory_ai.png",
            "images/settingscategory_ai@2x.png",
        ]
        fileTags: "qt.core.resource_data"
    }

    Group {
        name: "find images"
        Qt.core.resourcePrefix: "/find"
        Qt.core.resourceSourceBase: sourceDirectory + "/find"
        files: "find/images/*"
        fileTags: "qt.core.resource_data"
    }

    Group {
        name: "action bar images"
        Qt.core.resourcePrefix: "/fancyactionbar"
        files: [
            "images/mode_Edit.png",
            "images/mode_Edit@2x.png",
            "images/mode_Design.png",
            "images/mode_Design@2x.png",
            "images/mode_edit_mask.png",
            "images/mode_edit_mask@2x.png",
            "images/mode_design_mask.png",
            "images/mode_design_mask@2x.png",
            "images/mode_welcome.png",
            "images/mode_welcome@2x.png",
            "images/mode_welcome_mask.png",
            "images/mode_welcome_mask@2x.png",
        ]
        fileTags: "qt.core.resource_data"
    }

    Export {
        Depends { name: "Utils" }
    }
}
