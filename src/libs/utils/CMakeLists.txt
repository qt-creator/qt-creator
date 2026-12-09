# The settings database is the only thing here that uses Qt::Sql, and in the
# standalone profiler builds it is replaced by an in-memory implementation: they
# keep nothing between runs, so there is nothing for SQLite to keep. That drops the SQLite
# driver plugin, which is otherwise the largest single dependency of that build.
if (QTPROFILER_STANDALONE)
  set(UTILS_SQL_DEPENDENCY "")
else()
  set(UTILS_SQL_DEPENDENCY Qt::Sql)
endif()

add_qtc_library(Utils
  DEPENDS ${UTILS_SQL_DEPENDENCY} Qt::PrintSupport Qt::Xml Spinner QtCLibArchive quickjsng
  PUBLIC_DEPENDS
    Qt::Concurrent
    Qt::Core
    Qt::Gui
    Qt::Network
    QtTaskTree
    Qt::Widgets
    $<$<BOOL:${QTC_STATIC_BUILD}>:Spinner>
  SOURCES
    ../3rdparty/span/span.hpp
    ../3rdparty/tl_expected/include/tl/expected.hpp
    action.cpp action.h
    aggregate.cpp aggregate.h
    aiassistance.cpp aiassistance.h
    algorithm.h
    ansiescapecodehandler.cpp ansiescapecodehandler.h
    appinfo.cpp appinfo.h
    appmainwindow.cpp appmainwindow.h
    aspectlist.cpp aspectlist.h
    aspects.cpp aspects.h
    async.cpp async.h
    basetreeview.cpp basetreeview.h
    benchmarker.cpp benchmarker.h
    builderutils.h
    camelcasecursor.cpp camelcasecursor.h
    categorysortfiltermodel.cpp categorysortfiltermodel.h
    changeset.cpp changeset.h
    checkablemessagebox.cpp checkablemessagebox.h
    clangutils.cpp clangutils.h
    codegeneration.cpp codegeneration.h
    commandline.cpp commandline.h
    completingtextedit.cpp completingtextedit.h
    covariantcallback.h
    cpplanguage_details.h
    crashreporting.cpp crashreporting.h
    crumblepath.cpp crumblepath.h
    datafromprocess.cpp datafromprocess.h
    delegates.cpp delegates.h
    detachablewidget.cpp detachablewidget.h
    detailswidget.cpp detailswidget.h
    devicefileaccess.cpp devicefileaccess.h
    dialogtask.h
    differ.cpp differ.h
    displayname.cpp displayname.h
    dropsupport.cpp dropsupport.h
    elfreader.cpp elfreader.h
    elidinglabel.cpp elidinglabel.h
    environment.cpp environment.h
    environmentchangesaspect.cpp environmentchangesaspect.h
    environmentdialog.cpp environmentdialog.h
    environmentmodel.cpp environmentmodel.h
    environmentfwd.h
    expected.h
    externalterminalprocessimpl.cpp externalterminalprocessimpl.h
    fadingindicator.cpp fadingindicator.h
    fancyiconbutton.cpp fancyiconbutton.h
    fancylineedit.cpp fancylineedit.h
    fancymainwindow.cpp fancymainwindow.h
    fancytextedit.cpp fancytextedit.h
    fileinprojectfinder.cpp fileinprojectfinder.h
    filepath.cpp filepath.h
    filepathinfo.h
    filesearch.cpp filesearch.h
    filestreamer.cpp filestreamer.h
    filestreamermanager.cpp filestreamermanager.h
    filedialog.cpp filedialog.h
    filesystemmodel.cpp filesystemmodel.h
    filesystemwatcher.cpp filesystemwatcher.h
    fileutils.cpp fileutils.h
    fsengine/fsengine.cpp fsengine/fsengine.h
    fsengine/fileiconprovider.cpp fsengine/fileiconprovider.h
    futuresynchronizer.cpp futuresynchronizer.h
    fuzzymatcher.cpp fuzzymatcher.h
    genericconstants.h
    globalfilechangeblocker.cpp globalfilechangeblocker.h
    globaltasktree.cpp globaltasktree.h
    groupedmodel.cpp groupedmodel.h
    guard.cpp guard.h
    guardedcallback.h
    guitest.cpp guitest.h
    guiutils.cpp guiutils.h
    historycompleter.cpp historycompleter.h
    hostosinfo.cpp hostosinfo.h
    htmldocextractor.cpp htmldocextractor.h
    icon.cpp icon.h
    id.cpp id.h
    indexedcontainerproxyconstiterator.h
    infobar.cpp infobar.h
    infolabel.cpp infolabel.h
    itemviews.cpp itemviews.h
    jsonrpcinspector.cpp jsonrpcinspector.h
    jsontreeitem.cpp jsontreeitem.h
    layoutbuilder.cpp layoutbuilder.h
    link.cpp link.h
    listmodel.h
    lua.cpp lua.h
    macroexpander.cpp macroexpander.h
    markdownbrowser.cpp markdownbrowser.h
    mathutils.cpp mathutils.h
    mimeconstants.h
    mimeutils.h
    minimizableinfobars.cpp
    minimizableinfobars.h
    multitextcursor.cpp multitextcursor.h
    namevaluedictionary.cpp namevaluedictionary.h
    namevaluedictionary.cpp namevaluedictionary.h
    namevalueitem.cpp namevalueitem.h
    navigationtreeview.cpp navigationtreeview.h
    networkaccessmanager.cpp networkaccessmanager.h
    osspecificaspects.cpp osspecificaspects.h
    outputformat.h
    outputformatter.cpp outputformatter.h
    overlaywidget.cpp overlaywidget.h
    passworddialog.cpp passworddialog.h
    pathchooser.cpp pathchooser.h
    pathlisteditor.cpp pathlisteditor.h
    patternvalidator.h
    persistentsettings.cpp persistentsettings.h
    pointeralgorithm.h
    port.cpp port.h
    portlist.cpp portlist.h
    predicates.h
    processenums.h
    processhandle.cpp processhandle.h
    processinfo.cpp processinfo.h
    processinterface.cpp processinterface.h
    processutils.cpp processutils.h
    progressindicator.cpp progressindicator.h
    projectintropage.cpp projectintropage.h
    proxyaction.cpp proxyaction.h
    qmldebugcommandlinearguments.cpp qmldebugcommandlinearguments.h
    qrcparser.cpp qrcparser.h
    qtcassert.cpp qtcassert.h
    qtcolorbutton.cpp qtcolorbutton.h
    qtcprocess.cpp qtcprocess.h
    qtcsettings.cpp qtcsettings.h qtcsettings_p.h
    qtdesignpainter.cpp qtdesignpainter.h
    qtdesignstyle.cpp qtdesignstyle.h
    qtdesignwidgets.cpp qtdesignwidgets.h
    ranges.h
    result.cpp result.h
    savefile.cpp savefile.h
    scopedtimer.cpp scopedtimer.h
    searchresultitem.cpp searchresultitem.h
    set_algorithm.h
    settingsaccessor.cpp settingsaccessor.h
    settingsdatabase.h
    shutdownguard.cpp shutdownguard.h
    sizedarray.h
    smallstring.h
    smallstringfwd.h
    smallstringio.h
    smallstringiterator.h
    smallstringlayout.h
    smallstringliteral.h
    smallstringmemory.h
    smallstringvector.h
    smallstringview.h
    sortfiltermodel.h
    span.h
    spellchecker.cpp spellchecker.h
    store.cpp store.h
    storekey.h
    stringtable.cpp stringtable.h
    stringutils.cpp stringutils.h
    stylehelper.cpp stylehelper.h
    summarywidget.cpp summarywidget.h
    synchronizedvalue.h
    templateengine.cpp templateengine.h
    temporarydirectory.cpp temporarydirectory.h
    temporaryfile.cpp temporaryfile.h
    terminalcommand.cpp terminalcommand.h
    terminalhooks.cpp terminalhooks.h
    terminalinterface.cpp terminalinterface.h
    textcodec.cpp textcodec.h
    textfileformat.cpp textfileformat.h
    textutils.cpp textutils.h
    theme/theme.cpp theme/theme.h theme/theme_p.h
    tooltip/effects.h
    tooltip/tips.cpp tooltip/tips.h
    tooltip/tooltip.cpp tooltip/tooltip.h
    touchbar/touchbar.h
    treemodel.cpp treemodel.h
    treeviewcombobox.cpp treeviewcombobox.h
    unarchiver.cpp unarchiver.h
    uncommentselection.cpp uncommentselection.h
    uniqueobjectptr.h
    url.cpp url.h
    utils_global.h
    utilstr.h
    utilsicons.cpp utilsicons.h
    utility.h
    variablechooser.cpp variablechooser.h
    widgets.cpp widgets.h
    winutils.cpp winutils.h
    wizard.cpp wizard.h
    movie.cpp movie.h
  SBOM_ARGS
    USE_ATTRIBUTION_FILES
    CREATE_SBOM_FOR_EACH_ATTRIBUTION
    ATTRIBUTION_FILE_PATHS
      "${QtCreator_SOURCE_DIR}/qt_attributions.json"
    ATTRIBUTION_IDS
      std-span-martinmoene
      tartanllama-expected
      tika-mimetypes
)

extend_qtc_library(Utils
  SOURCES_PREFIX mimetypes2
  INCLUDES mimetypes2
  SOURCES
    mimedatabase.cpp
    mimedatabase.h
    mimedatabase_p.h
    mimeglobpattern.cpp
    mimeglobpattern_p.h
    mimemagicrule.cpp
    mimemagicrule_p.h
    mimemagicrulematcher.cpp
    mimemagicrulematcher_p.h
    mimeprovider.cpp
    mimeprovider_p.h
    mimetype.cpp
    mimetype.h
    mimetype_p.h
    mimetypeparser.cpp
    mimetypeparser_p.h
    mimeutils.cpp
)

# The MIME database MimeDatabase starts from. The standalone profiler builds look
# up no MIME type of their own; it gets a few basic types rather
# than all of Apache Tika's.
if (QTPROFILER_STANDALONE)
  set(utils_mime_database "${CMAKE_CURRENT_SOURCE_DIR}/mimetypes2/basic-mimetypes.xml")
else()
  set(utils_mime_database "${PROJECT_SOURCE_DIR}/src/libs/3rdparty/tika/tika-mimetypes.xml")
endif()
set_source_files_properties("${utils_mime_database}"
  PROPERTIES QT_RESOURCE_ALIAS tika-mimetypes.xml)
qtc_add_resources(Utils utils_mimetypes
  PREFIX "/utils/mimetypes"
  FILES "${utils_mime_database}"
)

file(GLOB images RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} images/*.png)
file(GLOB tooltip_images RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} tooltip/images/*.png)
qtc_add_resources(Utils "utils_images"
  PREFIX "/utils"
  FILES ${images} ${tooltip_images}
)

file(GLOB codemodel_images RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} images/codemodel/*.png)
qtc_add_resources(Utils "codemodel_images"
  PREFIX "/codemodel/images"
  BASE "images/codemodel"
  FILES ${codemodel_images}
)

extend_qtc_library(Utils
  SOURCES_PREFIX plaintextedit
  INCLUDES plaintextedit
  SOURCES
    inputcontrol.cpp
    inputcontrol.h
    plaintextedit.cpp
    plaintextedit.h
    plaintexteditaccessibility.cpp
    plaintexteditaccessibility.h
    texteditorlayout.cpp
    texteditorlayout.h
    widgettextcontrol.cpp
    widgettextcontrol.h
)

# QPlatformTheme::standardButtonText, replaced by public API in Qt 6.12
extend_qtc_library(Utils CONDITION Qt6_VERSION VERSION_LESS 6.12.0
  DEPENDS Qt::GuiPrivate
)

if (MSVC)
    find_library(DbgHelpLib dbghelp)
endif()

extend_qtc_library(Utils CONDITION MSVC
  DEPENDS ${DbgHelpLib}
  DEFINES HAVE_DBGHELP
)

extend_qtc_library(Utils CONDITION WIN32
  SOURCES
    spellchecker_win.cpp
    touchbar/touchbar.cpp
  DEPENDS
    user32 iphlpapi ws2_32 shell32 ole32
  DEFINES
    _UNICODE UNICODE
  PUBLIC_DEFINES
    _CRT_SECURE_NO_WARNINGS _SCL_SECURE_NO_WARNINGS
)

extend_qtc_library(Utils CONDITION APPLE
  SOURCES
    fileutils_mac.mm fileutils_mac.h
    processhandle_mac.mm
    pathchooser.mm
    spellchecker_mac.mm
    theme/theme_mac.mm theme/theme_mac.h
    touchbar/touchbar_appdelegate_mac.mm touchbar/touchbar_appdelegate_mac_p.h
    touchbar/touchbar_mac.mm touchbar/touchbar_mac_p.h
  DEPENDS
    ${FWFoundation} ${FWAppKit}
)

extend_qtc_library(Utils CONDITION UNIX AND NOT APPLE
  SOURCES
    spellchecker_unix.cpp
    touchbar/touchbar.cpp
)

extend_qtc_library(Utils
  CONDITION QTPROFILER_STANDALONE
  SOURCES settingsdatabase_wasm.cpp
)

extend_qtc_library(Utils
  CONDITION NOT QTPROFILER_STANDALONE
  SOURCES settingsdatabase.cpp
)

# Process reaping/helper machinery wraps QProcess directly, which is compiled out on
# WebAssembly (QT_FEATURE_process == -1). It is only used by the QProcess-based process
# backend, which is itself excluded on Emscripten.
extend_qtc_library(Utils CONDITION NOT EMSCRIPTEN
  SOURCES
    processhelper.cpp processhelper.h
    processreaper.cpp processreaper.h
)

extend_qtc_library(Utils
  CONDITION TARGET Qt::CorePrivate
  DEPENDS Qt::CorePrivate
  DEFINES QTC_UTILS_WITH_FSENGINE
  SOURCES fsengine/diriterator.h
          fsengine/fileiteratordevicesappender.h
          fsengine/fixedlistfsengine.h
          fsengine/fsenginehandler.cpp
          fsengine/fsenginehandler.h
          fsengine/filepathinfocache.h
)

# On WebAssembly libptyqt is skipped outright and libarchive is only a stub INTERFACE
# target, so neither the pseudo-terminal support in qtcprocess.cpp nor the archive handling
# in unarchiver.cpp is available there.
extend_qtc_library(Utils
  CONDITION NOT EMSCRIPTEN
  DEPENDS ptyqt
  DEFINES QTC_UTILS_WITH_LIBARCHIVE
  SBOM_ARGS
    ATTRIBUTION_FILE_PATHS
      "${QtCreator_SOURCE_DIR}/qt_attributions.json"
    ATTRIBUTION_IDS
      ptyqt
      ptyqt-conpty
)

extend_qtc_library(Utils
  CONDITION BUILD_WITH_SENTRY
  DEFINES
    SENTRY_DSN="${SENTRY_DSN}"
    SENTRY_PROJECT="${SENTRY_PROJECT}"
    ENABLE_SENTRY
  DEPENDS sentry::sentry
)

extend_qtc_library(Utils
  CONDITION TARGET Nanotrace
  DEPENDS Nanotrace
)

if (WIN32)
  add_qtc_executable(qtcreator_ctrlc_stub
    DEPENDS user32 shell32
    DEFINES _UNICODE UNICODE _CRT_SECURE_NO_WARNINGS
    SOURCES
      process_ctrlc_stub.cpp
  )
  qtc_add_version_resource(qtcreator_ctrlc_stub "${IDE_DISPLAY_NAME} CTRL-C Stub")
endif()
