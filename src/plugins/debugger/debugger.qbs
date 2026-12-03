QtcPlugin {
    name: "Debugger"

    Depends { name: "Qt"; submodules: ["network", "widgets"] }

    Depends { name: "CPlusPlus" }
    Depends { name: "McpServerLib" }
    Depends { name: "QmlDebug" }
    Depends { name: "QmlJS" }
    Depends { name: "Utils" }

    Depends { name: "Core" }
    Depends { name: "CppEditor" }
    Depends { name: "ProjectExplorer" }
    Depends { name: "QtSupport" }
    Depends { name: "TextEditor" }
    Depends { name: "clang_defines" }

    pluginRecommends: ["BinEditor"]
    pluginTestDepends: ["QmakeProjectManager"]

    cpp.includePaths: base.concat([project.sharedSourcesDir + "/registryaccess"])
    cpp.enableExceptions: true

    Group {
        name: "long description"
        files: "DebuggerDescription.md"
        fileTags: "pluginjson.longDescription"
    }

    Group {
        name: "General"
        files: [
            "breakhandler.cpp", "breakhandler.h",
            "breakpoint.cpp", "breakpoint.h",
            "commonoptionspage.cpp", "commonoptionspage.h",
            "debugger_global.h", "debuggertr.h",
            "debuggeractions.cpp", "debuggeractions.h",
            "debuggerconstants.h",
            "debuggericons.h", "debuggericons.cpp",
            "debuggercore.h",
            "debuggerdialogs.cpp", "debuggerdialogs.h",
            "debuggerengine.cpp", "debuggerengine.h",
            "debuggerengineinterface.cpp", "debuggerengineinterface.h",
            "debuggerinternalconstants.h",
            "debuggeritem.cpp", "debuggeritem.h",
            "debuggeritemmanager.cpp", "debuggeritemmanager.h",
            "debuggerkitaspect.cpp", "debuggerkitaspect.h",
            "debuggerplugin.cpp",
            "debuggerprotocol.cpp", "debuggerprotocol.h",
            "debuggerrunconfigurationaspect.cpp", "debuggerrunconfigurationaspect.h",
            "debuggerruncontrol.cpp", "debuggerruncontrol.h",
            "debuggersourcepathmappingwidget.cpp", "debuggersourcepathmappingwidget.h",
            "debuggertooltipmanager.cpp", "debuggertooltipmanager.h",
            "disassembleragent.cpp", "disassembleragent.h",
            "disassemblerlines.cpp", "disassemblerlines.h",
            "enginemanager.cpp", "enginemanager.h",
            "genericdebuggerengine.cpp", "genericdebuggerengine.h",
            "imageviewer.cpp", "imageviewer.h",
            "languagehandoff.cpp", "languagehandoff.h",
            "loadcoredialog.cpp", "loadcoredialog.h",
            "localsandexpressionswindow.cpp", "localsandexpressionswindow.h",
            "logwindow.cpp", "logwindow.h",
            "memoryagent.cpp", "memoryagent.h",
            "mcpintrospection.cpp",
            "mcpsessionstate.cpp", "mcpsessionstate.h",
            "mcpsupport.cpp", "mcpsupport.h", "mcpsupport_p.h",
            "moduleshandler.cpp", "moduleshandler.h",
            "outputcollector.cpp", "outputcollector.h",
            "peripheralregisterhandler.cpp", "peripheralregisterhandler.h",
            "procinterrupt.cpp", "procinterrupt.h",
            "remotedebuggerconfiguration.cpp", "remotedebuggerconfiguration.h",
            "remotedebuggerdebugsupport.cpp", "remotedebuggerdebugsupport.h",
            "registerhandler.cpp", "registerhandler.h",
            "rrsupport.cpp", "rrsupport.h",
            "sourceagent.cpp", "sourceagent.h",
            "sourcefileshandler.cpp", "sourcefileshandler.h",
            "sourceutils.cpp", "sourceutils.h",
            "stackframe.cpp", "stackframe.h",
            "stackhandler.cpp", "stackhandler.h",
            "stackwindow.cpp", "stackwindow.h",
            "terminal.cpp", "terminal.h",
            "threaddata.h",
            "threadshandler.cpp", "threadshandler.h",
            "watchdata.cpp", "watchdata.h",
            "watchdelegatewidgets.cpp", "watchdelegatewidgets.h",
            "watchhandler.cpp", "watchhandler.h",
            "watchutils.cpp", "watchutils.h",
            "watchwindow.cpp", "watchwindow.h",
            "simplifytype.cpp", "simplifytype.h",
            "unstartedappwatcherdialog.cpp", "unstartedappwatcherdialog.h"
        ]
    }

    Group {
        name: "Tests"
        files: ["debuggertest.cpp", "debuggertest.h"]
        cpp.optimization: "none"
        cpp.useCxxPrecompiledHeader: false
    }

    Group {
        name: "cdb"
        prefix: "cdb/"
        files: [
            "cdbengine.cpp", "cdbengine.h",
            "cdbimpl.cpp", "cdbimpl.h",
            "cdboptionspage.cpp", "cdboptionspage.h",
            "cdbparsehelpers.cpp", "cdbparsehelpers.h",
            "stringinputstream.cpp", "stringinputstream.h",
        ]
    }

    Group {
        name: "gdb"
        prefix: "gdb/"
        files: [
            "gdbengine.cpp", "gdbengine.h",
            "gdbimpl.cpp", "gdbimpl.h",
            "gdbsettings.cpp", "gdbsettings.h",
        ]
    }

    Group {
        name: "jdwp"
        prefix: "jdwp/"
        files: [
            "jdwpclient.cpp", "jdwpclient.h",
            "jdwpengine.cpp", "jdwpengine.h",
            "jdwpexpression.cpp", "jdwpexpression.h",
            "jdwpimpl.cpp", "jdwpimpl.h",
        ]
    }

    Group {
        name: "lldb"
        prefix: "lldb/"
        files: [
            "lldbengine.cpp", "lldbengine.h",
            "lldbimpl.cpp", "lldbimpl.h",
        ]
    }

    Group {
        name: "pdb"
        prefix: "pdb/"
        files: [
            "pdbengine.cpp", "pdbengine.h",
            "pdbimpl.cpp", "pdbimpl.h",
        ]
    }

    Group {
        name: "bridge"
        prefix: "bridge/"
        files: [
            "bridgeengine.cpp", "bridgeengine.h",
            "bridgeimpl.cpp", "bridgeimpl.h",
        ]
    }

    Group {
        name: "dap"
        prefix: "dap/"
        files: [
            "dapclient.cpp", "dapclient.h",
            "dapdataproviders.cpp", "dapdataproviders.h",
            "dapengine.cpp", "dapengine.h",
            "dapengines.cpp",
            "dapimpl.cpp", "dapimpl.h",
            "dapstartdata.h",
            "pydapengine.cpp", "pydapengine.h",
        ]
    }

    Group {
        name: "uvsc"
        prefix: "uvsc/"
        files: [
            "uvscclient.cpp", "uvscclient.h",
            "uvscdatatypes.h",
            "uvscengine.cpp", "uvscengine.h",
            "uvscfunctions.h",
            "uvscimpl.cpp", "uvscimpl.h",
            "uvscutils.cpp", "uvscutils.h",
        ]
    }

    Group {
        name: "QML Debugger"
        prefix: "qml/"
        files: [
            "interactiveinterpreter.cpp", "interactiveinterpreter.h",
            "qmlengine.cpp", "qmlengine.h",
            "qmlengineutils.cpp", "qmlengineutils.h",
            "qmlimpl.cpp", "qmlimpl.h",
            "qmlinspectoragent.cpp", "qmlinspectoragent.h",
            "qmlv8debuggerclientconstants.h"
        ]
    }

    Group {
        name: "Debugger Console"
        prefix: "console/"
        files: [
            "consoleitem.cpp", "consoleitem.h",
            "consoleedit.cpp", "consoleedit.h",
            "consoleitemdelegate.cpp", "consoleitemdelegate.h",
            "consoleitemmodel.cpp", "consoleitemmodel.h",
            "console.cpp", "console.h",
            "consoleproxymodel.cpp", "consoleproxymodel.h",
            "consoleview.cpp", "consoleview.h"
        ]
    }

    Group {
        name: "shared"
        prefix: "shared/"
        files: [
            "cdbsymbolpathlisteditor.cpp",
            "cdbsymbolpathlisteditor.h",
            "coredumputils.cpp", "coredumputils.h",
            "hostutils.cpp", "hostutils.h",
            "peutils.cpp", "peutils.h",
            "symbolpathsdialog.cpp", "symbolpathsdialog.h"
        ]
    }

    Group {
        name: "RegistryAccess"
        condition: qbs.targetOS.contains("windows")
        prefix: project.sharedSourcesDir + "/registryaccess/"
        files: [
            "registryaccess.cpp",
            "registryaccess.h",
        ]
    }

    Group {
        name: "RegisterPostMortem"
        condition: qbs.targetOS.contains("windows")
        files: [
            "registerpostmortemaction.cpp",
            "registerpostmortemaction.h",
        ]
    }

    Properties {
        condition: qbs.targetOS.contains("windows")
        cpp.dynamicLibraries: [
            "advapi32",
            "ole32",
            "shell32"
        ]
    }

    QtcTestResources {
        prefix: "unit-tests/"
        files: ["**/*"]
    }

    Group {
        name: "images"
        files: "images/*.png"
        fileTags: "qt.core.resource_data"
    }

    Export {
        Depends { name: "CPlusPlus" }
    }
}
