import qbs.FileInfo
import qbs.Utilities

QtcLibrary {
    name: "Utils"
    Properties { cpp.includePaths: base.concat("mimetypes2", ".") }
    // libarchive is unconditional here: qtcLibArchive takes the system copy when there is
    // one and falls back to the bundled build otherwise.
    cpp.defines: base.concat(["UTILS_LIBRARY", "QTC_UTILS_WITH_LIBARCHIVE"])
    Properties { cpp.dynamicLibraries: base }

    Properties {
        condition: qbs.targetOS.contains("windows")
        cpp.dynamicLibraries: {
            var winLibs = ["user32", "iphlpapi", "ws2_32", "shell32", "ole32"];
            if (qbs.toolchain.contains("mingw"))
                winLibs.push("uuid");
            if (qbs.toolchain.contains("msvc"))
                winLibs.push("dbghelp");
            return winLibs;
        }
        cpp.defines: qbs.toolchain.contains("msvc") ? ["HAVE_DBGHELP"] : []
    }
    Properties {
        condition: qbs.targetOS.contains("unix")
        cpp.dynamicLibraries: {
            var unixLibs = [];
            if (!qbs.targetOS.contains("macos"))
                unixLibs.push("X11");
            if (!qbs.targetOS.contains("openbsd"))
                unixLibs.push("pthread");
            return unixLibs;
        }
    }

    cpp.enableExceptions: true

    Properties {
        condition: qbs.targetOS.contains("macos")
        cpp.frameworks: ["Foundation", "AppKit"]
    }

    Depends { name: "Qt"; submodules: ["concurrent", "core-private", "network", "printsupport", "widgets", "xml"] }
    // Only the settings database uses Qt Sql, and WebAssembly builds an
    // in-memory one instead (see the CMakeLists.txt).
    Depends {
        name: "Qt.sql"
        condition: !project.qtprofilerWasm
    }
    // QPlatformTheme::standardButtonText, replaced by public API in Qt 6.12
    Depends {
        name: "Qt.gui-private"
        condition: Utilities.versionCompare(Qt.core.version, "6.12.0") < 0
    }
    Depends { name: "Qt.macextras"; condition: Qt.core.versionMajor < 6 && qbs.targetOS.contains("macos") }
    Depends { name: "Qt.testlib"; condition: qtc.withPluginTests }
    Depends { name: "Spinner" }
    Depends { name: "QtDesignStyle" }
    Depends { name: "QtTaskTree" }
    Depends { name: "ptyqt" }
    Depends { name: "qtcLibArchive" }
    Depends { name: "quickjsng" }

    files: [
        "action.cpp",
        "action.h",
        "aggregate.cpp",
        "aggregate.h",
        "aiassistance.cpp",
        "aiassistance.h",
        "algorithm.h",
        "ansiescapecodehandler.cpp",
        "ansiescapecodehandler.h",
        "appinfo.cpp",
        "appinfo.h",
        "appmainwindow.cpp",
        "appmainwindow.h",
        "aspectlist.cpp",
        "aspectlist.h",
        "aspects.cpp",
        "aspects.h",
        "async.cpp",
        "async.h",
        "basetreeview.cpp",
        "basetreeview.h",
        "benchmarker.cpp",
        "benchmarker.h",
        "builderutils.h",
        "camelcasecursor.cpp",
        "camelcasecursor.h",
        "categorysortfiltermodel.cpp",
        "categorysortfiltermodel.h",
        "changeset.cpp",
        "changeset.h",
        "checkablemessagebox.cpp",
        "checkablemessagebox.h",
        "clangutils.cpp",
        "clangutils.h",
        "codegeneration.cpp",
        "codegeneration.h",
        "commandline.cpp",
        "commandline.h",
        "completingtextedit.cpp",
        "completingtextedit.h",
        "covariantcallback.h",
        "cpplanguage_details.h",
        "crashreporting.cpp",
        "crashreporting.h",
        "crumblepath.cpp",
        "crumblepath.h",
        "datafromprocess.h",
        "datafromprocess.cpp",
        "delegates.cpp",
        "delegates.h",
        "detachablewidget.cpp",
        "detachablewidget.h",
        "detailswidget.cpp",
        "detailswidget.h",
        "devicefileaccess.cpp",
        "devicefileaccess.h",
        "dialogtask.h",
        "differ.cpp",
        "differ.h",
        "displayname.cpp",
        "displayname.h",
        "dropsupport.cpp",
        "dropsupport.h",
        "elfreader.cpp",
        "elfreader.h",
        "elidinglabel.cpp",
        "elidinglabel.h",
        "environment.cpp",
        "environment.h",
        "environmentchangesaspect.cpp",
        "environmentchangesaspect.h",
        "environmentdialog.cpp",
        "environmentdialog.h",
        "environmentfwd.h",
        "environmentmodel.cpp",
        "environmentmodel.h",
        "externalterminalprocessimpl.cpp",
        "externalterminalprocessimpl.h",
        "fadingindicator.cpp",
        "fadingindicator.h",
        "fancyiconbutton.cpp",
        "fancyiconbutton.h",
        "fancylineedit.cpp",
        "fancylineedit.h",
        "fancymainwindow.cpp",
        "fancymainwindow.h",
        "fancytextedit.cpp",
        "fancytextedit.h",
        "filedialog.cpp",
        "filedialog.h",
        "fileinprojectfinder.cpp",
        "fileinprojectfinder.h",
        "filepath.cpp",
        "filepath.h",
        "filepathinfo.h",
        "filesearch.cpp",
        "filesearch.h",
        "filestreamer.cpp",
        "filestreamer.h",
        "filestreamermanager.cpp",
        "filestreamermanager.h",
        "filesystemmodel.cpp",
        "filesystemmodel.h",
        "filesystemwatcher.cpp",
        "filesystemwatcher.h",
        "fileutils.cpp",
        "fileutils.h",
        "futuresynchronizer.cpp",
        "futuresynchronizer.h",
        "fuzzymatcher.cpp",
        "fuzzymatcher.h",
        "globalfilechangeblocker.cpp",
        "globalfilechangeblocker.h",
        "globaltasktree.cpp",
        "globaltasktree.h",
        "groupedmodel.cpp",
        "groupedmodel.h",
        "guard.cpp",
        "guard.h",
        "guardedcallback.h",
        "guitest.cpp",
        "guitest.h",
        "guiutils.cpp",
        "guiutils.h",
        "historycompleter.cpp",
        "historycompleter.h",
        "hostosinfo.h",
        "hostosinfo.cpp",
        "htmldocextractor.cpp",
        "htmldocextractor.h",
        "icon.cpp",
        "icon.h",
        "id.cpp",
        "id.h",
        "indexedcontainerproxyconstiterator.h",
        "infobar.cpp",
        "infobar.h",
        "infolabel.cpp",
        "infolabel.h",
        "itemviews.cpp",
        "itemviews.h",
        "jsonrpcinspector.cpp",
        "jsonrpcinspector.h",
        "jsontreeitem.cpp",
        "jsontreeitem.h",
        "layoutbuilder.cpp",
        "layoutbuilder.h",
        "link.cpp",
        "link.h",
        "listmodel.h",
        "lua.cpp",
        "lua.h",
        "macroexpander.cpp",
        "macroexpander.h",
        "markdownbrowser.cpp",
        "markdownbrowser.h",
        "mathutils.cpp",
        "mathutils.h",
        "mimeconstants.h",
        "mimeutils.h",
        "minimizableinfobars.cpp",
        "minimizableinfobars.h",
        "multitextcursor.cpp",
        "multitextcursor.h",
        "movie.cpp",
        "movie.h",
        "namevaluedictionary.cpp",
        "namevaluedictionary.h",
        "namevalueitem.cpp",
        "namevalueitem.h",
        "navigationtreeview.cpp",
        "navigationtreeview.h",
        "networkaccessmanager.cpp",
        "networkaccessmanager.h",
        "osspecificaspects.h",
        "osspecificaspects.cpp",
        "outputformat.h",
        "outputformatter.cpp",
        "outputformatter.h",
        "overlaywidget.cpp",
        "overlaywidget.h",
        "passworddialog.cpp",
        "passworddialog.h",
        "pathchooser.cpp",
        "pathchooser.h",
        "pathlisteditor.cpp",
        "pathlisteditor.h",
        "persistentsettings.cpp",
        "persistentsettings.h",
        "pointeralgorithm.h",
        "port.cpp",
        "port.h",
        "portlist.cpp",
        "portlist.h",
        "predicates.h",
        "qtcprocess.cpp",
        "qtcprocess.h",
        "processenums.h",
        "processhandle.cpp",
        "processhandle.h",
        "processinfo.cpp",
        "processinfo.h",
        "processinterface.cpp",
        "processinterface.h",
        "processutils.cpp",
        "processutils.h",
        "progressindicator.cpp",
        "progressindicator.h",
        "projectintropage.cpp",
        "projectintropage.h",
        "proxyaction.cpp",
        "proxyaction.h",
        "qmldebugcommandlinearguments.cpp",
        "qmldebugcommandlinearguments.h",
        "qrcparser.cpp",
        "qrcparser.h",
        "qtcassert.cpp",
        "qtcassert.h",
        "qtcolorbutton.cpp",
        "qtcolorbutton.h",
        "qtcsettings.cpp",
        "qtcsettings.h",
        "qtcsettings_p.h",
        "qtdesignpainter.cpp",
        "qtdesignpainter.h",
        "qtdesignwidgets.cpp",
        "qtdesignwidgets.h",
        "ranges.h",
        "result.cpp",
        "result.h",
        "savefile.cpp",
        "savefile.h",
        "shutdownguard.cpp",
        "shutdownguard.h",
        "scopedtimer.cpp",
        "scopedtimer.h",
        "searchresultitem.cpp",
        "searchresultitem.h",
        "set_algorithm.h",
        "settingsaccessor.cpp",
        "settingsaccessor.h",
        "settingsdatabase.h",
        "sizedarray.h",
        "smallstring.h",
        "smallstringiterator.h",
        "smallstringio.h",
        "smallstringliteral.h",
        "smallstringlayout.h",
        "smallstringmemory.h",
        "smallstringvector.h",
        "sortfiltermodel.h",
        "span.h",
        "../3rdparty/span/span.hpp",
        "spellchecker.cpp",
        "spellchecker.h",
        "store.cpp",
        "store.h",
        "storekey.h",
        "stringtable.cpp",
        "stringtable.h",
        "stringutils.cpp",
        "stringutils.h",
        "stylehelper.cpp",
        "stylehelper.h",
        "summarywidget.cpp",
        "summarywidget.h",
        "synchronizedvalue.h",
        "templateengine.cpp",
        "templateengine.h",
        "temporarydirectory.cpp",
        "temporarydirectory.h",
        "temporaryfile.cpp",
        "temporaryfile.h",
        "terminalcommand.cpp",
        "terminalcommand.h",
        "terminalhooks.cpp",
        "terminalhooks.h",
        "terminalinterface.cpp",
        "terminalinterface.h",
        "textcodec.cpp",
        "textcodec.h",
        "textfileformat.cpp",
        "textfileformat.h",
        "textutils.cpp",
        "textutils.h",
        "treemodel.cpp",
        "treemodel.h",
        "treeviewcombobox.cpp",
        "treeviewcombobox.h",
        "unarchiver.cpp",
        "unarchiver.h",
        "uncommentselection.cpp",
        "uncommentselection.h",
        "uniqueobjectptr.h",
        "url.cpp",
        "url.h",
        "utils_global.h",
        "utilsicons.h",
        "utilsicons.cpp",
        "utilstr.h",
        "variablechooser.cpp",
        "variablechooser.h",
        "widgets.cpp",
        "widgets.h",
        "winutils.cpp",
        "winutils.h",
        "wizard.cpp",
        "wizard.h",
    ]

    Group {
        name: "settings database"
        condition: !project.qtprofilerWasm
        files: ["settingsdatabase.cpp"]
    }

    Group {
        name: "settings database (WebAssembly)"
        condition: project.qtprofilerWasm
        files: ["settingsdatabase_wasm.cpp"]
    }

    Group {
        name: "FSEngine"
        prefix: "fsengine/"
        cpp.defines: outer.concat("QTC_UTILS_WITH_FSENGINE")
        files: [
            "diriterator.h",
            "fileiconprovider.cpp",
            "fileiconprovider.h",
            "fileiteratordevicesappender.h",
            "fixedlistfsengine.h",
            "fsengine.cpp",
            "fsengine.h",
            "fsenginehandler.cpp",
            "fsenginehandler.h",
        ]
    }

    Group {
        name: "Theme"
        prefix: "theme/"
        files: [
            "theme.cpp",
            "theme.h",
            "theme_p.h",
        ]
    }

    Group {
        name: "Tooltip"
        prefix: "tooltip/"
        files: [
            "effects.h",
            "tips.cpp",
            "tips.h",
            "tooltip.cpp",
            "tooltip.h",
        ]
    }

    // Process reaping/helper machinery wraps QProcess directly, which is compiled
    // out on WebAssembly (QT_FEATURE_process == -1). It is only used by the
    // QProcess-based process backend, which is itself excluded on Emscripten.
    Group {
        name: "ProcessReaper"
        condition: !qbs.toolchain.contains("emscripten")
        files: [
            "processhelper.cpp",
            "processhelper.h",
            "processreaper.cpp",
            "processreaper.h",
        ]
    }

    Group {
        name: "FileUtils_macos"
        condition: qbs.targetOS.contains("macos")
        files: [
            "fileutils_mac.h", "fileutils_mac.mm"
        ]
    }

    Group {
        name: "PathChooser_macos"
        condition: qbs.targetOS.contains("macos")
        files: [
            "pathchooser.mm"
        ]
    }

    Group {
        name: "Theme_macos"
        condition: qbs.targetOS.contains("macos")
        prefix: "theme/"
        files: [
            "theme_mac.h", "theme_mac.mm",
        ]
    }

    Group {
        name: "ProcessHandle_macos"
        condition: qbs.targetOS.contains("macos")
        files: [
            "processhandle_mac.mm",
        ]
    }

    Group {
        name: "SpellChecker_macos"
        condition: qbs.targetOS.contains("macos")
        files: [
            "spellchecker_mac.mm",
        ]
    }

    Group {
        name: "SpellChecker_windows"
        condition: qbs.targetOS.contains("windows")
        files: [
            "spellchecker_win.cpp",
        ]
    }

    Group {
        name: "SpellChecker_unix"
        condition: qbs.targetOS.contains("unix") && !qbs.targetOS.contains("macos")
        files: [
            "spellchecker_unix.cpp",
        ]
    }

    Group {
        name: "MimeTypes"
        prefix: "mimetypes2/"
        files: [
            "mimedatabase.cpp",
            "mimedatabase.h",
            "mimedatabase_p.h",
            "mimeglobpattern.cpp",
            "mimeglobpattern_p.h",
            "mimemagicrule.cpp",
            "mimemagicrule_p.h",
            "mimemagicrulematcher.cpp",
            "mimemagicrulematcher_p.h",
            "mimeprovider.cpp",
            "mimeprovider_p.h",
            "mimetype.cpp",
            "mimetype.h",
            "mimetype_p.h",
            "mimetypeparser.cpp",
            "mimetypeparser_p.h",
            "mimeutils.cpp"
        ]
    }

    Group {
        name: "MIME database"
        prefix: "../3rdparty/tika/"
        files: "tika-mimetypes.xml"
        fileTags: "qt.core.resource_data"
        Qt.core.resourcePrefix: "/utils/mimetypes"
        Qt.core.resourceSourceBase: sourceDirectory + "/../3rdparty/tika"
    }

    Group {
        name: "images"
        files: "images/*"
        Qt.core.resourcePrefix: "/utils/images"
        fileTags: "qt.core.resource_data"
    }

    Group {
        name: "tooltip images"
        files: "tooltip/images/*.png"
        Qt.core.resourcePrefix: "/utils/tooltip/images"
        fileTags: "qt.core.resource_data"
    }

    Group {
        name: "code model images"
        Qt.core.resourcePrefix: "/codemodel/images"
        Qt.core.resourceSourceBase: sourceDirectory + "/images/codemodel"
        files: "images/codemodel/*"
        fileTags: "qt.core.resource_data"
    }

    Group {
        name: "TouchBar support"
        prefix: "touchbar/"
        files: "touchbar.h"
        Group {
            name: "TouchBar implementation"
            condition: qbs.targetOS.contains("macos")
            files: [
                "touchbar_appdelegate_mac_p.h",
                "touchbar_mac_p.h",
                "touchbar_mac.mm",
                "touchbar_appdelegate_mac.mm",
            ]
        }
        Group {
            name: "TouchBar stub"
            condition: !qbs.targetOS.contains("macos")
            files: "touchbar.cpp"
        }
    }

    Group {
        name: "PlainTextEdit"
        prefix: "plaintextedit/"
        files: [
            "inputcontrol.cpp",
            "inputcontrol.h",
            "plaintextedit.cpp",
            "plaintextedit.h",
            "plaintexteditaccessibility.cpp",
            "plaintexteditaccessibility.h",
            "texteditorlayout.cpp",
            "texteditorlayout.h",
            "widgettextcontrol.cpp",
            "widgettextcontrol.h",
        ]
    }

    Export {
        Depends { name: "Qt"; submodules: ["concurrent", "widgets" ] }
        Depends { name: "QtDesignStyle" }
        Depends { name: "QtTaskTree" }
    }
}
