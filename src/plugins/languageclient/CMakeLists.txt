add_qtc_plugin(LanguageClient
  DEPENDS McpServerLib
  PUBLIC_DEPENDS LanguageServerProtocol Qt::Core
  PLUGIN_DEPENDS ProjectExplorer Core TextEditor
  SOURCES
    callandtypehierarchy.cpp callandtypehierarchy.h
    client.cpp client.h
    clientrequest.cpp clientrequest.h
    currentdocumentsymbolsrequest.cpp currentdocumentsymbolsrequest.h
    diagnosticmanager.cpp diagnosticmanager.h
    documentsymbolcache.cpp documentsymbolcache.h
    dynamiccapabilities.cpp dynamiccapabilities.h
    foldingrangesupport.cpp foldingrangesupport.h
    inlayhintsupport.cpp inlayhintsupport.h
    languageclientcompletionassist.cpp languageclientcompletionassist.h
    languageclientfunctionhint.cpp languageclientfunctionhint.h
    languageclientformatter.cpp languageclientformatter.h
    languageclienthoverhandler.cpp languageclienthoverhandler.h
    languageclientinterface.cpp languageclientinterface.h
    languageclientmanager.cpp languageclientmanager.h
    languageclientoutline.cpp languageclientoutline.h
    languageclientplugin.cpp
    languageclientquickfix.cpp languageclientquickfix.h
    languageclientsettings.cpp languageclientsettings.h
    languageclientsymbolsupport.cpp languageclientsymbolsupport.h
    languageclientutils.cpp languageclientutils.h
    languageclient_global.h
    languageclienttr.h
    locatorfilter.cpp locatorfilter.h
    lspinspector.cpp lspinspector.h
    mcptools.cpp mcptools.h
    mimetypesaspect.cpp mimetypesaspect.h
    progressmanager.cpp progressmanager.h
    semantichighlightsupport.cpp semantichighlightsupport.h
    snippet.cpp snippet.h
    workspaceeditpreview.cpp workspaceeditpreview.h
)

extend_qtc_plugin(LanguageClient
  CONDITION WITH_TESTS
  SOURCES
    languageclientmanager_test.cpp languageclientmanager_test.h
    requiresprojectorfile_test.cpp requiresprojectorfile_test.h
)

qtc_add_resources(LanguageClient lc_images_rcc
  PREFIX "/languageclient"
  FILES
    images/languageclient.png
    images/languageclient@2x.png
    images/settingscategory_languageclient.png
    images/settingscategory_languageclient@2x.png
)

add_subdirectory(lualanguageclient)
