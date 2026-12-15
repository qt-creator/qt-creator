import qbs
import qbs.FileInfo

Project {
    references: "testserver/acptestserver.qbs"

    QtcPlugin {
        name: "AcpClient"

        Depends { name: "Qt"; submodules: ["core", "widgets", "network"] }
        Depends { name: "AcpLib" }
        Depends { name: "McpServerLib" }
        Depends { name: "TerminalLib" }
        Depends { name: "Utils" }
        Depends { name: "ExtensionSystem" }
        Depends { name: "Core" }
        Depends { name: "ProjectExplorer" }
        Depends { name: "TextEditor" }
        Depends { name: "VoiceInput"; required: false }

        cpp.defines: VoiceInput.present ? base.concat(["WITH_VOICE_INPUT"]) : base

        files: [
            "acpaiprovider.cpp",
            "acpaiprovider.h",
            "acpchatcontroller.cpp",
            "acpchatcontroller.h",
            "acpchateditor.cpp",
            "acpchateditor.h",
            "acpchattab.cpp",
            "acpchattab.h",
            "acpchatwidget.cpp",
            "acpchatwidget.h",
            "acpclientconstants.h",
            "acpclientobject.cpp",
            "acpclientobject.h",
            "acpclientplugin.cpp",
            "acpclienttr.h",
            "acpelicitationhandler.cpp",
            "acpelicitationhandler.h",
            "acpfilesystemhandler.cpp",
            "acpfilesystemhandler.h",
            "acpinspector.cpp",
            "acpinspector.h",
            "acpmessageview.cpp",
            "acpmessageview.h",
            "acppermissionhandler.cpp",
            "acppermissionhandler.h",
            "acpprotocoladapter.cpp",
            "acpprotocoladapter.h",
            "acpprotocolv1adapter.cpp",
            "acpprotocolv1adapter.h",
            "acpprotocolv2adapter.cpp",
            "acpprotocolv2adapter.h",
            "acpserverconsole.cpp",
            "acpserverconsole.h",
            "acpsettings.cpp",
            "acpsettings.h",
            "acpstdiotransport.cpp",
            "acpstdiotransport.h",
            "acptermswidget.cpp",
            "acptermswidget.h",
            "acpterminalhandler.cpp",
            "acpterminalhandler.h",
            "acptransport.cpp",
            "acptransport.h",
            "agentoverview.cpp",
            "agentoverview.h",
            "agentprojectwizard.cpp",
            "agentprojectwizard.h",
            "chatfontscale.cpp",
            "chatfontscale.h",
            "chatinputcompletion.cpp",
            "chatinputcompletion.h",
            "chatinputedit.cpp",
            "chatinputedit.h",
            "chatpanel.cpp",
            "chatpanel.h",
            "collapsibleframe.cpp",
            "collapsibleframe.h",
            "configselectpopup.cpp",
            "configselectpopup.h",
            "contextitem.cpp",
            "contextitem.h",
            "scheduledtasks.cpp",
            "scheduledtasks.h",
            "sessionpickerwidget.cpp",
            "sessionpickerwidget.h",
            "toolcalldetailwidget.cpp",
            "toolcalldetailwidget.h",
        ]

        QtcTestFiles {
            files: [
                "acpclienttest.cpp",
                "acpclienttest.h",
            ]
            cpp.defines: outer.concat([
                'ACP_TESTSERVER_DIR="'
                + FileInfo.joinPaths(project.buildDirectory,
                                     FileInfo.relativePath(project.ide_source_tree,
                                                           sourceDirectory),
                                     "testserver") + '"'
            ])
            cpp.optimization: "none"
            cpp.useCxxPrecompiledHeader: false
        }

        Group {
            name: "images"
            prefix: "images/"
            files: [
                "centeredplus.png",
                "centeredplus@2x.png",
                "wizardicon-agentproject.png",
                "wizardicon-agentproject@2x.png",
            ]
            fileTags: "qt.core.resource_data"
        }

        Group {
            name: "terms"
            prefix: "terms/"
            files: [
                "terms-and-conditions.md",
            ]
            fileTags: "qt.core.resource_data"
        }
    }
}
