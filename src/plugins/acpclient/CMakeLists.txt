add_qtc_plugin(AcpClient
  PLUGIN_DEPENDS
    QtCreator::Core
    QtCreator::ProjectExplorer
    QtCreator::TextEditor
  DEPENDS
    Qt::Widgets
    Qt::Network
    QtCreator::ExtensionSystem
    QtCreator::Utils
    McpServerLib
    TerminalLib
  PUBLIC_DEPENDS
    AcpLib
  LONG_DESCRIPTION_MD AcpClientDescription.md
  SOURCES
    acpaiprovider.cpp acpaiprovider.h
    acpchatcontroller.cpp acpchatcontroller.h
    acpchateditor.cpp acpchateditor.h
    acpchattab.cpp acpchattab.h
    acpchatwidget.cpp acpchatwidget.h
    acpclientconstants.h
    acpinspector.cpp acpinspector.h
    acpclientobject.cpp acpclientobject.h
    acpclientplugin.cpp
    acpclienttr.h
    acpserverconsole.cpp acpserverconsole.h
    acpsettings.cpp acpsettings.h
    acpelicitationhandler.cpp acpelicitationhandler.h
    acpfilesystemhandler.cpp acpfilesystemhandler.h
    acpmessageview.cpp acpmessageview.h
    acppermissionhandler.cpp acppermissionhandler.h
    acpprotocoladapter.cpp acpprotocoladapter.h
    acpprotocolv1adapter.cpp acpprotocolv1adapter.h
    acpprotocolv2adapter.cpp acpprotocolv2adapter.h
    acpstdiotransport.cpp acpstdiotransport.h
    acptermswidget.cpp acptermswidget.h
    acpterminalhandler.cpp acpterminalhandler.h
    acptransport.cpp acptransport.h
    agentoverview.cpp agentoverview.h
    agentprojectwizard.cpp agentprojectwizard.h
    chatfontscale.cpp chatfontscale.h
    chatinputcompletion.cpp chatinputcompletion.h
    chatinputedit.cpp chatinputedit.h
    chatpanel.cpp chatpanel.h
    configselectpopup.cpp configselectpopup.h
    contextitem.cpp contextitem.h
    scheduledtasks.cpp scheduledtasks.h
    sessionpickerwidget.cpp sessionpickerwidget.h
    collapsibleframe.cpp collapsibleframe.h
    toolcalldetailwidget.cpp toolcalldetailwidget.h
)

qtc_add_resources(AcpClient "images"
  PREFIX "/acpclient"
  FILES
    images/centeredplus.png
    images/centeredplus@2x.png
    images/wizardicon-agentproject.png
    images/wizardicon-agentproject@2x.png
)

qtc_add_resources(AcpClient "terms"
  PREFIX "/acpclient"
  FILES
    terms/terms-and-conditions.md
)

extend_qtc_plugin(AcpClient
  CONDITION TARGET VoiceInput
  DEPENDS VoiceInput
  DEFINES WITH_VOICE_INPUT
)

extend_qtc_plugin(AcpClient
  CONDITION WITH_TESTS
  DEFINES "ACP_TESTSERVER_DIR=\"${CMAKE_CURRENT_BINARY_DIR}/testserver\""
  SOURCES
    acpclienttest.cpp acpclienttest.h
  # Optimizing takes minutes, and the optimized PCH would be rejected.
  SOURCES_PROPERTIES
    COMPILE_OPTIONS ${QTC_NO_OPTIMIZATION_FLAG}
    SKIP_PRECOMPILE_HEADERS ON
)

if(WITH_TESTS)
  add_subdirectory(testserver)
endif()
