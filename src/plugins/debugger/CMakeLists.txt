add_qtc_plugin(Debugger
  DEPENDS QmlDebug QmlJS registryaccess
  PLUGIN_DEPENDS Core CppEditor ProjectExplorer QtSupport TextEditor
  PLUGIN_RECOMMENDS QmakeProjectManager
  PLUGIN_TEST_DEPENDS QmakeProjectManager
  DEFINES
    CLANG_BINDIR="${LLVM_TOOLS_BINARY_DIR}"
  LONG_DESCRIPTION_MD DebuggerDescription.md
  SOURCES
    breakhandler.cpp breakhandler.h
    breakpoint.cpp breakpoint.h
    cdb/cdbengine.cpp cdb/cdbengine.h
    cdb/cdbimpl.cpp cdb/cdbimpl.h
    cdb/cdboptionspage.cpp cdb/cdboptionspage.h
    cdb/cdbparsehelpers.cpp cdb/cdbparsehelpers.h
    cdb/stringinputstream.cpp cdb/stringinputstream.h
    commonoptionspage.cpp commonoptionspage.h
    console/console.cpp console/console.h
    console/consoleedit.cpp console/consoleedit.h
    console/consoleitem.cpp console/consoleitem.h
    console/consoleitemdelegate.cpp console/consoleitemdelegate.h
    console/consoleitemmodel.cpp console/consoleitemmodel.h
    console/consoleproxymodel.cpp console/consoleproxymodel.h
    console/consoleview.cpp console/consoleview.h
    bridge/bridgeengine.cpp bridge/bridgeengine.h
    bridge/bridgeimpl.cpp bridge/bridgeimpl.h
    dap/dapclient.cpp dap/dapclient.h
    dap/dapdataproviders.cpp dap/dapdataproviders.h
    dap/dapengine.cpp dap/dapengine.h
    dap/dapengines.cpp
    dap/dapimpl.cpp dap/dapimpl.h
    dap/dapstartdata.h
    dap/pydapengine.cpp dap/pydapengine.h
    debugger_global.h
    debuggeractions.cpp debuggeractions.h
    debuggerconstants.h
    debuggercore.h
    debuggerdialogs.cpp debuggerdialogs.h
    debuggerengine.cpp debuggerengine.h
    debuggerengineinterface.cpp debuggerengineinterface.h
    debuggericons.cpp debuggericons.h
    debuggerinternalconstants.h
    debuggeritem.cpp debuggeritem.h
    debuggeritemmanager.cpp debuggeritemmanager.h
    debuggerkitaspect.cpp debuggerkitaspect.h
    debuggerplugin.cpp
    debuggerprotocol.cpp debuggerprotocol.h
    debuggerrunconfigurationaspect.cpp debuggerrunconfigurationaspect.h
    debuggerruncontrol.cpp debuggerruncontrol.h
    debuggersourcepathmappingwidget.cpp debuggersourcepathmappingwidget.h
    debuggertooltipmanager.cpp debuggertooltipmanager.h
    debuggertr.h
    disassembleragent.cpp disassembleragent.h
    disassemblerlines.cpp disassemblerlines.h
    gdb/gdbengine.cpp gdb/gdbengine.h
    gdb/gdbimpl.cpp gdb/gdbimpl.h
    gdb/gdbsettings.cpp gdb/gdbsettings.h
    genericdebuggerengine.cpp genericdebuggerengine.h
    imageviewer.cpp imageviewer.h
    enginemanager.cpp enginemanager.h
    jdwp/jdwpclient.cpp jdwp/jdwpclient.h
    jdwp/jdwpengine.cpp jdwp/jdwpengine.h
    jdwp/jdwpexpression.cpp jdwp/jdwpexpression.h
    jdwp/jdwpimpl.cpp jdwp/jdwpimpl.h
    languagehandoff.cpp languagehandoff.h
    lldb/lldbengine.cpp lldb/lldbengine.h
    lldb/lldbimpl.cpp lldb/lldbimpl.h
    loadcoredialog.cpp loadcoredialog.h
    localsandexpressionswindow.cpp localsandexpressionswindow.h
    logwindow.cpp logwindow.h
    memoryagent.cpp memoryagent.h
    moduleshandler.cpp moduleshandler.h
    outputcollector.cpp outputcollector.h
    pdb/pdbengine.cpp pdb/pdbengine.h
    pdb/pdbimpl.cpp pdb/pdbimpl.h
    peripheralregisterhandler.cpp peripheralregisterhandler.h
    procinterrupt.cpp procinterrupt.h
    remotedebuggerconfiguration.cpp remotedebuggerconfiguration.h
    remotedebuggerdebugsupport.cpp remotedebuggerdebugsupport.h
    qml/interactiveinterpreter.cpp qml/interactiveinterpreter.h
    #qml/qmlcppengine.cpp qml/qmlcppengine.h
    qml/qmlengine.cpp qml/qmlengine.h
    qml/qmlengineutils.cpp qml/qmlengineutils.h
    qml/qmlimpl.cpp qml/qmlimpl.h
    qml/qmlinspectoragent.cpp qml/qmlinspectoragent.h
    qml/qmlv8debuggerclientconstants.h
    registerhandler.cpp registerhandler.h
    rrsupport.cpp rrsupport.h
    shared/cdbsymbolpathlisteditor.cpp shared/cdbsymbolpathlisteditor.h
    shared/coredumputils.cpp shared/coredumputils.h
    shared/hostutils.cpp shared/hostutils.h
    shared/peutils.cpp shared/peutils.h
    shared/symbolpathsdialog.cpp shared/symbolpathsdialog.h
    simplifytype.cpp simplifytype.h
    sourceagent.cpp sourceagent.h
    sourcefileshandler.cpp sourcefileshandler.h
    sourceutils.cpp sourceutils.h
    stackframe.cpp stackframe.h
    stackhandler.cpp stackhandler.h
    stackwindow.cpp stackwindow.h
    terminal.cpp terminal.h
    threaddata.h
    threadshandler.cpp threadshandler.h
    unstartedappwatcherdialog.cpp unstartedappwatcherdialog.h
    uvsc/uvscclient.cpp uvsc/uvscclient.h
    uvsc/uvscdatatypes.h
    uvsc/uvscengine.cpp uvsc/uvscengine.h
    uvsc/uvscfunctions.h
    uvsc/uvscimpl.cpp uvsc/uvscimpl.h
    uvsc/uvscutils.cpp uvsc/uvscutils.h
    watchdata.cpp watchdata.h
    watchdelegatewidgets.cpp watchdelegatewidgets.h
    watchhandler.cpp watchhandler.h
    watchutils.cpp watchutils.h
    watchwindow.cpp watchwindow.h
)

extend_qtc_plugin(Debugger
  SOURCES debuggertest.cpp debuggertest.h
  # Optimizing takes minutes, and the optimized PCH would be rejected.
  SOURCES_PROPERTIES
    COMPILE_OPTIONS "$<IF:$<BOOL:${MSVC}>,/Od,-O0>"
    SKIP_PRECOMPILE_HEADERS ON
)

extend_qtc_plugin(Debugger
  CONDITION WIN32
  SOURCES registerpostmortemaction.cpp registerpostmortemaction.h
  DEFINES UNICODE _UNICODE
)

extend_qtc_plugin(Debugger
  SOURCES
    mcpintrospection.cpp
    mcpsessionstate.cpp mcpsessionstate.h
    mcpsupport.cpp mcpsupport.h mcpsupport_p.h
  DEPENDS McpServerLib
)

file(GLOB_RECURSE images RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} images/*)
qtc_add_resources(Debugger "images"
  PREFIX "/debugger"
  FILES ${images}
)
file(GLOB_RECURSE test_cases RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} unit-tests/*)
qtc_add_resources(Debugger "testcases"
  CONDITION WITH_TESTS
  PREFIX "/debugger"
  FILES ${test_cases}
)

add_qtc_library(ptracepreload SHARED
    CONDITION LINUX
    SKIP_PCH
    SOURCES ptracepreload.c
)

include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_LIBRARIES "") # Ensure no external link dependencies interfere with the probe
check_cxx_source_compiles("
    typedef __int128_t int128_t;
    int main() {
        volatile int128_t v = 12345678901234567890ULL;
        unsigned int base = 10;
        unsigned int rem = (unsigned int)(v % base);
        v = v / base;
        (void)rem;
        (void)v;
        return 0;
    }
" HAVE_INT128)

extend_qtc_plugin(Debugger
  CONDITION HAVE_INT128
  DEFINES HAVE_INT128
)
