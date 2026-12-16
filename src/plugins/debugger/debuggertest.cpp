// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#ifdef WITH_TESTS

#include "debuggertest.h"

#include "breakhandler.h"
#include "cdb/cdbengine.h"
#include "cdb/cdbimpl.h"
#include "cdb/cdbparsehelpers.h"
#include "dap/pydapengine.h"
#include "console/console.h"
#include "console/consoleedit.h"
#include "console/consoleitemdelegate.h"
#include "console/consoleitemmodel.h"
#include "console/consoleview.h"
#include "debuggeractions.h"
#include "disassembleragent.h"
#include "disassemblerlines.h"
#include "debuggerconstants.h"
#include "debuggercore.h"
#include "debuggerdialogs.h"
#include "debuggerengine.h"
#include "debuggerengineinterface.h"
#include "debuggericons.h"
#include "debuggerinternalconstants.h"
#include "debuggeritem.h"
#include "debuggeritemmanager.h"
#include "debuggerkitaspect.h"
#include "debuggertr.h"
#include "debuggerrunconfigurationaspect.h"
#include "debuggerruncontrol.h"
#include "debuggersourcepathmappingwidget.h"
#include "enginemanager.h"
#include "logwindow.h"
#include "mcpsessionstate.h"
#include "mcpsupport.h"
#include "mcpsupport_p.h"
#include "moduleshandler.h"
#include "qml/qmlengine.h"
#include "qml/qmlimpl.h"
#include "gdb/gdbengine.h"
#include "gdb/gdbsettings.h"
#include "lldb/lldbengine.h"
#include "genericdebuggerengine.h"
#include "languagehandoff.h"
#include "registerhandler.h"
#include "rrsupport.h"
#include "shared/hostutils.h"
#include "stackframe.h"
#include "commonoptionspage.h"
#include "sourceutils.h"
#include "stackhandler.h"
#include "threadshandler.h"
#include "watchhandler.h"
#include "watchutils.h"
#include "watchwindow.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/documentmanager.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>
#include <coreplugin/modemanager.h>

#include <cplusplus/CppDocument.h>

#include <cppeditor/cpptoolstestcase.h>

#include <projectexplorer/abi.h>
#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildmanager.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/devicesupport/idevicefactory.h>
#include <projectexplorer/devicesupport/sshparameters.h>
#include <projectexplorer/kit.h>
#include <projectexplorer/kitmanager.h>
#include <projectexplorer/projectexplorer.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/projectexplorersettings.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/runcontrol.h>
#include <projectexplorer/toolchain.h>
#include <projectexplorer/toolchainkitaspect.h>

#include <qtsupport/baseqtversion.h>
#include <qtsupport/qtkitaspect.h>

#include <texteditor/texteditor.h>

#include <utils/algorithm.h>
#include <utils/basetreeview.h>
#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/hostosinfo.h>
#include <utils/qtcprocess.h>
#include <utils/store.h>
#include <utils/url.h>

#include <QAbstractItemDelegate>
#include <QAbstractProxyModel>
#include <QApplication>
#include <QClipboard>
#include <QIdentityProxyModel>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStyleOption>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTestEventLoop>
#include <QTextBlock>
#include <QTreeView>
#include <QTimer>
#include <QToolButton>
#include <QVersionNumber>
#include <QtEndian>

#include <memory>
#include <optional>
#include <utility>

//#define WITH_BENCHMARK
#ifdef WITH_BENCHMARK
#include <valgrind/callgrind.h>
#endif

using namespace Core;
using namespace ProjectExplorer;
using namespace Utils;
#endif // WITH_TESTS

namespace Debugger::Internal {
static bool s_testRun = false;
bool isTestRun() { return s_testRun; }
} // Debugger::Internal

#ifdef WITH_TESTS
namespace Debugger::Internal {

class DebuggerUnitTests : public QObject
{
    Q_OBJECT

public:
    DebuggerUnitTests() = default;

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testDebuggerMatching_data();
    void testDebuggerMatching();
    void testRrLaunchLine();
    void testRrTraceRoot();
    void testDeviceDetectionDoesNotBlock();
    void testDeviceDetectionFailedExtraction();
    void testDeviceDetectionKnownItemRemoved();
    void testDeviceDetectionDapForLinkedGdb();
    void testFunctionCallTargets_data();
    void testFunctionCallTargets();
    void testSkipKnownFrames_data();
    void testSkipKnownFrames();

    void testBenchmark();
    void testStateMachine();
    void testGdbDapEngineRunsASession();
    void testConsoleInputHistoryContexts();
    void testConsoleQmlCompatibilityMode();
    void testConsoleOutputNavigation();
    void testConsoleOutputNavigationClick();
    void testConsoleClickReturnsToPrompt();
    void testConsoleStartupHistory();
    void testConsoleStartupBuildFailure();
    void testConsoleRestartKeepsQmlArguments();
    void testConsoleBreakOnMainOnce();
    void testConsoleStartupFocus_data();
    void testConsoleStartupFocus();
    void testGdbConsoleCommands();
    void testGdbConsoleFinish();
    void testGdbBreakOnMain_data();
    void testGdbBreakOnMain();
    void testGdbConsoleBreakpointCommands_data();
    void testGdbConsoleBreakpointCommands();
    void testGdbConsoleInterrupt();

    void testRegisterValue_data();
    void testRegisterValue();
    void testWideRegisterValues();

    void testDebuggerLanguages_data();
    void testDebuggerLanguages();

    void testInferiorStartData();
    void testEnvironmentForUnknownDevice();
    void testLldbInferiorStartData();
    void testDebugInfoDEnvironment_data();
    void testDebugInfoDEnvironment();
    void testDebugInfoDMigration_data();
    void testDebugInfoDMigration();
    void testCdbImplStartData();
    void testCdbImplCommandLine();
    void testCdbImplArtificialThreadStop();
    void testCdbImplStoppedByException();
    void testCdbImplResolvedBreakpointUpdates();
    void testCdbImplBreakpointStopMessages();
    void testCdbImplStepIntoLanding();
    void testCdbImplJustMyCodeUserFile();
    void testCdbImplJustMyCode();
    void testCdbImplJustMyCodeLeavesForUserCode();
    void testCdbImplJustMyCodeNext();
    void testCdbImplJustMyCodeForget();
    void testCdbImplJustMyCodeUnsupported();
    void testCdbImplJustMyCodeOwnBreakIn();
    void testCdbImplBreakpointRemovedWhileRunning();
    void testCdbImplBreakpointRemovedDuringStep();
    void testCdbImplBreakpointRemovedDuringRunToFunction();
    void testCdbImplRunToFunctionMatchesMembers();
    void testCdbImplBreakpointReenabledWhileRunning();
    void testCdbImplBreakpointUpdateReplaces();
    void testCdbImplAmbiguousBreakpointWhileRunning();
    void testCdbImplSubBreakpointEnabled();
    void testCdbImplAssignValue();
    void testCdbImplExtensionLocals();
    void testCdbImplStatusReports();
    void testCdbImplInterpreterBreakpointWithoutPython();
    void testCdbImplPythonDumperOff();
    void testCdbImplExceptionAfterInternalStop();
    void testCdbImplAttach_data();
    void testCdbImplAttach();
    void testCdbImplShutdownDetachesAttached();
    void testCdbImplSessionPidFailure();
    void testCdbImplStopReports();
    void testCdbImplCoreStopException();
    void testCdbImplQuitStoppedSession();
    void testCdbImplScriptMessages();
    void testCdbImplDebuggeeOutput();
    void testCdbImplExtensionCommandLines();
    void testCdbImplPipedDumperModules();
    void testCdbImplDeviceCdbGetsPipedDumpers();
    void testPipedDumperScripts();
    void testPyDapScriptArguments();
    void testCdbImplBreakpointInsertCommand();
    void testCdbImplBreakpointModuleScope();
    void testCdbImplDisassemblyRange();
    void testCdbImplNormalizedSourceFileName();
    void testCdbImplModulesTree();
    void testCdbImplSymbolName();
    void testCdbImplRegistersTree();
    void testCdbImplSetParameterArguments();
    void testMapsAnEmptyFileNameToNothing();
    void testHiddenLogKeepsHeadMarkerAndTail();
    void testHiddenLogHeadEndingAtTheLimit();
    void testFindsASourceFileOnTheDebuggerDevice();
    void testCdbSourcePathMapping();
    void testMappedSourcePath();
    void testKitKeepsDebuggerOfRunDevice();
    void testCdbBreakpointFileName();
    void testCdbEnvironmentScript();
    void testCdbEnvironmentScriptOnDevice();

    void testQtBuildSourceRoots_data();
    void testQtBuildSourceRoots();
    void testPdbSourceFileNames();
    void testPdbSourceFileNamesOnDevice();
    void testPeDebugStrings();

    void testDebugInfoDirectory();
    void testDebugInfoFile();
    void testMergePlatformQtPath();
    void testNormalizedSourcePathPrefix();

    void testStepsIntoACalledFunction();
    void testStepsOverACallWithoutEnteringIt();
    void testStepsOutOfACalledFunction();
    void testStepsInTheSelectedThreadWhileAnotherSitsAtABreakpoint();
    void testShowsAThreadThatSitsAtABreakpoint();
    void testCountsTheOtherThreadsStoppedAtABreakpoint();
    void testNamesTheSignalAThreadStoppedBy();
    void testMarksTheBreakpointHitsGdbHoldsBack_data();
    void testMarksTheBreakpointHitsGdbHoldsBack();
    void testMcpStepWaitsForTheNewStop_data();
    void testMcpStepWaitsForTheNewStop();
    void testMcpOperationIsNotCompleteBeforeTheStop_data();
    void testMcpOperationIsNotCompleteBeforeTheStop();
    void testMcpResumeThatFailsKeepsTheStop_data();
    void testMcpResumeThatFailsKeepsTheStop();
    void testMcpSelectFrameWaitsForItsLocals_data();
    void testMcpSelectFrameWaitsForItsLocals();
    void testMcpStackFollowsTheThreadThatStopped_data();
    void testMcpStackFollowsTheThreadThatStopped();
    void testMcpLocalsOutlastFramesAddedToTheStack_data();
    void testMcpLocalsOutlastFramesAddedToTheStack();
    void testMcpSelectFrameBeforeTheStopsLocals_data();
    void testMcpSelectFrameBeforeTheStopsLocals();
    void testLocalsOfAFrameSelectedEarlyKeepNothingOfTheOtherFrame_data();
    void testLocalsOfAFrameSelectedEarlyKeepNothingOfTheOtherFrame();
    void testAChangedValueStopsLookingChangedOnceTheDebuggeeRuns_data();
    void testAChangedValueStopsLookingChangedOnceTheDebuggeeRuns();
    void testAPaintedHexValueKeepsItsLeadingZerosLighter_data();
    void testAPaintedHexValueKeepsItsLeadingZerosLighter();
    void testAStringOfZerosKeepsItsLastDigitInNormalColor_data();
    void testAStringOfZerosKeepsItsLastDigitInNormalColor();
    void testAChangedValueKeepsItsColorAcrossSpaces_data();
    void testAChangedValueKeepsItsColorAcrossSpaces();
    void testMcpVariableFetchesItsChildren_data();
    void testMcpVariableFetchesItsChildren();
    void testMcpCollectsTheStacksOfAllThreads_data();
    void testMcpCollectsTheStacksOfAllThreads();
    void testMcpThreadStacksAreBounded_data();
    void testMcpThreadStacksAreBounded();
    void testMcpStackOfAStopInAnotherThread_data();
    void testMcpStackOfAStopInAnotherThread();
    void testMcpSelectThreadWaitsForItsStack_data();
    void testMcpSelectThreadWaitsForItsStack();
    void testMcpReadsTheRegistersOfTheCurrentStop_data();
    void testMcpReadsTheRegistersOfTheCurrentStop();
    void testMcpRegistersOfAnOuterFrame_data();
    void testMcpRegistersOfAnOuterFrame();
    void testMcpReadsAVectorRegister_data();
    void testMcpReadsAVectorRegister();
    void testMemoryRetryParts();
    void testGdbRegisterValueAsHex_data();
    void testGdbRegisterValueAsHex();
    void testMcpMemoryAccessPolicy_data();
    void testMcpMemoryAccessPolicy();
    void testMcpReadsMemory_data();
    void testMcpReadsMemory();
    void testMcpReadsMemoryUpToAnUnmappedPage_data();
    void testMcpReadsMemoryUpToAnUnmappedPage();
    void testMcpEvaluatesAnExpressionOfTheCurrentStop_data();
    void testMcpEvaluatesAnExpressionOfTheCurrentStop();
    void testMcpEvaluationKeepsTheUsersWatch_data();
    void testMcpEvaluationKeepsTheUsersWatch();
    void testMcpEvaluationsShareATemporaryWatch_data();
    void testMcpEvaluationsShareATemporaryWatch();
    void testMcpReportsCapabilities_data();
    void testMcpReportsCapabilities();
    void testDisabledBreakpointDoesNotStop_data();
    void testDisabledBreakpointDoesNotStop();
    void testDisassemblyThatMissesTheAddressMarksNoLine();
    void testOnlyMachineCodeIsOfferedADisassembly();
    void testCompiledQmlFramesAreNative();
    void testGdbEngineTakesCompiledQmlBreakpoints();
    void testABreakpointDropsThePlacesItNoLongerStandsIn();
    void testClaimedQmlBreakpointsGetNoQmlHint();
    void testUnhandledQmlBreakpointsGetAHint();
    void testReadWatchpointsNeedAccessCapability();
    void testHardwareBreakpointsNeedHardwareCapability();
    void testGdbEngineReportsRefusedWatchpoints();
    void testKitWithCompiledQmlDisablesQmlDebugging();
    void testAnEmptyDisassemblyLeavesTheViewAlone();
    void testDisassemblyLinksToItsSource();
    void testMissingSourceMessage();
    void testASkippedTopFrameNamesItsMissingSource();
    void testAStackWithoutSourcesIsFetchedInFull();
    void testCompanionFramesSurviveAStackReport();
    void testHandoffNeedsARunningNativeEngine();
    void testHandoffHoldsTheMachineUntilTheBreakpointIsIn();
    void testHandoffLandsBelowAnEntryPointWithoutSource();
    void testHandoffGivesUpWithoutAResolvedBreakpoint();
    void testHandoffStepOutLetsTheNativeCodeRunOut();
    void testHandoffBelongsToTheThreadThatArrived();
    void testHandoffWaitsForTheThreadThatStepped();
    void testHandoffDoesNotTakeAShortNameForACutOne();
    void testHandoffAcceptsAThreadKnownByAnotherName();
    void testHandoffSurvivesAStackCutAboveTheEntryPoint();
    void testHandoffLetsGoOfAHeldMachineWhenItEnds();
    void testHandoffWaitsThroughTheStopsOfTheInsertion();
    void testSkippedMachineryFramesStaySilent();
    void testAnEmptiedStackHasNoCurrentFrame();
    void testAFailedRunRestoresOnlyAPendingReset();
    void testAResumedAttachStopLeavesTheViewsAlone();
    void testTogglingDebuggingHelpersRereadsTheLocals();
    void testCopiedRowsTakeTheirLoadedChildren();
    void testReloadsAreFollowedByWhatTheStopShows();
    void testDisassemblyFollowsTheFlavorSetting();
    void testACoreSessionReadsModulesAndSources();
    void testModulesPointToTheDebuggersDevice();
    void testMoreFetchesTheStackAStepAtATime();
    void testStackMoreRowIsEnabled();
    void testAQmlStackWaitsOnlyForTheQmlEngineOfItsOwnSession();
    void testAFailedSubBreakpointToggleRestoresItsState();
    void testARefusedResumeReadsTheAttachStopAfterAll();
    void testASuccessfulRunDropsTheUnreadAttachStop();
    void testADebuggerCommandRereadsTheViews();
    void testASelectionMovingCommandIsNotUndoneByTheReread();
    void testTheDisassemblyMessageIsSaidOncePerStop();
    void testScratchEditorAdoptsSavedName();
    void testBreakpointUpdateAnnouncesItIsProceeding();
    void testInterpreterBreakpointStaysEnabled();
    void testDeferredInterpreterBreakpointIsRemoved();
    void testDeferredInterpreterBreakpointIsDeleted();
    void testDeferredInterpreterBreakpointIsUpdated();
    void testDeferredInterpreterBreakpointChangedThenDeleted();
    void testInterpreterBreakpointDeferredDuringChange();
    void testRefusedInterpreterBreakpointIsSetAnewByAChange();
    void testRefusedInterpreterBreakpointChangedTwice();
    void testInterpreterBreakpointChangedDuringInsert();
    void testInterpreterBreakpointChangedAndDeletedDuringInsert();
    void testDeferredInterpreterBreakpointRemovedOnTheWay();
    void testScriptConsoleEvaluatesThroughTheBackend();
    void testScriptConsoleWaitsForAnAnsweringRuntime();
    void testAFailedConnectionAsksWhetherToRetry();
    void testConsoleEntryExpandsThroughTheBackend();
    void testQuitDuringSetupAbortsTheBackend();
    void testShutdownKillsADebuggerThatDoesNotQuit();
    void testStoppingTheRecordingEndsTheReverseDirection();
    void testReplayTargetOffersTheReverseDirection();
    void testReplayTargetRunsBackwards_data();
    void testReplayTargetRunsBackwards();
    void testABackendOnACompanionsDebuggeeFollowsTheCompanion();
    void testInspectorToolsGoThroughTheBackend();
    void testInspectorTreeFollowsTheSettings();
    void testConsoleChildrenFollowSortStructMembers();
    void testBreakpointFileNameSpelledAsOnDisk();
    void testUnresolvedLegacyLanguagesSurviveASave();
    void testLegacyQmlAndPythonKeepsBothLanguages();
    void testJavaOnlyEnablesNoOtherDebugger();
    void testProjectSourcePathMap();
    void testAutomaticDebugsAJavaLaunchAsJava();
    void testPdbOwnsTheTerminalOnlyForALocalPythonRun();
    void testNativeMixedEnvironmentVariableWins();
    void testOverrideKitDebugger();
    void testPluginBringsTheBackend();
    void testPluginFailsToBringTheBackend();
    void testPluginBackendFailsToSetUp();
    void testPluginBackendNeedsCppDebugging();
    void testCombinedEngineNeedsNoQmlChannel();
    void testQmlInspectorLeavesParentlessObjectsCollapsed();
    void testInspectorFollowsParentlessObjects();
    void testInspectorDefersManyDelegates();
    void testNamespaceFromQObjectRtti_data();
    void testNamespaceFromQObjectRtti();

    void testTerminateMessage();
    void testWinShortPathName();

    void testCdbDisassemblyKeepsDecoratedNames();

private:
    static bool startCdbStandIn(CdbImpl &cdb, QStringList *written);
    static void answerCdbBuiltin(CdbImpl &cdb, int token);

    CppEditor::Tests::TemporaryCopiedDir *m_tmpDir = nullptr;
};

void DebuggerUnitTests::initTestCase()
{
//    const QList<Kit *> allKits = KitManager::kits();
//    if (allKits.count() != 1)
//        QSKIP("This test requires exactly one kit to be present");
//    const Toolchain * const toolchain = ToolchainKitAspect::toolchain(allKits.first());
//    if (!toolchain)
//        QSKIP("This test requires that there is a kit with a toolchain.");
//    bool hasClangExecutable;
//    clangExecutableFromSettings(toolchain->typeId(), &hasClangExecutable);
//    if (!hasClangExecutable)
//        QSKIP("No clang suitable for analyzing found");

    s_testRun = true;
    m_tmpDir = new CppEditor::Tests::TemporaryCopiedDir(":/debugger/unit-tests");
    QVERIFY(m_tmpDir->isValid());
}

void DebuggerUnitTests::cleanupTestCase()
{
    delete m_tmpDir;
}

static Kit *kitWithAQt()
{
    return Utils::findOr(KitManager::kits(), nullptr, [](Kit *kit) {
        return kit->isValid() && QtSupport::QtKitAspect::qtVersion(kit);
    });
}

void DebuggerUnitTests::testStateMachine()
{
    FilePath proFile = m_tmpDir->absolutePath("simple/simple.pro");

    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to build its project with.");
    CppEditor::Tests::ProjectOpenerAndCloser projectManager;
    QVERIFY(projectManager.open(proFile, kit));

    QEventLoop loop;
    connect(BuildManager::instance(), &BuildManager::buildQueueFinished,
            &loop, &QEventLoop::quit);
    BuildManager::buildProjectWithDependencies(ProjectManager::startupProject());
    loop.exec();

    const QScopeGuard cleanup([] { EditorManager::closeAllEditors(false); });

    RunConfiguration *rc = activeRunConfigForActiveProject();
    QVERIFY(rc);

    auto runControl = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl->copyDataFromRunConfiguration(rc);

    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setInferior(rc->runnable());
    rp.setTestCase(TestNoBoundsOfCurrentFunction);

    connect(runControl, &RunControl::stopped,
            &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);

    runControl->setRunRecipe(debuggerRecipe(runControl, rp));
    runControl->start();

    // The debuggee faults on purpose and is held there, so the session has to
    // be ended for it to report the stop.
    QTRY_VERIFY_WITH_TIMEOUT(runControl->isRunning(), 30000);
    runControl->initiateStop();
    QTestEventLoop::instance().enterLoop(30);
    QVERIFY(!QTestEventLoop::instance().timeout());
}

void DebuggerUnitTests::testConsoleInputHistoryContexts()
{
    Console *console = debuggerConsole();
    auto *modeSelector = qobject_cast<QComboBox *>(console->toolBarWidgets().value(0));
    QVERIFY(modeSelector);
    const int originalMode = modeSelector->currentIndex();
    const QScopeGuard restoreMode([modeSelector, originalMode] {
        modeSelector->setCurrentIndex(originalMode);
    });

    ConsoleItemModel model;
    modeSelector->setCurrentIndex(int(ConsoleMode::Qml));
    model.setHistoryContext(int(ConsoleMode::Qml));
    QCOMPARE(model.index(0, 0).data(ConsoleItem::HistoryContextRole).toInt(),
             int(ConsoleMode::Qml));

    model.setData(model.index(0, 0), QString("qml expression"), ConsoleItem::ExpressionRole);
    model.shiftEditableRow(int(ConsoleMode::Qml));
    model.setHistoryContext(int(ConsoleMode::Backend));
    model.setData(model.index(1, 0), QString("gdb command"), ConsoleItem::ExpressionRole);
    model.shiftEditableRow(int(ConsoleMode::Backend));

    QCOMPARE(model.rowCount(), 3);
    QCOMPARE(model.index(0, 0).data(ConsoleItem::ExpressionRole).toString(),
             QString("qml expression"));
    QCOMPARE(model.index(0, 0).data(ConsoleItem::HistoryContextRole).toInt(),
             int(ConsoleMode::Qml));
    QCOMPARE(model.index(1, 0).data(ConsoleItem::HistoryContextRole).toInt(),
             int(ConsoleMode::Backend));
    QCOMPARE(model.index(2, 0).data(ConsoleItem::HistoryContextRole).toInt(),
             int(ConsoleMode::Backend));

    ConsoleEdit edit(model.index(2, 0), nullptr);
    modeSelector->setCurrentIndex(int(ConsoleMode::Backend));
    QTest::keyClick(&edit, Qt::Key_Up);
    QCOMPARE(edit.toPlainText(), QString("gdb command"));
    modeSelector->setCurrentIndex(int(ConsoleMode::Qml));
    QTest::keyClick(&edit, Qt::Key_Up);
    QCOMPARE(edit.toPlainText(), QString("qml expression"));

    model.clear();
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.index(0, 0).data(ConsoleItem::HistoryContextRole).toInt(),
             int(ConsoleMode::Backend));
}

void DebuggerUnitTests::testConsoleOutputNavigation()
{
    Console *console = debuggerConsole();
    console->clearContents();
    const QScopeGuard cleanup([console] { console->clearContents(); });
    console->printCommandOutput("Breakpoint 1 at main.cpp:42:3\n"
                                "Breakpoint 2 at C:/work tree/file.cpp:7\n",
                                ConsoleItem::DefaultType);
    console->printCommandOutput("Breakpoint 3 at 0x000000: file C:/work tree/file.cpp, line 8.\n",
                                ConsoleItem::DefaultType);
    console->printCommandOutput("Error in other.cpp:9\n", ConsoleItem::ErrorType);
    console->printCommandOutput(QString(20000, 'x'), ConsoleItem::DefaultType);

    auto *view = console->outputWidget(nullptr)->findChild<QTreeView *>();
    QVERIFY(view);
    QAbstractItemModel *model = view->model();
    QTRY_COMPARE(model->rowCount(), 8);
    QCOMPARE(model->index(0, 0).data(ConsoleItem::FileRole).toString(), QString("main.cpp"));
    QCOMPARE(model->index(0, 0).data(ConsoleItem::LineRole).toInt(), 42);
    QCOMPARE(model->index(1, 0).data(ConsoleItem::FileRole).toString(),
             QString("C:/work tree/file.cpp"));
    QCOMPARE(model->index(1, 0).data(ConsoleItem::LineRole).toInt(), 7);
    QCOMPARE(model->index(2, 0).data(ConsoleItem::FileRole).toString(),
             QString("C:/work tree/file.cpp"));
    QCOMPARE(model->index(2, 0).data(ConsoleItem::LineRole).toInt(), 8);
    QCOMPARE(model->index(3, 0).data(ConsoleItem::TypeRole).toInt(), ConsoleItem::ErrorType);
    QCOMPARE(model->index(3, 0).data(ConsoleItem::FileRole).toString(), QString("other.cpp"));
    QCOMPARE(model->index(3, 0).data(ConsoleItem::LineRole).toInt(), 9);
    QCOMPARE(model->index(4, 0).data(Qt::DisplayRole).toString().size(), 8192);
    QCOMPARE(model->index(5, 0).data(Qt::DisplayRole).toString().size(), 8192);
    QCOMPARE(model->index(6, 0).data(Qt::DisplayRole).toString().size(), 3616);
}

void DebuggerUnitTests::testConsoleQmlCompatibilityMode()
{
    Console *console = debuggerConsole();
    console->clearContents();
    const QScopeGuard clearConsole([console] { console->clearContents(); });

    auto *modeSelector = qobject_cast<QComboBox *>(console->toolBarWidgets().value(0));
    QVERIFY(modeSelector);
    const int originalMode = modeSelector->currentIndex();
    const QScopeGuard restoreMode([modeSelector, originalMode] {
        modeSelector->setCurrentIndex(originalMode);
    });

    QObject evaluatorOwner;
    const QScopeGuard clearEvaluator([console, &evaluatorOwner] {
        console->setScriptEvaluator(&evaluatorOwner, {});
    });
    QString evaluatedExpression;
    console->setScriptEvaluator(&evaluatorOwner, [&](const QString &expression) {
        evaluatedExpression = expression;
    });

    QCOMPARE(modeSelector->itemText(int(ConsoleMode::Qml)), QString("QML / JavaScript"));
    QVERIFY(modeSelector->isEnabled());
    modeSelector->setCurrentIndex(int(ConsoleMode::Qml));
    QCOMPARE(console->mode(), ConsoleMode::Qml);
    console->evaluate("1 + 1");
    QCOMPARE(evaluatedExpression, QString("1 + 1"));
}

void DebuggerUnitTests::testConsoleOutputNavigationClick()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const Utils::FilePath sourceFile = Utils::FilePath::fromString(
        tempDir.filePath("console-navigation.cpp"));
    QVERIFY(sourceFile.writeFileContents("int main()\n{\n    return 0;\n}\n"));

    Console *console = debuggerConsole();
    console->clearContents();
    QWidget *consoleWidget = console->outputWidget(nullptr);
    const bool wasVisible = consoleWidget->isVisible();
    auto cleanup = qScopeGuard([&] {
        if (Core::IDocument *document = Core::EditorManager::currentDocument()) {
            if (document->filePath() == sourceFile)
                Core::EditorManager::closeDocuments({document}, false);
        }
        console->clearContents();
        if (!wasVisible)
            consoleWidget->hide();
    });
    console->printCommandOutput("Error at " + sourceFile.toUrlishString() + ":3\n",
                                ConsoleItem::ErrorType);

    auto *view = static_cast<ConsoleView *>(consoleWidget->findChild<QTreeView *>());
    QVERIFY(view);
    auto *proxyModel = qobject_cast<QAbstractProxyModel *>(view->model());
    QVERIFY(proxyModel);
    auto *model = qobject_cast<ConsoleItemModel *>(proxyModel->sourceModel());
    QVERIFY(model);
    QTRY_COMPARE(model->rowCount(), 2);

    consoleWidget->resize(900, 400);
    consoleWidget->show();
    QCoreApplication::processEvents();
    console->setFocus();
    QCoreApplication::processEvents();
    const QModelIndex sourceIndex = model->index(0, 0);
    const QModelIndex viewIndex = proxyModel->mapFromSource(sourceIndex);
    QVERIFY(viewIndex.isValid());
    const ConsoleItemPositions positions(model, view->visualRect(viewIndex), view->font(),
                                         true, false);
    QVERIFY(!positions.fileArea().isEmpty());

    QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, positions.fileArea().center());
    QTRY_VERIFY(Core::EditorManager::currentDocument());
    QCOMPARE(Core::EditorManager::currentDocument()->filePath(), sourceFile);
    auto *editor = TextEditor::BaseTextEditor::currentTextEditor();
    QVERIFY(editor);
    QCOMPARE(editor->currentLine(), 3);
}

void DebuggerUnitTests::testConsoleClickReturnsToPrompt()
{
    Console *console = debuggerConsole();
    console->clearContents();
    QWidget *consoleWidget = console->outputWidget(nullptr);
    const bool wasVisible = consoleWidget->isVisible();
    const QScopeGuard cleanup([console, consoleWidget, wasVisible] {
        console->clearContents();
        if (!wasVisible)
            consoleWidget->hide();
    });

    auto *view = static_cast<ConsoleView *>(consoleWidget->findChild<QTreeView *>());
    QVERIFY(view);
    auto *proxyModel = qobject_cast<QAbstractProxyModel *>(view->model());
    QVERIFY(proxyModel);
    auto *model = qobject_cast<ConsoleItemModel *>(proxyModel->sourceModel());
    QVERIFY(model);

    model->setData(model->index(0, 0), QString("previous command ").repeated(100),
                   ConsoleItem::ExpressionRole);
    model->shiftEditableRow(int(console->mode()));
    consoleWidget->resize(900, 400);
    consoleWidget->hide();
    console->setFocus();
    consoleWidget->show();
    QCoreApplication::processEvents();

    const auto focusedInput = [view] {
        auto *edit = qobject_cast<ConsoleEdit *>(QApplication::focusWidget());
        return edit && view->isAncestorOf(edit) ? edit : nullptr;
    };
    QTRY_VERIFY(focusedInput());
    auto *edit = focusedInput();

    const QModelIndex historyIndex = proxyModel->mapFromSource(model->index(0, 0));
    QTest::mouseClick(view->viewport(), Qt::LeftButton, {},
                      view->visualRect(historyIndex).center());

    QCOMPARE(view->currentIndex(), historyIndex);
    QTRY_VERIFY(view->visualRect(historyIndex).height()
                > view->visualRect(proxyModel->mapFromSource(model->index(1, 0))).height());
    const QModelIndex promptIndex = proxyModel->mapFromSource(model->index(1, 0));
    view->scrollTo(promptIndex);
    QTRY_VERIFY(view->viewport()->rect().contains(view->visualRect(promptIndex).center()));
    QTest::mouseClick(view->viewport(), Qt::LeftButton, {},
                      view->visualRect(promptIndex).center());
    QCOMPARE(view->currentIndex(), promptIndex);
    QVERIFY(promptIndex.flags().testFlag(Qt::ItemIsEditable));

    QTRY_VERIFY(focusedInput());
    edit = focusedInput();
    QCOMPARE(edit->document()->documentMargin(), 0.0);
    QCOMPARE(edit->geometry(), view->visualRect(promptIndex));
    QCOMPARE(edit->viewport()->geometry().left() + edit->cursorRect().left(),
             ConsoleItemPositions::ITEM_PADDING_H + ConsoleItemPositions::TASK_ICON_SIZE
                 + ConsoleItemPositions::ITEM_SPACING);
    QCOMPARE(edit->viewport()->geometry().top() + edit->cursorRect().top(),
             ConsoleItemPositions::ITEM_EDITOR_PADDING_V);
    QTest::keyClicks(edit, "x");
    QCOMPARE(edit->toPlainText(), QString("x"));
    QTest::keyClick(edit, Qt::Key_Return);
    QCoreApplication::processEvents();
    QTRY_VERIFY(focusedInput());
}

void DebuggerUnitTests::testConsoleStartupHistory()
{
    QVERIFY(!ProjectManager::startupProject());
    Console *console = debuggerConsole();
    console->clearContents();
    const QScopeGuard cleanup([console] {
        console->clearContents();
        console->hide();
    });
    console->popup(IOutputPane::WithFocus);
    QTRY_VERIFY(console->hasFocus());
    auto *edit = qobject_cast<ConsoleEdit *>(QApplication::focusWidget());
    QVERIFY(edit);
    QTest::keyClicks(edit, "start");
    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY(console->hasFocus());
    edit = qobject_cast<ConsoleEdit *>(QApplication::focusWidget());
    QVERIFY(edit);
    QTest::keyClick(edit, Qt::Key_Up);
    QCOMPARE(edit->toPlainText(), QString("start"));
    QTest::keyClick(edit, Qt::Key_Down);
    QVERIFY(edit->toPlainText().isEmpty());
}

void DebuggerUnitTests::testConsoleRestartKeepsQmlArguments()
{
    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a Qt kit.");
    RunControl runControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl.setKit(kit);
    DebuggerRunParameters parameters;
    parameters.setInferiorExecutable(FilePath::fromString("/test/qml-app"));
    parameters.setInferiorArguments("initial");
    parameters.setQmlDebugging(true);
    parameters.setQmlServer(QUrl("tcp://127.0.0.1:3768"));
    const Result<> result = parameters.fixupParameters(&runControl);
    QVERIFY2(result, result ? "" : qPrintable(result.error()));
    const QStringList initial = parameters.inferior().command.splitArguments();
    QCOMPARE(initial.size(), 2);
    QVERIFY(initial.last().startsWith("-qmljsdebugger="));
    parameters.setInferiorUserArguments("updated \"two words\"");
    QCOMPARE(parameters.inferior().command.splitArguments(),
             QStringList({"updated", "two words", initial.last()}));
    parameters.setInferiorUserArguments("again");
    QCOMPARE(parameters.inferior().command.splitArguments(),
             QStringList({"again", initial.last()}));
}

void DebuggerUnitTests::testConsoleBreakOnMainOnce()
{
    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a Qt kit.");
    RunControl runControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl.setKit(kit);
    runControl.setExtraData({{Debugger::Constants::BREAK_ON_MAIN, true},
                             {"unrelated", true}});
    DebuggerRunParameters first;
    QVERIFY(first.fixupParameters(&runControl));
    QVERIFY(first.breakOnMain());
    QVERIFY(!runControl.extraData().contains(Debugger::Constants::BREAK_ON_MAIN));
    QCOMPARE(runControl.extraData().value("unrelated").toBool(), true);

    DebuggerRunParameters rerun;
    QVERIFY(rerun.fixupParameters(&runControl));
    QVERIFY(!rerun.breakOnMain());
}

void DebuggerUnitTests::testConsoleStartupBuildFailure()
{
    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to build its project with.");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath root = FilePath::fromString(dir.path());
    const FilePath projectFile = root / "broken.pro";
    QVERIFY(projectFile.writeFileContents("CONFIG -= qt\nSOURCES = main.cpp\n"));
    QVERIFY((root / "main.cpp").writeFileContents("#error expected console startup failure\n"));
    CppEditor::Tests::ProjectOpenerAndCloser projects;
    QVERIFY(projects.open(projectFile, kit));

    const auto buildBeforeRun = globalProjectExplorerSettings().buildBeforeDeploy();
    globalProjectExplorerSettings().buildBeforeDeploy.setValue(BuildBeforeRunMode::WholeProject);
    const Id previousMode = ModeManager::currentModeId();
    Console *console = debuggerConsole();
    QWidget *widget = console->outputWidget(nullptr);
    const bool wasVisible = widget->isVisible();
    const QScopeGuard restore([=] {
        globalProjectExplorerSettings().buildBeforeDeploy.setValue(buildBeforeRun);
        ModeManager::activateMode(previousMode);
        console->clearContents();
        if (!wasVisible)
            widget->hide();
    });
    ModeManager::activateMode(Core::Constants::MODE_EDIT);
    widget->show();
    console->setFocus();
    QTRY_VERIFY(console->hasFocus());
    QSignalSpy buildFinished(BuildManager::instance(), &BuildManager::buildQueueFinished);
    console->evaluate("start");
    QTRY_VERIFY_WITH_TIMEOUT(!buildFinished.isEmpty(), 60000);
    QCOMPARE(buildFinished.constFirst().constFirst().toBool(), false);

    // A failed startup must not reopen the pane on a later, unrelated mode change.
    QSignalSpy showConsole(console, &IOutputPane::showPage);
    ModeManager::activateMode(Debugger::Constants::MODE_DEBUG);
    bool modeChangeHandled = false;
    QTimer::singleShot(0, this, [&modeChangeHandled] { modeChangeHandled = true; });
    QTRY_VERIFY(modeChangeHandled);
    QCOMPARE(showConsole.count(), 0);
}

void DebuggerUnitTests::testConsoleStartupFocus_data()
{
    QTest::addColumn<bool>("alreadyDebugging");
    QTest::newRow("from-edit") << false;
    QTest::newRow("already-debug-mode") << true;
}

void DebuggerUnitTests::testConsoleStartupFocus()
{
    QFETCH(bool, alreadyDebugging);
    Kit *kit = kitWithAQt();
    if (!kit || DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("This test needs a Qt kit with GDB.");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath root = FilePath::fromString(dir.path());
    const FilePath projectFile = root / "console.pro";
    QVERIFY(projectFile.writeFileContents("CONFIG -= qt\nSOURCES = main.cpp\n"));
    QVERIFY((root / "main.cpp").writeFileContents(
        "int main()\n{\n    volatile int i = 1;\n    return i - 1;\n}\n"));
    CppEditor::Tests::ProjectOpenerAndCloser projects;
    QVERIFY(projects.open(projectFile, kit));
    Project *project = projects.projects().constFirst();
    const bool useGeneric = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(false);
    const Id previousMode = ModeManager::currentModeId();
    Console *console = debuggerConsole();
    console->clearContents();
    const QScopeGuard cleanup([=] {
        for (RunControl *runControl : ProjectExplorerPlugin::allRunControls()) {
            if (runControl->project() == project && runControl->isRunning()) {
                const QPointer<RunControl> control(runControl);
                control->initiateStop();
                if (!QTest::qWaitFor([control] { return !control || control->isStopped(); }, 30000)
                    && control) {
                    control->forceStop();
                }
            }
        }
        commonSettings().useGenericDebugger.setValue(useGeneric);
        ModeManager::activateMode(previousMode);
        console->clearContents();
        console->hide();
    });
    ModeManager::activateMode(alreadyDebugging ? Id(Debugger::Constants::MODE_DEBUG)
                                              : Id(Core::Constants::MODE_EDIT));
    console->popup(IOutputPane::WithFocus);
    QTRY_VERIFY(console->hasFocus());
    auto *edit = qobject_cast<ConsoleEdit *>(QApplication::focusWidget());
    QVERIFY(edit);
    QTest::keyClicks(edit, "start");
    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(EngineManager::currentEngine()
                             && EngineManager::currentEngine()->state() == InferiorStopOk, 60000);
    const QPointer<DebuggerEngine> engine = EngineManager::currentEngine();
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->stackHandler()->currentFrame().line == 3, 30000);
    QTRY_VERIFY(console->hasFocus());
    QVERIFY(console->outputWidget(nullptr)->isVisible());
    auto *view = console->outputWidget(nullptr)->findChild<QTreeView *>();
    QVERIFY(view);
    QCOMPARE(view->model()->index(0, 0).data(ConsoleItem::ExpressionRole).toString(),
             QString("start"));
    QCOMPARE(view->model()->index(0, 0).data(ConsoleItem::HistoryContextRole).toInt(),
             int(ConsoleMode::Backend));
    edit = qobject_cast<ConsoleEdit *>(QApplication::focusWidget());
    QVERIFY(edit);
    QTest::keyClicks(edit, "next");
    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->state() == InferiorStopOk
                             && engine->stackHandler()->currentFrame().line == 4, 30000);
    QTRY_VERIFY(console->hasFocus());
}

// The DAP engines are reachable only through a run mode, so whether one still
// works is answered by having it debug something. gdb speaks the protocol
// itself, which is what its DAP engine is for, so nothing else is needed.
void DebuggerUnitTests::testGdbDapEngineRunsASession()
{
    FilePath proFile = m_tmpDir->absolutePath("simple/simple.pro");

    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to build its project with.");
    CppEditor::Tests::ProjectOpenerAndCloser projectManager;
    QVERIFY(projectManager.open(proFile, kit));

    QEventLoop loop;
    connect(BuildManager::instance(), &BuildManager::buildQueueFinished,
            &loop, &QEventLoop::quit);
    BuildManager::buildProjectWithDependencies(ProjectManager::startupProject());
    loop.exec();

    const QScopeGuard cleanup([] { EditorManager::closeAllEditors(false); });

    RunConfiguration *rc = activeRunConfigForActiveProject();
    QVERIFY(rc);

    auto runControl = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl->copyDataFromRunConfiguration(rc);

    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setInferior(rc->runnable());
    // The DAP mode under test is gdb's, and the kit's debugger is whatever the
    // machine has: on a macOS kit that is lldb, which answers none of it.
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of this kit is not gdb.");
    // gdb only grew its DAP mode along the way, and the engine refuses an older
    // one rather than talking to something that will not answer.
    if (QVersionNumber::fromString(rp.version()) < QVersionNumber(14, 0, 50))
        QSKIP("The debugger of this kit is too old for its DAP mode.");
    // What sends the session to the DAP engine instead of the native one.
    rp.setCppEngineType(GdbDapEngineType);

    connect(runControl, &RunControl::stopped,
            &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);

    runControl->setRunRecipe(debuggerRecipe(runControl, rp));
    runControl->start();

    // The debuggee faults on purpose, so a session that got through to the
    // adapter ends up holding it there. Nothing short of the whole exchange -
    // the adapter started, the initialize answered, the launch taken and the
    // stop reported - arrives at a stopped inferior.
    const auto dapEngine = [] {
        for (const QPointer<DebuggerEngine> &candidate : EngineManager::engines()) {
            if (candidate && candidate->objectName() == "GdbDapEngine")
                return candidate;
        }
        return QPointer<DebuggerEngine>();
    };
    // EngineManager holds the whole application's engines, and the test before
    // this one leaves its own behind, so pick by name.
    QTRY_VERIFY_WITH_TIMEOUT(dapEngine(), 10000);
    const QPointer<DebuggerEngine> engine = dapEngine();
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->state() == InferiorStopOk, 30000);

    runControl->initiateStop();
    QTestEventLoop::instance().enterLoop(30);
    QVERIFY(!QTestEventLoop::instance().timeout());
}

enum FakeEnum { FakeDebuggerCommonSettingsId };

void DebuggerUnitTests::testBenchmark()
{
#ifdef WITH_BENCHMARK
    CALLGRIND_START_INSTRUMENTATION;
    volatile Id id1 = Id(DEBUGGER_COMMON_SETTINGS_ID);
    CALLGRIND_STOP_INSTRUMENTATION;
    CALLGRIND_DUMP_STATS;

    CALLGRIND_START_INSTRUMENTATION;
    volatile FakeEnum id2 = FakeDebuggerCommonSettingsId;
    CALLGRIND_STOP_INSTRUMENTATION;
    CALLGRIND_DUMP_STATS;
#endif
}

void DebuggerUnitTests::testFunctionCallTargets_data()
{
    QTest::addColumn<QByteArray>("code");
    QTest::addColumn<QStringList>("targets");

    QTest::newRow("nested") << QByteArray("foo(bar(), baz(42));")
                            << QStringList{"foo", "bar", "baz"};
    QTest::newRow("members") << QByteArray("item.run(p->next()->size());")
                             << QStringList{"Item::run", "Item::next", "Item::size"};
    QTest::newRow("qualified") << QByteArray("int x = ns::Cls::make(1) + ::g();")
                               << QStringList{"ns::Cls::make", "g"};
    QTest::newRow("keywords") << QByteArray("if (sizeof(int) == 4 && g()) return;")
                              << QStringList{"g"};
    QTest::newRow("literals") << QByteArray("baz(\"f(x)\"[0]); // g()") << QStringList{"baz"};
    QTest::newRow("repeated") << QByteArray("baz(baz(1));") << QStringList{"baz"};
    QTest::newRow("declaration") << QByteArray("Item copy(item);") << QStringList();
    QTest::newRow("macro argument") << QByteArray("CHECK(g());") << QStringList{"g"};
    QTest::newRow("macro body") << QByteArray("LOG();") << QStringList();
    QTest::newRow("ternary") << QByteArray("int y = g() ? bar() : baz(1);")
                             << QStringList{"g", "bar", "baz"};
    QTest::newRow("variables") << QByteArray("this->member(); callback(); helper();")
                               << QStringList{"S::member", "helper"};
    QTest::newRow("template") << QByteArray("convert<int>(1);") << QStringList{"convert"};
    QTest::newRow("continuation") << QByteArray("foo(1,\n    bar());") << QStringList{"bar"};
    QTest::newRow("comment") << QByteArray("// foo(1, 2)") << QStringList();
    QTest::newRow("virtual") << QByteArray("base->paint(); derived->draw(); base->size();")
                             << QStringList{"paint*", "draw*", "Base::size"};
    QTest::newRow("implicit override") << QByteArray("derived->paint();")
                                       << QStringList{"paint*"};
    QTest::newRow("anonymous namespace") << QByteArray("local();") << QStringList{"local?"};
    QTest::newRow("explicitly qualified") << QByteArray("derived->Base::draw();")
                                          << QStringList{"Base::draw"};
}

void DebuggerUnitTests::testSkipKnownFrames_data()
{
    QTest::addColumn<QString>("function");
    QTest::addColumn<QString>("file");
    QTest::addColumn<QString>("action");

    const QString qt = "/qt/qtbase/src/corelib/";
    const QString bits = "/usr/include/c++/15/bits/";

    // The frames a step into "emit sender.fired(21)" passes on its way to the slot.
    QTest::newRow("signal") << "Sender::fired" << "/src/main.moc" << "in";
    QTest::newRow("activate") << "QMetaObject::activate" << qt + "kernel/qobject.cpp" << "in";
    QTest::newRow("slot object guard")
        << "std::unique_ptr<QtPrivate::QSlotObjectBase>::unique_ptr" << bits + "unique_ptr.h"
        << "out";
    QTest::newRow("doActivate") << "doActivate<false>" << qt + "kernel/qobject.cpp" << "in";
    QTest::newRow("queued_activate") << "queued_activate" << qt + "kernel/qobject.cpp" << "out";
    QTest::newRow("set parent") << "QObject::setParent" << qt + "kernel/qobject.cpp" << "out";
    QTest::newRow("make_unique") << "std::make_unique<Foo, int>" << bits + "unique_ptr.h" << "stop";
    QTest::newRow("unique_ptr destructor")
        << "std::unique_ptr<Foo, std::default_delete<Foo>>::~unique_ptr" << bits + "unique_ptr.h"
        << "stop";
    QTest::newRow("slot object storage")
        << "QtPrivate::detail::StorageByValue<void (Receiver::*)(int), void>::object"
        << qt + "tools/qfunctionaltools_impl.h" << "out";
    QTest::newRow("functor call") << "QtPrivate::FunctorCall<>::call"
                                  << qt + "kernel/qobjectdefs_impl.h" << "in";
    QTest::newRow("invoke") << "std::__invoke" << bits + "invoke.h" << "in";
    QTest::newRow("algorithm") << "std::for_each" << bits + "stl_algo.h" << "stop";
    QTest::newRow("algorithm callback")
        << "__gnu_cxx::__ops::_Iter_comp_iter<>::operator()" << bits + "predefined_ops.h"
        << "stop";
    QTest::newRow("slot") << "Receiver::onFired" << "/src/main.cpp" << "stop";
}

void DebuggerUnitTests::testSkipKnownFrames()
{
    QFETCH(QString, function);
    QFETCH(QString, file);
    QFETCH(QString, action);

    // Same order as the engines: leaving wins over stepping further in.
    const QString actual = isLeavableFunction(function, file)    ? QString("out")
                           : isSkippableFunction(function, file) ? QString("in")
                                                                 : QString("stop");
    QCOMPARE(actual, action);
}

void DebuggerUnitTests::testFunctionCallTargets()
{
    QFETCH(QByteArray, code);
    QFETCH(QStringList, targets);

    QByteArray source =
        "#define CHECK(x) if (!(x)) return\n"
        "#define LOG() helper()\n"
        "namespace ns { struct Cls { static int make(int); }; }\n"
        "int g();\n"
        "int foo(int, int);\n"
        "int bar();\n"
        "int baz(int);\n"
        "void helper();\n"
        "namespace { int local(); }\n"
        "template <typename T> T convert(int);\n"
        "struct Item { int run(int); Item *next(); int size() const; };\n"
        "struct S { void member(); void work(); };\n"
        "struct Base { virtual void paint() = 0; virtual void draw(); int size(); };\n"
        "struct Derived : Base { void draw() override; void paint(); };\n"
        "void S::work()\n"
        "{\n"
        "    Item item;\n"
        "    Item *p = &item;\n"
        "    Base *base = nullptr;\n"
        "    Derived *derived = nullptr;\n"
        "    auto callback = [] {};\n"
        "    int member = 0;\n"
        "    @\n"
        "}\n";
    const int line = source.left(source.indexOf('@')).count('\n') + 1 + code.count('\n');
    source.replace("@", code);

    const FilePath filePath = FilePath::fromString("/nonexistent/targets.cpp");
    // A trailing '*' in the expected names marks a target that matches any class,
    // a trailing '?' one that is not virtual but whose name is not complete.
    const QStringList actual = Utils::transform(
        functionCallTargets(CPlusPlus::Snapshot(), filePath, source, line),
        [](const RunToTarget &target) {
            return target.anyClass ? target.function + '*'
                   : target.exact  ? target.function
                                   : target.function + '?';
        });
    QCOMPARE(actual, targets);
}

void DebuggerUnitTests::testDebuggerMatching_data()
{
    QTest::addColumn<QStringList>("debugger");
    QTest::addColumn<QString>("target");
    QTest::addColumn<int>("result");

    QTest::newRow("Invalid data")
            << QStringList()
            << QString()
            << int(DebuggerItem::DoesNotMatch);
    QTest::newRow("Invalid debugger")
            << QStringList()
            << QString::fromLatin1("x86-linux-generic-elf-32bit")
            << int(DebuggerItem::DoesNotMatch);
    QTest::newRow("Invalid target")
            << QStringList("x86-linux-generic-elf-32bit")
            << QString()
            << int(DebuggerItem::DoesNotMatch);

    QTest::newRow("Fuzzy match 1")
            << QStringList("unknown-unknown-unknown-unknown-0bit")
            << QString::fromLatin1("x86-linux-generic-elf-32bit")
            << int(DebuggerItem::MatchesWell); // Is this the expected behavior?
    QTest::newRow("Fuzzy match 2")
            << QStringList("unknown-unknown-unknown-unknown-0bit")
            << QString::fromLatin1("arm-windows-msys-pe-64bit")
            << int(DebuggerItem::MatchesWell); // Is this the expected behavior?

    QTest::newRow("Architecture mismatch")
            << QStringList("x86-linux-generic-elf-32bit")
            << QString::fromLatin1("arm-linux-generic-elf-32bit")
            << int(DebuggerItem::DoesNotMatch);
    QTest::newRow("OS mismatch")
            << QStringList("x86-linux-generic-elf-32bit")
            << QString::fromLatin1("x86-macosx-generic-elf-32bit")
            << int(DebuggerItem::DoesNotMatch);
    QTest::newRow("Format mismatch")
            << QStringList("x86-linux-generic-elf-32bit")
            << QString::fromLatin1("x86-linux-generic-pe-32bit")
            << int(DebuggerItem::DoesNotMatch);

    QTest::newRow("Linux perfect match")
            << QStringList("x86-linux-generic-elf-32bit")
            << QString::fromLatin1("x86-linux-generic-elf-32bit")
            << int(DebuggerItem::MatchesWell);
    QTest::newRow("Linux match")
            << QStringList("x86-linux-generic-elf-64bit")
            << QString::fromLatin1("x86-linux-generic-elf-32bit")
            << int(DebuggerItem::MatchesSomewhat);

    QTest::newRow("Windows perfect match 1")
            << QStringList("x86-windows-msvc2013-pe-64bit")
            << QString::fromLatin1("x86-windows-msvc2013-pe-64bit")
            << int(DebuggerItem::MatchesWell);
    QTest::newRow("Windows perfect match 2")
            << QStringList("x86-windows-msvc2013-pe-64bit")
            << QString::fromLatin1("x86-windows-msvc2012-pe-64bit")
            << int(DebuggerItem::MatchesWell);
    QTest::newRow("Windows match 1")
            << QStringList("x86-windows-msvc2013-pe-64bit")
            << QString::fromLatin1("x86-windows-msvc2013-pe-32bit")
            << int(DebuggerItem::MatchesSomewhat);
    QTest::newRow("Windows match 2")
            << QStringList("x86-windows-msvc2013-pe-64bit")
            << QString::fromLatin1("x86-windows-msvc2012-pe-32bit")
            << int(DebuggerItem::MatchesSomewhat);
    QTest::newRow("Windows mismatch on word size")
            << QStringList("x86-windows-msvc2013-pe-32bit")
            << QString::fromLatin1("x86-windows-msvc2013-pe-64bit")
            << int(DebuggerItem::DoesNotMatch);
    QTest::newRow("Windows mismatch on osflavor 1")
            << QStringList("x86-windows-msvc2013-pe-32bit")
            << QString::fromLatin1("x86-windows-msys-pe-64bit")
            << int(DebuggerItem::DoesNotMatch);
    QTest::newRow("Windows mismatch on osflavor 2")
            << QStringList("x86-windows-msys-pe-32bit")
            << QString::fromLatin1("x86-windows-msvc2010-pe-64bit")
            << int(DebuggerItem::DoesNotMatch);
}

void DebuggerUnitTests::testRrLaunchLine()
{
    const QString head = "Launch gdb with\n  gdb '-l' '10000' '-ex' "
                         "'target extended-remote 127.0.0.1:50505'";

    // The executable is not quoted.
    auto line = parseRrLaunchLine(head + " /home/u/trace/app\n");
    QVERIFY(line);
    QCOMPARE(line->channel, "127.0.0.1:50505");
    QCOMPARE(line->executable, FilePath::fromUserInput("/home/u/trace/app"));

    line = parseRrLaunchLine(head + " '/home/u/trace/app'\n");
    QVERIFY(line);
    QCOMPARE(line->executable, FilePath::fromUserInput("/home/u/trace/app"));

    // The line must be complete before it counts.
    QVERIFY(!parseRrLaunchLine(head + " /home/u/tra"));
    QVERIFY(!parseRrLaunchLine(head + " /home/u/trace/app"));
    QVERIFY(!parseRrLaunchLine("Launch gdb with\n"));
}

void DebuggerUnitTests::testRrTraceRoot()
{
    Environment env;
    env.set("_RR_TRACE_DIR", "/tmp/rr-traces");
    env.set("XDG_DATA_HOME", "/tmp/rr-data");
    QCOMPARE(rrTraceRoot(env), FilePath::fromUserInput("/tmp/rr-traces"));

    QTemporaryDir home;
    QVERIFY(home.isValid());
    const FilePath homePath = FilePath::fromUserInput(home.path());
    QTemporaryDir dataHome;
    QVERIFY(dataHome.isValid());
    const FilePath xdg = FilePath::fromUserInput(dataHome.path()) / "rr";
    env.set("HOME", home.path());
    env.set("XDG_DATA_HOME", dataHome.path());
    env.unset("_RR_TRACE_DIR");

    // Without any rr directory the XDG one is the default.
    QCOMPARE(rrTraceRoot(env), xdg);

    // The legacy directory counts only while the XDG one does not exist.
    QVERIFY((homePath / ".rr").createDir());
    QCOMPARE(rrTraceRoot(env), homePath / ".rr");
    QVERIFY(xdg.createDir());
    QCOMPARE(rrTraceRoot(env), xdg);
}

void DebuggerUnitTests::testDebuggerMatching()
{
    QFETCH(QStringList, debugger);
    QFETCH(QString, target);
    QFETCH(int, result);

    auto expectedLevel = static_cast<DebuggerItem::MatchLevel>(result);

    Abis debuggerAbis;
    for (const QString &abi : std::as_const(debugger))
        debuggerAbis << Abi::fromString(abi);

    DebuggerItem item;
    item.setAbis(debuggerAbis);

    DebuggerItem::MatchLevel level = item.matchTarget(Abi::fromString(target));
    if (level == DebuggerItem::MatchesPerfectly)
        level = DebuggerItem::MatchesWell;

    QCOMPARE(expectedLevel, level);
}

static bool writeFakeGdb(const FilePath &gdb, const QByteArray &output,
                         const QDateTime &lastModified = {})
{
    if (!gdb.writeFileContents("#!/bin/sh\necho '" + output + "'\n"))
        return false;
    if (!gdb.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return false;
    if (!lastModified.isValid())
        return true;
    QFile gdbFile(gdb.path());
    return gdbFile.open(QIODevice::ReadWrite)
           && gdbFile.setFileTime(lastModified, QFileDevice::FileModificationTime);
}

// The flag is set by the last line the GDB and LLDB detection logs.
static ToolDetectionLogger finishedLogger(const std::shared_ptr<bool> &finished)
{
    return ToolDetectionLogger([finished](const QString &message) {
        if (message.contains("No new GDB or LLDB found."))
            *finished = true;
    });
}

void DebuggerUnitTests::testDeviceDetectionDoesNotBlock()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("The fake debugger is a shell script.");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath gdb = FilePath::fromString(dir.path()) / "gdb";
    QVERIFY(writeFakeGdb(gdb, "GNU gdb (GDB) 15.1"));

    const QScopeGuard cleanup([gdb] {
        while (const DebuggerItem item = DebuggerItemManager::findByCommand(gdb))
            DebuggerItemManager::deregisterDebugger(item.id());
    });

    const IDevice::Ptr device = DeviceManager::find(ProjectExplorer::Constants::DESKTOP_DEVICE_ID);
    QVERIFY(device);
    device->requestToolDetection({gdb.parentDir()}, {});
    QVERIFY(!DebuggerItemManager::findByCommand(gdb));

    QTRY_VERIFY(DebuggerItemManager::findByCommand(gdb));
    QCOMPARE(DebuggerItemManager::findByCommand(gdb).version(), "15.1.0");

    const QDateTime newer = QDateTime::currentDateTime().addSecs(60);
    QVERIFY(writeFakeGdb(gdb, "GNU gdb (GDB) 16.2", newer));
    device->requestToolDetection({gdb.parentDir()}, {});
    QTRY_COMPARE(DebuggerItemManager::findByCommand(gdb).version(), "16.2.0");

    // A binary with an unchanged modification time is not looked at again, so
    // the registered version stays. The last log line arrives after the item
    // would have been replaced.
    QVERIFY(writeFakeGdb(gdb, "GNU gdb (GDB) 17.0", newer));
    const auto finished = std::make_shared<bool>(false);
    device->requestToolDetection({gdb.parentDir()}, finishedLogger(finished));
    QTRY_VERIFY(*finished);
    QCOMPARE(DebuggerItemManager::findByCommand(gdb).version(), "16.2.0");
}

void DebuggerUnitTests::testDeviceDetectionFailedExtraction()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("The fake debugger is a shell script.");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath gdb = FilePath::fromString(dir.path()) / "gdb";
    QVERIFY(writeFakeGdb(gdb, "GNU gdb (GDB) 12.1"));

    const QScopeGuard cleanup([gdb] {
        while (const DebuggerItem item = DebuggerItemManager::findByCommand(gdb))
            DebuggerItemManager::deregisterDebugger(item.id());
    });

    const IDevice::Ptr device = DeviceManager::find(ProjectExplorer::Constants::DESKTOP_DEVICE_ID);
    QVERIFY(device);
    device->requestToolDetection({gdb.parentDir()}, {});
    QTRY_VERIFY(DebuggerItemManager::findByCommand(gdb));
    QCOMPARE(DebuggerItemManager::findByCommand(gdb).engineType(), GdbEngineType);

    // A known binary that changed and no longer identifies itself stays, without an engine.
    QVERIFY(writeFakeGdb(gdb, "not a debugger", QDateTime::currentDateTime().addSecs(60)));
    const auto finished = std::make_shared<bool>(false);
    device->requestToolDetection({gdb.parentDir()}, finishedLogger(finished));
    QTRY_VERIFY(*finished);
    const DebuggerItem item = DebuggerItemManager::findByCommand(gdb);
    QVERIFY(item);
    QCOMPARE(item.engineType(), NoEngineType);
}

void DebuggerUnitTests::testDeviceDetectionKnownItemRemoved()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("The fake debugger is a shell script.");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath gdb = FilePath::fromString(dir.path()) / "gdb";
    QVERIFY(writeFakeGdb(gdb, "GNU gdb (GDB) 12.1"));

    const QScopeGuard cleanup([gdb] {
        while (const DebuggerItem item = DebuggerItemManager::findByCommand(gdb))
            DebuggerItemManager::deregisterDebugger(item.id());
    });

    const IDevice::Ptr device = DeviceManager::find(ProjectExplorer::Constants::DESKTOP_DEVICE_ID);
    QVERIFY(device);
    device->requestToolDetection({gdb.parentDir()}, {});
    QTRY_VERIFY(DebuggerItemManager::findByCommand(gdb));

    // The scan takes the item as known and up to date, so it has nothing to add
    // once the item is gone.
    const auto finished = std::make_shared<bool>(false);
    device->requestToolDetection({gdb.parentDir()}, finishedLogger(finished));
    DebuggerItemManager::deregisterDebugger(DebuggerItemManager::findByCommand(gdb).id());
    QTRY_VERIFY(*finished);
    QVERIFY(!DebuggerItemManager::findByCommand(gdb));
}

void DebuggerUnitTests::testDeviceDetectionDapForLinkedGdb()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("The fake debugger is a shell script.");
    if (!nativeDapDebuggersEnabled())
        QSKIP("Needs QTC_ENABLE_NATIVE_DAP_DEBUGGERS=1.");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath root = FilePath::fromString(dir.path());
    const FilePath gdb = root / "real/gdb";
    const FilePath link = root / "link/gdb";
    QVERIFY(gdb.parentDir().ensureWritableDir());
    QVERIFY(link.parentDir().ensureWritableDir());
    QVERIFY(writeFakeGdb(gdb, "GNU gdb (GDB) 15.1"));
    QVERIFY(QFile::link(gdb.path(), link.path()));

    const QScopeGuard cleanup([gdb, link] {
        for (const FilePath &command : {gdb, link}) {
            while (const DebuggerItem item = DebuggerItemManager::findByCommand(command))
                DebuggerItemManager::deregisterDebugger(item.id());
        }
    });

    DebuggerItem linked;
    linked.createId();
    linked.setCommand(link);
    linked.setEngineType(GdbEngineType);
    linked.setVersion("15.1.0");
    linked.setLastModified(gdb.lastModified());
    linked.setUnexpandedDisplayName("Linked GDB");
    DebuggerItemManager::registerDebugger(linked);

    const auto dapCount = [gdb, link] {
        return Utils::count(DebuggerItemManager::debuggers(),
                            [gdb, link](const DebuggerItem &item) {
            return item.engineType() == GdbDapEngineType
                   && (item.command() == gdb || item.command() == link);
        });
    };

    const IDevice::Ptr device = DeviceManager::find(ProjectExplorer::Constants::DESKTOP_DEVICE_ID);
    QVERIFY(device);
    device->requestToolDetection({gdb.parentDir()}, {});
    QTRY_COMPARE(dapCount(), 1);

    // The scan matches the found gdb to the item under the link again, and
    // must recognize the DAP item it added for it.
    const auto finished = std::make_shared<bool>(false);
    device->requestToolDetection({gdb.parentDir()}, finishedLogger(finished));
    QTRY_VERIFY(*finished);
    QCOMPARE(dapCount(), 1);
}

void DebuggerUnitTests::testRegisterValue_data()
{
    // Lowercase hex of the register value, no "0x"; its length defines the size.
    QTest::addColumn<QString>("hexValue");

    QTest::newRow("8bit") << "ab";
    QTest::newRow("32bit") << "89abcdef";
    QTest::newRow("64bit") << "0123456789abcdef";
    QTest::newRow("64bit-leading-zero") << "00000000deadbeef";
    QTest::newRow("128bit") << "fedcba98765432100123456789abcdef";
    QTest::newRow("128bit-high-only") << "ffffffffffffffff0000000000000000";
    // 256-bit (e.g. AVX YMM): used to show up as 0 because the upper half was dropped.
    QTest::newRow("256bit")
        << "99aabbccddeeff001122334455667788fedcba98765432100123456789abcdef";
    QTest::newRow("256bit-high-only")
        << "abcdef01234567899876543210fedcba00000000000000000000000000000000";
    QTest::newRow("256bit-all-f") << QString(64, 'f');
    // 512-bit (AVX-512 ZMM): used to be cut to its lower 256 bits.
    QTest::newRow("512bit")
        << "0f1e2d3c4b5a69788796a5b4c3d2e1f0" "112233445566778899aabbccddeeff00"
           "99aabbccddeeff001122334455667788" "fedcba98765432100123456789abcdef";
    QTest::newRow("512bit-high-only") << "deadbeef" + QString(120, '0');
    QTest::newRow("512bit-all-f") << QString(128, 'f');
}

void DebuggerUnitTests::testRegisterValue()
{
    QFETCH(QString, hexValue);
    const int size = int(hexValue.size()) / 2; // bytes

    RegisterValue value;
    value.fromString("0x" + hexValue, HexadecimalFormat);

    // Round-trips through the (up to 256-bit wide) representation. On the old
    // 128-bit-only implementation the upper half of a 256-bit value was lost.
    QCOMPARE(value.toString(IntegerRegister, size, HexadecimalFormat), hexValue);

    // Decimal formatting goes through the synthesized 128-bit division.
    RegisterValue twoPow64;
    twoPow64.fromString("0x10000000000000000", HexadecimalFormat);
    QCOMPARE(twoPow64.toString(IntegerRegister, 16, DecimalFormat).trimmed(),
             QString("18446744073709551616"));

    // What a debugger says instead of a value is not a value of zero.
    RegisterValue unavailable;
    unavailable.fromString("<unavailable>", HexadecimalFormat);
    QVERIFY(!unavailable.known);
    RegisterValue zero;
    zero.fromString("0x0", HexadecimalFormat);
    QVERIFY(zero.known);
    QVERIFY(!(unavailable == zero));
}

void DebuggerUnitTests::testWideRegisterValues()
{
    // A negative value carries through all four lanes.
    RegisterValue minusOne;
    minusOne.fromString("0x-1", HexadecimalFormat);
    QCOMPARE(minusOne.toString(IntegerRegister, 64, HexadecimalFormat), QString(128, 'f'));

    // Decimal input carries into the upper lanes too.
    RegisterValue twoPow256;
    twoPow256.fromString("115792089237316195423570985008687907853269984665640564039457584007913129639936",
                         DecimalFormat);
    QCOMPARE(twoPow256.toString(IntegerRegister, 64, HexadecimalFormat),
             QString(63, '0') + '1' + QString(64, '0'));
    QCOMPARE(twoPow256.subValue(16, 2).v.u128[0], Quint128(1));
    QCOMPARE(twoPow256.subValue(16, 3).v.u128[0], Quint128(0));

    // A 512-bit register is reported with all its bits, a wider one not at all.
    Register zmm;
    zmm.name = "zmm0";
    zmm.size = 64;
    zmm.value.fromString("0xdeadbeef" + QString(120, '0'), HexadecimalFormat);
    const QJsonObject wide = mcpRegisterToJson(zmm, true);
    QVERIFY(wide.value("available").toBool());
    QCOMPARE(wide.value("bit_width").toInt(), 512);
    QCOMPARE(wide.value("value").toString(), "0xdeadbeef" + QString(120, '0'));
    Register wider = zmm;
    wider.size = 128;
    const QJsonObject tooWide = mcpRegisterToJson(wider, true);
    QVERIFY(!tooWide.value("available").toBool());
    QVERIFY(!tooWide.contains("value"));
}

// What a run configuration stores is the name of the selection, and what it
// means is read back off the index of it, so the two lists have to line up.
void DebuggerUnitTests::testDebuggerLanguages_data()
{
    QTest::addColumn<QString>("stored");
    QTest::addColumn<bool>("cpp");
    QTest::addColumn<bool>("qml");
    QTest::addColumn<bool>("python");
    QTest::addColumn<bool>("java");

    QTest::newRow("Cpp") << "Cpp" << true << false << false << false;
    QTest::newRow("Qml") << "Qml" << false << true << false << false;
    QTest::newRow("CppAndQml") << "CppAndQml" << true << true << false << false;
    QTest::newRow("CppAndQmlCombined") << "CppAndQmlCombined" << true << true << false << false;
    QTest::newRow("Python") << "Python" << false << false << true << false;
    QTest::newRow("CppAndPython") << "CppAndPython" << true << false << true << false;
    QTest::newRow("QmlAndPython") << "QmlAndPython" << false << true << true << false;
    QTest::newRow("CppQmlAndPython") << "CppQmlAndPython" << true << true << true << false;
    QTest::newRow("Java") << "Java" << false << false << false << true;
    QTest::newRow("CppAndJava") << "CppAndJava" << true << false << false << true;
    QTest::newRow("QmlAndJava") << "QmlAndJava" << false << true << false << true;
    QTest::newRow("CppQmlAndJava") << "CppQmlAndJava" << true << true << false << true;
}

void DebuggerUnitTests::testDebuggerLanguages()
{
    QFETCH(QString, stored);
    QFETCH(bool, cpp);
    QFETCH(bool, qml);
    QFETCH(bool, python);
    QFETCH(bool, java);

    // The build configuration is only read where the selection is automatic,
    // which is none of the rows above.
    DebuggerRunConfigurationAspect aspect(nullptr);
    Store map;
    map.insert("RunConfiguration.DebuggerLanguages", stored);
    aspect.fromMap(map);

    QCOMPARE(aspect.isAutomatic(), false);
    QCOMPARE(aspect.useCppDebugger(), cpp);
    QCOMPARE(aspect.useQmlDebugger(), qml);
    QCOMPARE(aspect.usePythonDebugger(), python);
    QCOMPARE(aspect.useJavaDebugger(), java);
    // The one selection that puts both languages on a single engine.
    QCOMPARE(aspect.useCombinedEngine(), stored == "CppAndQmlCombined");
}

void DebuggerUnitTests::testInferiorStartData()
{
    // Attaching to a local process: the pid, not the run data, is what starts it.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToLocalProcess);
        rp.setInferiorExecutable("/usr/bin/tst_inferior");
        rp.setAttachPid(ProcessHandle(4711));

        const InferiorStartData data = inferiorStartData(rp);
        const auto *attachData = std::get_if<AttachToProcessData>(&data);
        QVERIFY(attachData);
        QCOMPARE(attachData->pid.pid(), 4711);
    }

    // A core file has no symbols of its own; the binary provides them.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToCore);
        rp.setCoreFilePath("/tmp/core.4711");
        rp.setInferiorExecutable("/usr/bin/tst_inferior");

        const InferiorStartData data = inferiorStartData(rp);
        const auto *coreData = std::get_if<AttachToCoreData>(&data);
        QVERIFY(coreData);
        QCOMPARE(coreData->coreFile, FilePath("/tmp/core.4711"));
        QCOMPARE(coreData->executable, FilePath("/usr/bin/tst_inferior"));
    }

    // The channel is passed to "target remote", which does not take the URL
    // form the debug channel is handed over as, nor a bare IPv6 host.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToRemoteServer);
        rp.setRemoteChannel("tcp://192.168.1.1:1234");
        rp.setSymbolFile("/usr/bin/tst_inferior");

        const InferiorStartData data = inferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->channel, QString("tcp:192.168.1.1:1234"));
        QCOMPARE(remoteData->symbolFile, FilePath("/usr/bin/tst_inferior"));
        QVERIFY(!remoteData->attachPid.isValid());
        QVERIFY(remoteData->remoteExecutable.isEmpty());
    }
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToRemoteServer);
        rp.setRemoteChannel("fe80::1:1234");

        const InferiorStartData data = inferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->channel, QString("tcp:[fe80::1]:1234"));
    }
    // A pipe channel, as vgdb uses, must be left alone.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToRemoteServer);
        rp.setRemoteChannel("| vgdb --pid=4711");

        const InferiorStartData data = inferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->channel, QString("| vgdb --pid=4711"));
    }

    // With "target extended-remote" gdb starts the inferior itself, so it
    // needs its path on the device - unless there is a pid to attach to.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToRemoteServer);
        rp.setRemoteChannel("192.168.1.1:1234");
        rp.setUseExtendedRemote(true);
        ProcessRunData inferior;
        inferior.command = CommandLine("/data/tst_inferior", {"abort", "x y"});
        inferior.environment.set("TST_MARKER", "1");
        rp.setInferior(inferior);

        const InferiorStartData data = inferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->remoteExecutable, FilePath("/data/tst_inferior"));
        QCOMPARE(remoteData->remoteArguments, inferior.command.arguments());
        QCOMPARE(remoteData->remoteEnvironment.value("TST_MARKER"), QString("1"));
    }
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToRemoteServer);
        rp.setRemoteChannel("192.168.1.1:1234");
        rp.setUseExtendedRemote(true);
        rp.setInferiorExecutable("/data/tst_inferior");
        rp.setAttachPid(ProcessHandle(4711));

        const InferiorStartData data = inferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->attachPid.pid(), 4711);
        QVERIFY(remoteData->remoteExecutable.isEmpty());
    }
}

void DebuggerUnitTests::testEnvironmentForUnknownDevice()
{
    const auto userChanges = [](const EnvironmentItems &items) {
        EnvironmentChanges changes;
        changes.setItemsFromUser(items);
        return changes;
    };
    const auto merged = [](const Environment &kitEnv, const EnvironmentChanges &changes) {
        Environment env = kitEnv;
        changes.modifyEnvironment(env, nullptr);
        return env;
    };

    // Prepends and appends of the kit would apply to an empty value: dropped.
    // Plain sets and unsets stay.
    {
        Environment kitEnv(OsTypeLinux);
        kitEnv.prependOrSet("PATH", "/opt/kit/bin");
        kitEnv.appendOrSet("LD_LIBRARY_PATH", "/opt/kit/lib");
        kitEnv.set("KIT_VAR", "1");
        kitEnv.unset("KIT_UNSET");
        QVERIFY(!kitEnv.isComplete());

        const EnvironmentChanges changes
            = userChanges({{"USER_VAR", "2", EnvironmentItem::SetEnabled}});
        const Result<Environment> env = environmentForUnknownDevice(
            merged(kitEnv, changes), changes, nullptr, OsTypeLinux, "dev");
        QVERIFY(env);
        const EnvironmentItems items = env->changeItems();
        QCOMPARE(items.size(), 3);
        QVERIFY(items.contains({"KIT_VAR", "1", EnvironmentItem::SetEnabled}));
        QVERIFY(items.contains({"USER_VAR", "2", EnvironmentItem::SetEnabled}));

        // The engines send the difference to an empty environment, which keeps an unset
        // only as a disabled entry.
        const EnvironmentItems sent = Environment(OsTypeLinux).diff(*env);
        QVERIFY(sent.contains({"KIT_UNSET", "", EnvironmentItem::SetDisabled}));
    }

    // The same holds for an unset by the user.
    {
        Environment kitEnv(OsTypeLinux);
        kitEnv.set("KIT_VAR", "1");

        const EnvironmentChanges changes = userChanges({{"FOO", "", EnvironmentItem::Unset}});
        const Result<Environment> env = environmentForUnknownDevice(
            merged(kitEnv, changes), changes, nullptr, OsTypeLinux, "dev");
        QVERIFY(env);
        const EnvironmentItems sent = Environment(OsTypeLinux).diff(*env);
        QVERIFY(sent.contains({"FOO", "", EnvironmentItem::SetDisabled}));
    }

    // A reference of the kit to a device variable cannot be resolved: dropped.
    {
        Environment kitEnv(OsTypeLinux);
        kitEnv.modify({{"PATH", "/opt/bin:${PATH}", EnvironmentItem::SetEnabled}});

        const EnvironmentChanges changes;
        const Result<Environment> env = environmentForUnknownDevice(
            merged(kitEnv, changes), changes, nullptr, OsTypeLinux, "dev");
        QVERIFY(env);
        QVERIFY(env->changeItems().isEmpty());
    }

    // A prepend of the user cannot be resolved.
    {
        Environment kitEnv(OsTypeLinux);
        kitEnv.set("KIT_VAR", "1");

        const EnvironmentChanges changes
            = userChanges({{"PATH", "/usr/bin", EnvironmentItem::Prepend}});
        const Result<Environment> env = environmentForUnknownDevice(
            merged(kitEnv, changes), changes, nullptr, OsTypeLinux, "dev");
        QVERIFY(!env);
        QVERIFY(env.error().contains("PATH"));
    }

    // So is a reference to another variable.
    {
        Environment kitEnv(OsTypeLinux);
        kitEnv.set("KIT_VAR", "1");

        const EnvironmentChanges changes
            = userChanges({{"FOO", "${BAR}/lib", EnvironmentItem::SetEnabled}});
        const Result<Environment> env = environmentForUnknownDevice(
            merged(kitEnv, changes), changes, nullptr, OsTypeLinux, "dev");
        QVERIFY(!env);
        QVERIFY(env.error().contains("FOO"));
    }
}

void DebuggerUnitTests::testLldbInferiorStartData()
{
    ProcessRunData inferior;
    inferior.command = CommandLine("/data/tst_inferior", {"abort", "x y"});
    inferior.environment.set("TST_MARKER", "1");

    // On remote-linux lldb launches the inferior itself.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(StartRemoteProcess);
        rp.setLldbPlatform("remote-linux");
        rp.setInferior(inferior);

        const InferiorStartData data = lldbInferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->remoteExecutable, FilePath("/data/tst_inferior"));
        QCOMPARE(remoteData->remoteArguments, inferior.command.arguments());
        QCOMPARE(remoteData->remoteEnvironment.value("TST_MARKER"), QString("1"));
    }
    // Elsewhere the inferior is not lldb's to launch.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(StartRemoteProcess);
        rp.setLldbPlatform("remote-ohos");
        rp.setInferior(inferior);

        const InferiorStartData data = lldbInferiorStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data);
        QVERIFY(remoteData);
        QVERIFY(remoteData->remoteExecutable.isEmpty());
        QVERIFY(remoteData->remoteArguments.isEmpty());
    }
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToIosDevice);
        rp.setInferior(inferior);
        rp.setAttachPid(ProcessHandle(4711));

        const InferiorStartData data = lldbInferiorStartData(rp);
        const auto *attachData = std::get_if<AttachToProcessData>(&data);
        QVERIFY(attachData);
        QCOMPARE(attachData->pid.pid(), 4711);
    }
}

void DebuggerUnitTests::testDebugInfoDEnvironment_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("timeout");
    QTest::addColumn<QString>("inheritedTimeout");
    QTest::addColumn<QString>("expectedUrls");
    QTest::addColumn<QString>("expectedTimeout");

    const QString inherited = "https://inherited.invalid/";
    const QString none; // Null means unset.
    QTest::newRow("disabled") << int(DebugInfoDDisabled) << 10 << none << none << none;
    QTest::newRow("from environment")
        << int(DebugInfoDFromEnvironment) << 10 << none << inherited << QString("10");
    QTest::newRow("custom") << int(DebugInfoDCustom) << 10 << none
                            << QString("https://custom.invalid/") << QString("10");
    QTest::newRow("user timeout wins")
        << int(DebugInfoDFromEnvironment) << 10 << QString("3") << inherited << QString("3");
    QTest::newRow("no timeout")
        << int(DebugInfoDFromEnvironment) << 0 << none << inherited << none;
}

void DebuggerUnitTests::testDebugInfoDEnvironment()
{
    QFETCH(int, mode);
    QFETCH(int, timeout);
    QFETCH(QString, inheritedTimeout);
    QFETCH(QString, expectedUrls);
    QFETCH(QString, expectedTimeout);

    DebuggerSettings &s = settings();
    const int oldMode = s.debugInfoDMode();
    const QString oldUrls = s.debugInfoDUrls();
    const qint64 oldTimeout = s.debugInfoDTimeout();
    const auto restore = qScopeGuard([&] {
        s.debugInfoDMode.setValue(oldMode);
        s.debugInfoDUrls.setValue(oldUrls);
        s.debugInfoDTimeout.setValue(oldTimeout);
    });
    s.debugInfoDMode.setValue(mode);
    s.debugInfoDUrls.setValue(" https://custom.invalid/ ");
    s.debugInfoDTimeout.setValue(timeout);

    Environment env;
    env.set("DEBUGINFOD_URLS", "https://inherited.invalid/");
    if (!inheritedTimeout.isNull())
        env.set("DEBUGINFOD_TIMEOUT", inheritedTimeout);
    setupDebugInfoDEnvironment(env);

    QCOMPARE(env.hasKey("DEBUGINFOD_URLS"), !expectedUrls.isNull());
    QCOMPARE(env.value("DEBUGINFOD_URLS"), expectedUrls);
    QCOMPARE(env.hasKey("DEBUGINFOD_TIMEOUT"), !expectedTimeout.isNull());
    QCOMPARE(env.value("DEBUGINFOD_TIMEOUT"), expectedTimeout);
}

void DebuggerUnitTests::testDebugInfoDMigration_data()
{
    QTest::addColumn<QVariant>("oldValue");
    QTest::addColumn<int>("expectedMode");

    QTest::newRow("enabled") << QVariant(0) << int(DebugInfoDFromEnvironment);
    QTest::newRow("disabled") << QVariant(1) << int(DebugInfoDDisabled);
    QTest::newRow("not stored") << QVariant() << int(DebugInfoDDisabled);
}

void DebuggerUnitTests::testDebugInfoDMigration()
{
    QFETCH(QVariant, oldValue);
    QFETCH(int, expectedMode);

    QCOMPARE(debugInfoDModeFromOldSetting(oldValue), expectedMode);
}

void DebuggerUnitTests::testCdbImplStartData()
{
    // A local cdb takes the extension shipping next to Qt Creator.
    {
        DebuggerRunParameters rp;
        rp.setInferiorExecutable("C:/build/tst_inferior.exe");

        const CdbImplStartData data = cdbImplStartData(rp);
        QCOMPARE(data.extensionFileName, QString("qtcreatorcdbext.dll"));
        QVERIFY(data.extensionDir.fileName().startsWith("qtcreatorcdbext"));
    }

    // A cdb on a device takes the one on the device, from the subdirectory matching
    // its architecture. Nothing of the cdb binary is readable here, so the default
    // 64 bit Intel applies.
    {
        DebuggerRunParameters rp;
        rp.setDebugger({CommandLine(FilePath::fromParts(u"ssh", u"somehost", u"C:/dbg/cdb.exe"))});
        rp.setInferiorExecutable("C:/build/tst_inferior.exe");
        rp.setCdbExtensionPath(FilePath::fromParts(u"ssh", u"somehost", u"C:/qtc/ext"));

        const CdbImplStartData data = cdbImplStartData(rp);
        QCOMPARE(data.extensionFileName, QString("qtcreatorcdbext.dll"));
        QCOMPARE(data.extensionDir,
                 FilePath::fromParts(u"ssh", u"somehost", u"C:/qtc/ext/qtcreatorcdbext64"));
    }

    // Without a configured extension path there is nothing to load on the device.
    {
        DebuggerRunParameters rp;
        rp.setDebugger({CommandLine(FilePath::fromParts(u"ssh", u"somehost", u"C:/dbg/cdb.exe"))});
        rp.setInferiorExecutable("C:/build/tst_inferior.exe");

        QVERIFY(cdbImplStartData(rp).extensionFileName.isEmpty());
    }

    // Running in a terminal, the stub has already created the program, suspended,
    // so there is only something to attach to.
    {
        DebuggerRunParameters rp;
        rp.setInferiorExecutable("C:/build/tst_inferior.exe");
        rp.setUseTerminal(true);
        rp.setApplicationPid(4711);
        rp.setApplicationMainThreadId(4712);

        const CdbImplStartData data = cdbImplStartData(rp);
        const auto *stubData = std::get_if<AttachToTerminalStubData>(&data.inferiorStartData);
        QVERIFY(stubData);
        QCOMPARE(stubData->pid.pid(), 4711);
        QCOMPARE(stubData->mainThreadId, 4712);
        QCOMPARE(stubData->executable, FilePath("C:/build/tst_inferior.exe"));
    }

    // cdb speaks its own "-remote" syntax, so the channel is passed on unchanged.
    {
        DebuggerRunParameters rp;
        rp.setStartMode(AttachToRemoteServer);
        rp.setRemoteChannel("tcp:port=1234,server=192.168.1.1");
        rp.setSymbolFile("C:/build/tst_inferior.exe");
        rp.setAttachPid(ProcessHandle(4711));

        const CdbImplStartData data = cdbImplStartData(rp);
        const auto *remoteData = std::get_if<AttachToRemoteServerData>(&data.inferiorStartData);
        QVERIFY(remoteData);
        QCOMPARE(remoteData->channel, QString("tcp:port=1234,server=192.168.1.1"));
        QCOMPARE(remoteData->symbolFile, FilePath("C:/build/tst_inferior.exe"));
        QCOMPARE(remoteData->attachPid.pid(), 4711);
    }
}

void DebuggerUnitTests::testCdbImplCommandLine()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const FilePath root = FilePath::fromString(tmpDir.path());
    const FilePath extensionDir = root / "qtcreatorcdbext64";
    QVERIFY(extensionDir.ensureWritableDir());
    const FilePath extension = extensionDir / "qtcreatorcdbext.dll";
    QVERIFY(extension.writeFileContents("MZ"));
    const FilePath inferiorDir = root / "build";
    QVERIFY(inferiorDir.ensureWritableDir());

    CdbImplStartData startData;
    startData.debuggerRunData.command = CommandLine(root / "cdb.exe");
    startData.extensionDir = extensionDir;
    startData.extensionFileName = extension.fileName();
    ProcessRunData inferior;
    inferior.command = CommandLine(inferiorDir / "tst_inferior.exe");
    inferior.workingDirectory = inferiorDir;
    startData.inferiorStartData = inferior;

    const QString idleCommand(".idle_cmd !qtcreatorcdbext.idle");

    // A local cdb finds the extension by name, through _NT_DEBUGGER_EXTENSION_PATH.
    {
        CdbImpl cdb(startData);
        QVERIFY(cdb.setupProcess());
        const QStringList args = cdb.m_cdbProc.commandLine().splitArguments();
        QVERIFY(args.contains("-aqtcreatorcdbext.dll"));
        QVERIFY(!args.contains("-cf"));
        QCOMPARE(args.value(args.indexOf("-c") + 1), idleCommand);
        QVERIFY(cdb.m_initScriptFile.isEmpty());
    }

    // A cdb on a device is started by a batch file that sets the environment, and the
    // extension is loaded by its absolute path, from a startup script. Without a TEMP
    // on the device, both are staged next to the inferior.
    {
        CdbImplStartData deviceData = startData;
        const FilePath cdbExecutable = FilePath::fromParts(u"ssh", u"somehost", u"C:/dbg/cdb.exe");
        deviceData.debuggerRunData.command = CommandLine(cdbExecutable);

        CdbImpl cdb(deviceData);
        QVERIFY(cdb.setupProcess());
        const CommandLine cmd = cdb.m_cdbProc.commandLine();
        QCOMPARE(cmd.executable(), cdbExecutable.withNewPath("cmd.exe"));
        QCOMPARE(cmd.arguments(),
                 "/d /v:off /c \"" + cdb.m_environmentScriptFile.nativePath() + '"');
        QCOMPARE(cdb.m_environmentScriptFile.parentDir(), inferiorDir);
        const QByteArray environmentScript
            = cdb.m_environmentScriptFile.fileContents().value_or(QByteArray());
        QVERIFY(environmentScript.contains("set QT_LOGGING_TO_CONSOLE=0\r\n"));
        const QString cdLine = "cd /d \"" + inferiorDir.nativePath() + "\"\r\n";
        QVERIFY(environmentScript.contains(cdLine.toUtf8()));

        const QList<QByteArray> scriptLines = environmentScript.split('\n');
        const auto cdbLine = std::find_if(scriptLines.cbegin(), scriptLines.cend(),
                                          [](const QByteArray &line) {
                                              return line.startsWith("set QTC_CDB=");
                                          });
        QVERIFY(cdbLine != scriptLines.cend());
        QString launch = QString::fromUtf8(cdbLine->mid(12).chopped(1)).replace("%%", "%");
        launch.replace(QRegularExpression("\\^(.)"), "\\1");
        const QString exePart = '"' + cdbExecutable.nativePath() + "\" ";
        QVERIFY(launch.startsWith(exePart));
        const QStringList args = CommandLine(cdbExecutable, launch.mid(exePart.size()),
                                             CommandLine::Raw).splitArguments();
        QVERIFY(!args.contains("-aqtcreatorcdbext.dll"));
        QVERIFY(!args.contains("-c"));
        const int scriptIndex = args.indexOf("-cf") + 1;
        QVERIFY(scriptIndex > 0);
        QCOMPARE(args.at(scriptIndex), cdb.m_initScriptFile.nativePath());
        QCOMPARE(cdb.m_initScriptFile.parentDir(), inferiorDir);
        const QByteArray script = cdb.m_initScriptFile.fileContents().value_or(QByteArray());
        QCOMPARE(QString::fromLocal8Bit(script),
                 ".load " + extension.nativePath() + '\n' + idleCommand + '\n');

        // A reset restart reuses the command line, so the scripts stay until the
        // session really ends. A local stand-in for cdb ends right away, and the
        // restarted one ends before it ever came up.
        const FilePath environmentScriptFile = cdb.m_environmentScriptFile;
        const FilePath initScriptFile = cdb.m_initScriptFile;
        cdb.m_cdbProc.setCommand(HostOsInfo::isWindowsHost()
                                     ? CommandLine{"cmd.exe", {"/c", "exit"}}
                                     : CommandLine{"true"});
        cdb.m_isResetRestart = true;
        cdb.m_initialSessionIdleHandled = true;
        int doneCount = 0;
        bool scriptsKept = false;
        QObject::connect(&cdb.m_cdbProc, &Process::done, &cdb, [&] {
            if (++doneCount == 1)
                scriptsKept = environmentScriptFile.exists() && initScriptFile.exists();
        });
        cdb.m_cdbProc.start();
        QTRY_COMPARE(doneCount, 2);
        QVERIFY(scriptsKept);
        QVERIFY(!environmentScriptFile.exists());
        QVERIFY(!initScriptFile.exists());

        // An engine destroyed while cdb runs never sees it end, and removes the scripts
        // itself.
        FilePath stagedByImpl[2];
        {
            CdbImpl tornDown(deviceData);
            QVERIFY(tornDown.setupProcess());
            stagedByImpl[0] = tornDown.m_environmentScriptFile;
            stagedByImpl[1] = tornDown.m_initScriptFile;
            QVERIFY(stagedByImpl[0].exists() && stagedByImpl[1].exists());
        }
        QVERIFY(!stagedByImpl[0].exists());
        QVERIFY(!stagedByImpl[1].exists());
    }

    // Attaching to a remote server: "-remote" has to come first, the session loads
    // the extension itself once it stands, and the symbols come from the local copy
    // of the binary running on the target.
    {
        CdbImplStartData remoteData = startData;
        remoteData.inferiorStartData = AttachToRemoteServerData{
            "tcp:port=1234,server=192.168.1.1", inferiorDir / "tst_inferior.exe", {}, {}};

        CdbImpl cdb(remoteData);
        QVERIFY(cdb.setupProcess());
        const QStringList args = cdb.m_cdbProc.commandLine().splitArguments();
        QCOMPARE(args.value(0), QString("-remote"));
        QCOMPARE(args.value(1), QString("tcp:port=1234,server=192.168.1.1"));
        QVERIFY(!args.contains("-aqtcreatorcdbext.dll"));
        QVERIFY(!args.contains("-cf"));
        const QStringList symbolPaths = args.value(args.indexOf("-y") + 1).split(';');
        QVERIFY(symbolPaths.contains(inferiorDir.nativePath()));
    }

    // Attaching to what the stub suspended: "-pr" lets it run, "-pb" keeps cdb from
    // breaking into it, and the console the stub opened is the one it keeps.
    {
        CdbImplStartData stubData = startData;
        stubData.useTerminal = true;
        stubData.inferiorStartData
            = AttachToTerminalStubData{ProcessHandle(4711), 4712, inferiorDir / "tst_inferior.exe"};

        CdbImpl cdb(stubData);
        QVERIFY(cdb.setupData().startModes.testFlag(DebuggerStartModeFlag::AttachToTerminalStub));
        QVERIFY(cdb.setupProcess());
        const QStringList args = cdb.m_cdbProc.commandLine().splitArguments();
        QCOMPARE(args.value(args.indexOf("-p") + 1), QString("4711"));
        QVERIFY(args.contains("-pr"));
        QVERIFY(args.contains("-pb"));
        QVERIFY(!args.contains("-2"));
        const QStringList symbolPaths = args.value(args.indexOf("-y") + 1).split(';');
        QVERIFY(symbolPaths.contains(inferiorDir.nativePath()));
    }
}

void DebuggerUnitTests::testCdbImplArtificialThreadStop()
{
    const auto stopData = [](const QString &contents) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString('{' + contents + '}', decoder);
        return data;
    };

    // An interrupt request: the break runs in a thread Windows created for it.
    QVERIFY(stoppedInArtificialThread(stopData(
        R"(reason="exception",exceptionCode="2147483651",)"
        R"(exceptionFunction="ntdll!DbgBreakPoint")")));

    // Ctrl-C in the console the program runs in, same mechanism.
    QVERIFY(stoppedInArtificialThread(stopData(
        R"(reason="exception",exceptionCode="1073807365",)"
        R"(exceptionFunction="kernel32!CtrlRoutine")")));

    // A breakpoint the user set is in the user's own thread.
    QVERIFY(!stoppedInArtificialThread(stopData(R"(reason="breakpoint")")));

    // So is a crash, even though that too arrives as an exception.
    QVERIFY(!stoppedInArtificialThread(stopData(
        R"(reason="exception",exceptionCode="3221225477",)"
        R"(exceptionFunction="tst_inferior!crash")")));

    // A break the program hit by calling DebugBreak() itself is in its thread.
    QVERIFY(!stoppedInArtificialThread(stopData(
        R"(reason="exception",exceptionCode="2147483651",)"
        R"(exceptionFunction="tst_inferior!main")")));
}

void DebuggerUnitTests::testCdbImplStoppedByException()
{
    const auto stopData = [](const QString &contents) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString('{' + contents + '}', decoder);
        return data;
    };

    // An access violation is the program's own doing.
    const std::optional<QString> crash = stoppedByException(stopData(
        R"(reason="exception",threadId="4",exceptionCode="3221225477")"));
    QVERIFY(crash);
    QVERIFY2(crash->startsWith("Stopped in thread 4 by: "), qPrintable(*crash));

    // So is a C++ exception.
    QVERIFY(stoppedByException(stopData(
        R"(reason="exception",threadId="1",exceptionCode="3765269347")")));

    // Breaks the debugger caused are no news.
    QVERIFY(!stoppedByException(stopData(
        R"(reason="exception",threadId="1",exceptionCode="2147483651")")));
    QVERIFY(!stoppedByException(stopData(
        R"(reason="exception",threadId="1",exceptionCode="2147483652")")));
    QVERIFY(!stoppedByException(stopData(
        R"(reason="exception",threadId="1",exceptionCode="1073807365")")));

    // Neither are the ones that cdb passes on silently.
    QVERIFY(!stoppedByException(stopData(
        R"(reason="exception",threadId="1",exceptionCode="1080890248")")));
    QVERIFY(!stoppedByException(stopData(
        R"(reason="exception",threadId="1",exceptionCode="1073741855")")));

    QVERIFY(!stoppedByException(stopData(R"(reason="breakpoint",threadId="1")")));

    // The breaks the debugger caused are an interruption.
    QVERIFY(stoppedByBreakIn(stopData(
        R"(reason="exception",threadId="1",exceptionCode="2147483651")")));
    QVERIFY(stoppedByBreakIn(stopData(
        R"(reason="exception",threadId="1",exceptionCode="2147483652")")));
    QVERIFY(stoppedByBreakIn(stopData(
        R"(reason="exception",threadId="1",exceptionCode="1073807365")")));
    QVERIFY(!stoppedByBreakIn(stopData(
        R"(reason="exception",threadId="4",exceptionCode="3221225477")")));
    QVERIFY(!stoppedByBreakIn(stopData(
        R"(reason="exception",threadId="1",exceptionCode="1080890248")")));
    QVERIFY(!stoppedByBreakIn(stopData(R"(reason="breakpoint",threadId="1")")));
}

void DebuggerUnitTests::testCdbImplResolvedBreakpointUpdates()
{
    const auto reply = [](const QString &contents) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString('[' + contents + ']', decoder);
        return data;
    };
    const QList<QPair<QString, QString>> noMapping;
    const QHash<QString, QString> noConditions;

    // The module holding the breakpoint has been loaded, so cdb now knows where
    // it sits. That is what the view is missing.
    QSet<QString> wanted{"3"};
    GdbMi updates = resolvedBreakpointUpdates(
        reply(R"({number="0",id="3",deferred="false",enabled="true",)"
              R"(address="0x7ff61f3a1020",module="tst_inferior",)"
              R"(srcfile="C:/src/main.cpp",srcline="42"})"),
        &wanted, noMapping, noConditions);
    QCOMPARE(updates.childCount(), 1);
    QCOMPARE(updates.childAt(0)["number"].data(), QString("3"));
    QCOMPARE(updates.childAt(0)["addr"].data(), QString("0x7ff61f3a1020"));
    QCOMPARE(updates.childAt(0)["module"].data(), QString("tst_inferior"));
    QCOMPARE(updates.childAt(0)["line"].data(), QString("42"));
    QCOMPARE(updates.childAt(0)["enabled"].data(), QString("y"));
    // Answered, so there is nothing left to ask about at the next stop.
    QVERIFY(wanted.isEmpty());

    // Still deferred: the module is not loaded yet, ask again later.
    wanted = {"3"};
    updates = resolvedBreakpointUpdates(
        reply(R"({number="0",id="3",deferred="true",enabled="true"})"),
        &wanted, noMapping, noConditions);
    QCOMPARE(updates.childCount(), 0);
    QVERIFY(wanted.contains("3"));

    // A breakpoint that already has its location is not one we asked about.
    wanted = {"3"};
    updates = resolvedBreakpointUpdates(
        reply(R"({number="0",id="7",deferred="false",enabled="true",)"
              R"(address="0x7ff61f3a1020"})"),
        &wanted, noMapping, noConditions);
    QCOMPARE(updates.childCount(), 0);
    QVERIFY(wanted.contains("3"));

    // updateFromGdbOutput() takes the update for the whole state, so a condition
    // has to be repeated or it is lost.
    wanted = {"3"};
    updates = resolvedBreakpointUpdates(
        reply(R"({number="0",id="3",deferred="false",enabled="false",)"
              R"(address="0x7ff61f3a1020"})"),
        &wanted, noMapping, {{"3", "i == 5"}});
    QCOMPARE(updates.childCount(), 1);
    QCOMPARE(updates.childAt(0)["cond"].data(), QString("i == 5"));
    QCOMPARE(updates.childAt(0)["enabled"].data(), QString("n"));

    // What the pdb records is where the sources were when the inferior was built.
    wanted = {"3"};
    updates = resolvedBreakpointUpdates(
        reply(R"({number="0",id="3",deferred="false",enabled="true",)"
              R"(address="0x7ff61f3a1020",srcfile="C:/build/src/main.cpp",srcline="42"})"),
        &wanted, {{"C:/build", "C:/work"}}, noConditions);
    QCOMPARE(updates.childCount(), 1);
    QCOMPARE(updates.childAt(0)["file"].data(), QString("C:/work/src/main.cpp"));
}

void DebuggerUnitTests::testCdbImplBreakpointStopMessages()
{
    const auto at = [](int line, const QString &message, bool tracepoint) {
        BreakpointParameters params(BreakpointByFileAndLine);
        params.fileName = FilePath::fromUserInput("C:/src/main.cpp");
        params.textPosition.line = line;
        params.message = message;
        params.tracepoint = tracepoint;
        return params;
    };

    // A plain breakpoint with a message: the message is the user's to see, and
    // the session stays stopped.
    QHash<QString, BreakpointParameters> inserted{{"3", at(42, "reached the loop", false)}};
    BreakpointStopMessages messages = breakpointStopMessages(inserted, "3");
    QCOMPARE(messages.plainMessage, QString("reached the loop"));
    QVERIFY(messages.tracepointMessages.isEmpty());

    // One without a message logs nothing.
    inserted = {{"3", at(42, {}, false)}};
    messages = breakpointStopMessages(inserted, "3");
    QVERIFY(messages.plainMessage.isEmpty());
    QVERIFY(messages.tracepointMessages.isEmpty());

    // A tracepoint's message goes through the tracepoint path instead, which
    // expands it against the inferior, and the session resumes.
    inserted = {{"3", at(42, "i is {i}", true)}};
    messages = breakpointStopMessages(inserted, "3");
    QCOMPARE(messages.tracepointMessages, QStringList{"i is {i}"});
    QVERIFY(messages.plainMessage.isEmpty());
    QVERIFY(!messages.stopAfterwards);

    // A tracepoint and a breakpoint on the same line are one cdb breakpoint, so
    // the tracepoint is expanded and the session stops afterwards anyway.
    inserted = {{"3", at(42, "i is {i}", true)}, {"4", at(42, "reached the loop", false)}};
    messages = breakpointStopMessages(inserted, "3");
    QCOMPARE(messages.tracepointMessages, QStringList{"i is {i}"});
    QVERIFY(messages.stopAfterwards);
    // The plain one's message is not logged twice: the tracepoint path reports.
    QVERIFY(messages.plainMessage.isEmpty());

    // A breakpoint somewhere else has nothing to do with this stop.
    inserted = {{"3", at(42, "reached the loop", false)}, {"4", at(99, "i is {i}", true)}};
    messages = breakpointStopMessages(inserted, "3");
    QCOMPARE(messages.plainMessage, QString("reached the loop"));
    QVERIFY(messages.tracepointMessages.isEmpty());
}

void DebuggerUnitTests::testCdbImplStepIntoLanding()
{
    const auto stopData = [](const QString &frame) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString("{stack=[{" + frame + "}]}", decoder);
        return data;
    };
    const auto always = [](const QString &) { return true; };
    const auto never = [](const QString &) { return false; };

    // The step arrived in a function whose sources are here. Show it.
    QCOMPARE(stepIntoLanding(stopData(R"(fullname="C:/src/main.cpp",function="run")"), always),
             StepIntoLanding::Arrived);

    // cdb stops on the import thunk before the call reaches the function, so
    // one more step is needed to get there.
    QCOMPARE(stepIntoLanding(stopData(R"(fullname="",function="tst!_imp_ILT+35_runfoo")"),
                             always),
             StepIntoLanding::OnThunk);

    // A function with no source at all, so stepping into it showed disassembly.
    QCOMPARE(stepIntoLanding(stopData(R"(fullname="",function="ntdll!RtlAllocateHeap")"), always),
             StepIntoLanding::WithoutSource);

    // A pdb naming a source file that was never shipped to this machine is the
    // same thing: there is nothing to show.
    QCOMPARE(stepIntoLanding(stopData(R"(fullname="C:/qt/src/qstring.cpp",function="op")"),
                             never),
             StepIntoLanding::WithoutSource);

    // Without a stack there is nothing to decide on, and stepping further would
    // run the program away from wherever it is.
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi empty;
    empty.fromString(R"({reason="exception"})", decoder);
    QCOMPARE(stepIntoLanding(empty, never), StepIntoLanding::Arrived);
}

void DebuggerUnitTests::testCdbImplJustMyCodeUserFile()
{
    const FilePath project = FilePath::fromUserInput("C:/work/app");

    // With a project, its directory is what the user's code is.
    QVERIFY(isJustMyCodeUserFile(FilePath::fromUserInput("C:/work/app/src/main.cpp"), project));
    QVERIFY(!isJustMyCodeUserFile(FilePath::fromUserInput("C:/work/lib/lib.cpp"), project));
    QVERIFY(!isJustMyCodeUserFile(FilePath::fromUserInput("C:/Qt/6.11.1/include/QtCore/qstring.h"),
                                  project));

    // Without one, everything but the runtime, the standard library and the SDK.
    const FilePath noProject;
    QVERIFY(isJustMyCodeUserFile(FilePath::fromUserInput("C:/work/lib/lib.cpp"), noProject));
    QVERIFY(!isJustMyCodeUserFile(
        FilePath::fromUserInput("C:/Program Files/Microsoft Visual Studio/2022/Community/VC/"
                                "Tools/MSVC/14.44.35207/include/vector"),
        noProject));
    QVERIFY(!isJustMyCodeUserFile(
        FilePath::fromUserInput("C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0/"
                                "ucrt/corecrt_math.h"),
        noProject));
    QVERIFY(!isJustMyCodeUserFile(
        FilePath::fromUserInput("D:/a/_work/1/s/src/vctools/crt/vcstartup/src/misc/"
                                "debugger_jmc.c"),
        noProject));

    // A frame without a source file is not the user's in either case.
    QVERIFY(!isJustMyCodeUserFile({}, project));
    QVERIFY(!isJustMyCodeUserFile({}, noProject));
}

void DebuggerUnitTests::testCdbImplJustMyCode()
{
    const auto gdbmi = [](const QString &text) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString(text, decoder);
        return data;
    };
    const auto isUserFile = [](const QString &file) { return file.startsWith("C:/app/"); };
    int nextId = 90000;
    const auto nextBreakpointId = [&nextId] { return QString::number(nextId++); };

    JustMyCode jmc;
    QCOMPARE(jmc.queryArguments(), QString());

    // The flags of files that are not the user's are cleared, and a breakpoint
    // goes on the nop of each image. A flag that also names a file of the user
    // could be either, so it stays.
    const QStringList setup = jmc.adopt(
        gdbmi(R"({thread="4711",current="0x10000",modules=[)"
              R"({name="app",base="0x10000",tid="0x18000",nop="0x11234",flags=[)"
              R"({address="0x19000",files=["C:/vc/include/vector"]},)"
              R"({address="0x19001",files=["C:/app/main.cpp"]},)"
              R"({address="0x19002",files=["C:/vc/include/utility","C:/app/utility"]},)"
              R"({address="0x19003",files=["C:/qt/include/qstring.h"]}]},)"
              R"({name="lib",base="0x20000",tid="0x28000",nop="0x21234",flags=[]}]})"),
        isUserFile, nextBreakpointId);
    QCOMPARE(setup, QStringList({"eb 0x19000 0;eb 0x19003 0", "bp90000 0x11234",
                                 "bp90001 0x21234"}));
    QVERIFY(jmc.isCurrentImageInstrumented());
    QVERIFY(jmc.isStepBreakpoint("90000"));
    QVERIFY(jmc.isStepBreakpoint("90001"));
    QVERIFY(!jmc.isStepBreakpoint("100000"));
    QCOMPARE(jmc.armCommands(), QStringList({"ed 0x18000 0n4711", "ed 0x28000 0n4711"}));
    QCOMPARE(jmc.disarmCommands(), QStringList({"ed 0x18000 0", "ed 0x28000 0"}));

    // The images already set up are not asked for again.
    QCOMPARE(jmc.queryArguments(), QString("0x10000 0x20000"));

    // A step from outside the instrumented images is a plain one, and arming
    // goes to the thread that is stepped now.
    QCOMPARE(jmc.adopt(gdbmi(R"({thread="42",current="0x30000",modules=[]})"), isUserFile,
                       nextBreakpointId),
             QStringList());
    QVERIFY(!jmc.isCurrentImageInstrumented());
    QCOMPARE(jmc.armCommands(), QStringList({"ed 0x18000 0n42", "ed 0x28000 0n42"}));

    // Many flags to clear take several command lines.
    QString manyFlags;
    for (int i = 0; i < 500; ++i) {
        manyFlags += QString(R"(%1{address="0x%2",files=["C:/vc/include/f%3"]})")
                         .arg(QLatin1String(i ? "," : "")).arg(0x50000 + i, 0, 16).arg(i);
    }
    const QStringList manySetup = JustMyCode().adopt(
        gdbmi(R"({thread="1",current="0x40000",modules=[{name="big",base="0x40000",)"
              R"(tid="0x48000",nop="0x41234",flags=[)" + manyFlags + "]}]}"),
        isUserFile, nextBreakpointId);
    QVERIFY(manySetup.size() > 2);
    int cleared = 0;
    for (const QString &command : manySetup.mid(0, manySetup.size() - 1)) {
        QVERIFY(command.size() < 4096);
        cleared += command.split(';').size();
    }
    QCOMPARE(cleared, 500);
}

void DebuggerUnitTests::testCdbImplJustMyCodeLeavesForUserCode()
{
    const auto stack = [](const QString &frames) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString("{stack=[" + frames + "]}", decoder);
        return data["stack"];
    };
    const auto isUserFile = [](const QString &file) { return file.startsWith("C:/app/"); };

    // Arrived in code of the user: done.
    QVERIFY(!JustMyCode::leavesForUserCode(
        stack(R"({fullname="C:/app/main.cpp"},{fullname="C:/vc/include/algorithm"})"),
        isUserFile));

    // Returned into the standard library, which the user's code called.
    QVERIFY(JustMyCode::leavesForUserCode(
        stack(R"({fullname="C:/vc/include/xutility"},{fullname=""},)"
              R"({fullname="C:/app/main.cpp"})"),
        isUserFile));

    // Past the last frame of the user, as when stepping out of main(): there
    // is nothing of the user's to get back to.
    QVERIFY(!JustMyCode::leavesForUserCode(
        stack(R"({fullname="C:/crt/exe_common.inl"},{fullname=""})"), isUserFile));

    QVERIFY(!JustMyCode::leavesForUserCode(stack({}), isUserFile));
}

void DebuggerUnitTests::testCdbImplJustMyCodeNext()
{
    const auto gdbmi = [](const QString &text) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString(text, decoder);
        return data;
    };
    const auto isUserFile = [](const QString &file) { return file.startsWith("C:/app/"); };
    const QString startFrame
        = R"(frame={level="0",address="0x11100",function="run",from="app",)"
          R"(fullname="C:/app/main.cpp",file="main.cpp",line="12"})";
    const QString caller
        = R"({level="1",address="0x11200",function="main",from="app",)"
          R"(fullname="C:/app/main.cpp",file="main.cpp",line="20"})";

    JustMyCode jmc;
    int nextId = 80000;
    jmc.adopt(gdbmi(R"({thread="1",current="0x10000",start={depth="2",)" + startFrame
                    + R"(},modules=[{name="app",base="0x10000",tid="0x18000",)"
                      R"(nop="0x11234",flags=[]}]})"),
              isUserFile, [&nextId] { return QString::number(nextId++); });
    const auto stop = [&](const QString &reason, const QString &frames) {
        return gdbmi("{" + reason + ",stack=[" + frames + "]}");
    };
    const QString inLibrary = R"({level="0",address="0x51000",function="std::sort",from="app",)"
                              R"(fullname="C:/vc/include/algorithm",file="algorithm",line="7"},)"
                              R"({level="1",address="0x11100",function="run",from="app",)"
                              R"(fullname="C:/app/main.cpp",file="main.cpp",line="12"},)"
                              + caller;
    const QString onStartLine = R"({level="0",address="0x11108",function="run",from="app",)"
                                R"(fullname="C:/app/main.cpp",file="main.cpp",line="12"},)"
                                + caller;
    const QString onNextLine = R"({level="0",address="0x11110",function="run",from="app",)"
                               R"(fullname="C:/app/main.cpp",file="main.cpp",line="13"},)"
                               + caller;
    const QString onThunk = R"x({level="0",address="0x10500",function="ILT+1280(run)",)x"
                            R"(from="app"},)" + caller;
    const QString step = R"(reason="unknown")";
    const QString stepOut = R"(reason="breakpoint",breakpointId="10000")";
    using Next = JustMyCode::Next;

    // The nop of the helper, which a function of the user called on entry.
    QCOMPARE(jmc.next(stop(R"(reason="breakpoint",breakpointId="80000")", inLibrary), true,
                      isUserFile),
             Next::ReturnFromHelper);

    // Arrived outside the user's code, with the user's code up the stack.
    QCOMPARE(jmc.next(stop(step, inLibrary), true, isUserFile), Next::StepOut);
    QCOMPARE(jmc.next(stop(stepOut, inLibrary), false, isUserFile), Next::StepOut);

    // A breakpoint of the engine's or the user's, or an exception, is no part
    // of the step, wherever it is.
    for (const QString &reason : {QString(R"(reason="breakpoint",breakpointId="80001")"),
                                  QString(R"(reason="breakpoint",breakpointId="100000")"),
                                  QString(R"(reason="exception")")}) {
        QVERIFY(!jmc.isStepStop(stop(reason, inLibrary)));
        QCOMPARE(jmc.next(stop(reason, inLibrary), true, isUserFile), Next::Stop);
    }
    QVERIFY(jmc.isStepStop(stop(stepOut, inLibrary)));

    // A step into goes on through a thunk and over the rest of the line it
    // started on, which it gets back to from a call it stepped out of.
    QCOMPARE(jmc.next(stop(step, onThunk), true, isUserFile), Next::StepAgain);
    QCOMPARE(jmc.next(stop(stepOut, onStartLine), true, isUserFile), Next::StepAgain);
    QCOMPARE(jmc.next(stop(step, onNextLine), true, isUserFile), Next::Stop);

    // The same line in another call of the function is somewhere new.
    QCOMPARE(jmc.next(stop(stepOut, onStartLine + ',' + caller), true, isUserFile),
             Next::Stop);

    // Other steps leave it at the code of the user.
    QCOMPARE(jmc.next(stop(stepOut, onStartLine), false, isUserFile), Next::Stop);
}

void DebuggerUnitTests::testCdbImplJustMyCodeForget()
{
    const auto gdbmi = [](const QString &text) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString(text, decoder);
        return data;
    };
    const auto isUserFile = [](const QString &) { return false; };
    int nextId = 80000;
    const auto nextBreakpointId = [&nextId] { return QString::number(nextId++); };

    JustMyCode jmc;
    jmc.adopt(gdbmi(R"({thread="7",current="0x10000",modules=[)"
                    R"({name="app",base="0x10000",tid="0x18000",nop="0x11234",flags=[]},)"
                    R"({name="lib",base="0x20000",tid="0x28000",nop="0x21234",flags=[]}]})"),
              isUserFile, nextBreakpointId);

    // An unloaded image is asked for again, its thread id variable is left
    // alone, and its breakpoint goes.
    jmc.forget(0x20000);
    jmc.forget(0x30000);
    QCOMPARE(jmc.queryArguments(), QString("0x10000"));
    QCOMPARE(jmc.armCommands(), QStringList({"ed 0x18000 0n7"}));
    QCOMPARE(jmc.disarmCommands(), QStringList({"ed 0x18000 0"}));
    QVERIFY(!jmc.isStepBreakpoint("80001"));
    QCOMPARE(jmc.takeForgottenBreakpointIds(), QStringList({"80001"}));
    QCOMPARE(jmc.takeForgottenBreakpointIds(), QStringList());

    // Loaded again, it is set up anew.
    QCOMPARE(jmc.adopt(gdbmi(R"({thread="7",current="0x20000",modules=[)"
                             R"({name="lib",base="0x20000",tid="0x28000",nop="0x21234",)"
                             R"(flags=[]}]})"),
                       isUserFile, nextBreakpointId),
             QStringList({"bp80002 0x21234"}));
    QVERIFY(jmc.isCurrentImageInstrumented());
    QVERIFY(jmc.isStepBreakpoint("80002"));
}

// Runs a stand-in for cdb that takes whatever it is sent, and collects what
// the engine writes to it.
bool DebuggerUnitTests::startCdbStandIn(CdbImpl &cdb, QStringList *written)
{
    QObject::connect(&cdb, &CdbImpl::message, &cdb, [written](const QString &text, int channel) {
        if (channel == LogInput)
            written->append(text);
    });
    cdb.m_cdbProc.setCommand(HostOsInfo::isWindowsHost()
                                 ? CommandLine{"cmd.exe", {"/c", "more > nul"}}
                                 : CommandLine{"sh", {"-c", "cat > /dev/null"}});
    cdb.m_cdbProc.start();
    cdb.m_initialSessionIdleHandled = true;
    return cdb.m_cdbProc.waitForStarted();
}

void DebuggerUnitTests::answerCdbBuiltin(CdbImpl &cdb, int token)
{
    const QString marker = cdb.m_tokenPrefix + QString::number(token);
    cdb.handleCdbOutputLine(marker + '<');
    cdb.handleCdbOutputLine({});
    cdb.handleCdbOutputLine(marker + '>');
}

void DebuggerUnitTests::testCdbImplJustMyCodeUnsupported()
{
    CdbImplStartData startData;
    startData.justMyCode = true;
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));

    // The step waits for the query and the command that follows it.
    cdb.execute({ExecutionCommand::StepIn});
    const int queryToken = cdb.m_nextCommandToken - 1;
    QVERIFY(written.contains("!qtcreatorcdbext.jmc -t " + QString::number(queryToken) + ".0"));
    QVERIFY(!written.contains("t"));

    // An extension that knows the command answers it before that command ends.
    cdb.handleCdbOutputLine("<qtcreatorcdbext>|R|" + QString::number(queryToken)
                            + R"(|0|jmc|{thread="1",current="0x10000",modules=[]})");
    answerCdbBuiltin(cdb, queryToken + 1);
    QCOMPARE(written.last(), QString("t"));
    QVERIFY(cdb.m_commandForToken.isEmpty());
    QVERIFY(!cdb.m_justMyCodeUnsupported);

    // An older one only says that it does not have it. The step goes on as a
    // plain one, and so do the steps after it.
    cdb.m_inferiorRunning = false;
    written.clear();
    cdb.execute({ExecutionCommand::StepIn});
    const int unansweredToken = cdb.m_nextCommandToken - 1;
    QVERIFY(written.contains("!qtcreatorcdbext.jmc -t " + QString::number(unansweredToken)
                             + ".0"));
    cdb.handleCdbOutputLine("C:\\qtc\\qtcreatorcdbext.dll has no jmc export");
    answerCdbBuiltin(cdb, unansweredToken + 1);
    QCOMPARE(written.last(), QString("t"));
    QVERIFY(cdb.m_commandForToken.isEmpty());
    QVERIFY(cdb.m_justMyCodeUnsupported);

    cdb.m_inferiorRunning = false;
    written.clear();
    cdb.execute({ExecutionCommand::StepIn});
    QCOMPARE(written.last(), QString("t"));
    QVERIFY(!written.join(' ').contains("jmc"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplJustMyCodeOwnBreakIn()
{
    CdbImplStartData startData;
    startData.justMyCode = true;
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));

    // A step into that starts in an instrumented image arms the thread.
    cdb.execute({ExecutionCommand::StepIn});
    const int queryToken = cdb.m_nextCommandToken - 1;
    cdb.handleCdbOutputLine("<qtcreatorcdbext>|R|" + QString::number(queryToken)
                            + R"(|0|jmc|{thread="1",current="0x10000",modules=[)"
                              R"({name="app",base="0x10000",tid="0x18000",nop="0x11234",)"
                              R"(flags=[]}]})");
    answerCdbBuiltin(cdb, queryToken + 1);
    QVERIFY(written.contains("ed 0x18000 0n1"));
    QCOMPARE(written.last(), QString("t"));
    QVERIFY(cdb.m_justMyCodeStepping);

    // The engine breaks in to get a command in while the step runs. It resumes
    // from there, and the step goes on, still armed.
    cdb.m_callbackStop = true;
    written.clear();
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="exception",)"
                            R"(exceptionCode="2147483651",exceptionFunction="ntdll!DbgBreakPoint"})");
    QCOMPARE(written.last(), QString("g"));
    QVERIFY(!written.contains("ed 0x18000 0"));
    QVERIFY(cdb.m_justMyCodeStepping);

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

static const char cdbOwnBreakIn[]
    = R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="exception",)"
      R"(exceptionCode="2147483651",exceptionFunction="ntdll!DbgBreakPoint"})";

static BreakpointChangeRequest cdbAddressBreakpoint(BreakpointOp op, quint64 requestId,
                                                    quint64 address)
{
    BreakpointChangeRequest request;
    request.op = op;
    request.requestId = requestId;
    request.params = BreakpointParameters(BreakpointByAddress);
    request.params.address = address;
    return request;
}

void DebuggerUnitTests::testCdbImplBreakpointRemovedWhileRunning()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });

    cdb.changeBreakpoint(cdbAddressBreakpoint(BreakpointOp::Insert, 1, 0x10000));
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QCOMPARE(cdb.m_insertedBreakpoints.size(), 1);
    const QString id = cdb.m_insertedBreakpoints.keys().first();

    // cdb takes the clear only at the next stop, which the engine breaks in for.
    cdb.m_inferiorRunning = true;
    cdb.m_runIsContinue = true;
    cdb.m_callbackStop = true;
    written.clear();
    BreakpointChangeRequest remove = cdbAddressBreakpoint(BreakpointOp::Remove, 2, 0x10000);
    remove.responseId = id;
    cdb.changeBreakpoint(remove);
    QVERIFY(!written.join('\n').contains("bc "));

    // The program reaches the breakpoint before the break-in does. The user
    // took it away, so it is neither a hit nor a stop for them.
    int modified = 0;
    QObject::connect(&cdb, &CdbImpl::breakpointModified, &cdb, [&modified] { ++modified; });
    cdb.handleCdbOutputLine("Breakpoint " + id + " hit");
    QCOMPARE(modified, 0);
    QVERIFY(!cdb.m_breakpointHitCounts.contains(id));
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="breakpoint",)"
                            R"(breakpointId=")" + id + R"(",threadId="1"})");
    QVERIFY(written.join('\n').contains("\nbc " + id + '-'));
    QCOMPARE(written.last(), QString("g"));
    QVERIFY(events.isEmpty());

    // The break-in still comes, and is the engine's own.
    written.clear();
    cdb.handleCdbOutputLine(cdbOwnBreakIn);
    QCOMPARE(written.last(), QString("g"));
    QVERIFY(events.isEmpty());

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplBreakpointRemovedDuringStep()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });

    cdb.changeBreakpoint(cdbAddressBreakpoint(BreakpointOp::Insert, 1, 0x10000));
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QCOMPARE(cdb.m_insertedBreakpoints.size(), 1);
    const QString id = cdb.m_insertedBreakpoints.keys().first();

    // A step over is running, which is not a continue.
    cdb.m_inferiorRunning = true;
    cdb.m_runIsContinue = false;
    cdb.m_callbackStop = true;
    BreakpointChangeRequest remove = cdbAddressBreakpoint(BreakpointOp::Remove, 2, 0x10000);
    remove.responseId = id;
    cdb.changeBreakpoint(remove);

    // cdb ends the step at the breakpoint, and the user gets that stop.
    written.clear();
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="breakpoint",)"
                            R"(breakpointId=")" + id + R"(",threadId="1"})");
    QVERIFY(!written.join('\n').contains("\ng"));
    QVERIFY(!events.isEmpty());

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplBreakpointRemovedDuringRunToFunction()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });

    cdb.changeBreakpoint(cdbAddressBreakpoint(BreakpointOp::Insert, 1, 0x10000));
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QCOMPARE(cdb.m_insertedBreakpoints.size(), 1);
    const QString id = cdb.m_insertedBreakpoints.keys().first();

    ExecutionRequest run;
    run.command = ExecutionCommand::RunToFunction;
    run.functionName = "main";
    run.exactName = true;
    cdb.execute(run);
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QVERIFY(cdb.m_inferiorRunning);

    cdb.m_callbackStop = true;
    BreakpointChangeRequest remove = cdbAddressBreakpoint(BreakpointOp::Remove, 2, 0x10000);
    remove.responseId = id;
    cdb.changeBreakpoint(remove);

    // The run-to breakpoint stays armed, so the swallowed stop resumes with g.
    events.clear();
    written.clear();
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="breakpoint",)"
                            R"(breakpointId=")" + id + R"(",threadId="1"})");
    QCOMPARE(written.last(), QString("g"));
    QVERIFY(events.isEmpty());

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplRunToFunctionMatchesMembers()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));

    ExecutionRequest run;
    run.command = ExecutionCommand::RunToFunction;
    run.functionName = "paint";
    cdb.execute(run);
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QVERIFY(written.last().contains("\nx *!*::paint\n"));
    const QString marker = cdb.m_tokenPrefix + QString::number(cdb.m_nextCommandToken);
    cdb.handleCdbOutputLine(marker + '<');
    cdb.handleCdbOutputLine("00000000`00401000 app!Base::paint (void)");
    cdb.handleCdbOutputLine("00000000`00402000 app!Derived::paint (void)");
    cdb.handleCdbOutputLine("00000000`00403000 app!Derived::paintAll (void)");
    cdb.handleCdbOutputLine(marker + '>');
    QCOMPARE(written.filter(QRegularExpression("^bu\\d+ /1 0x40[12]000$")).size(), 2);
    QCOMPARE(written.last(), QString("g"));
    const QStringList runToIds = cdb.m_runToBreakpointIds;
    QCOMPARE(runToIds.size(), 3);

    // The stop clears the matches that did not fire.
    written.clear();
    cdb.reportStop(GdbMi());
    QVERIFY(written.contains("bc " + runToIds.join(' ')));
    QVERIFY(cdb.m_runToBreakpointIds.isEmpty());

    written.clear();
    run.functionName = "Base::paint";
    run.exactName = true;
    cdb.execute(run);
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QVERIFY(!written.join('\n').contains("x *!*"));
    QCOMPARE(written.last(), QString("g"));

    // A bare name that is exact, such as a global function.
    cdb.reportStop(GdbMi());
    written.clear();
    run.functionName = "paint";
    cdb.execute(run);
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QVERIFY(!written.join('\n').contains("x *!*"));
    QCOMPARE(written.last(), QString("g"));

    // A function in an anonymous namespace is not exact, whatever its class.
    cdb.reportStop(GdbMi());
    written.clear();
    run.functionName = "local";
    run.exactName = false;
    cdb.execute(run);
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QVERIFY(written.last().contains("\nx *!*::local\n"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplBreakpointReenabledWhileRunning()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });

    cdb.changeBreakpoint(cdbAddressBreakpoint(BreakpointOp::Insert, 1, 0x10000));
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QCOMPARE(cdb.m_insertedBreakpoints.size(), 1);
    const QString id = cdb.m_insertedBreakpoints.keys().first();

    cdb.m_inferiorRunning = true;
    cdb.m_callbackStop = true;
    BreakpointChangeRequest update = cdbAddressBreakpoint(BreakpointOp::Update, 2, 0x10000);
    update.responseId = id;
    update.params.enabled = false;
    cdb.changeBreakpoint(update);
    QVERIFY(cdb.m_retiredWhileRunning.contains(id));

    // Enabled again before the break-in, so a hit is the user's.
    update.requestId = 3;
    update.params.enabled = true;
    cdb.changeBreakpoint(update);
    QVERIFY(!cdb.m_retiredWhileRunning.contains(id));

    written.clear();
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="breakpoint",)"
                            R"(breakpointId=")" + id + R"(",threadId="1"})");
    QVERIFY(!written.join('\n').contains("\ng"));
    QVERIFY(!events.isEmpty());

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplBreakpointUpdateReplaces()
{
    CdbImpl cdb({});
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<std::pair<BreakpointOp, GdbMi>> events;
    QObject::connect(&cdb, &CdbImpl::breakpointEvent, &cdb,
                     [&events](quint64, BreakpointOp op, bool ok, const GdbMi &data) {
        if (ok)
            events.append({op, data});
    });

    cdb.changeBreakpoint(cdbAddressBreakpoint(BreakpointOp::Insert, 1, 0x10000));
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QCOMPARE(events.size(), 1);
    const QString id = events.first().second.childAt(0)["number"].data();
    QVERIFY(!id.isEmpty());

    // cdb cannot move a breakpoint, so it is put anew, and the change is
    // answered by the new one.
    events.clear();
    written.clear();
    BreakpointChangeRequest update = cdbAddressBreakpoint(BreakpointOp::Update, 2, 0x20000);
    update.responseId = id;
    update.params.condition = "i == 5";
    cdb.changeBreakpoint(update);
    QVERIFY(written.join('\n').contains("\nbc " + id + '-'));
    QVERIFY(written.join('\n').contains(" 0x20000"));
    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QCOMPARE(events.size(), 1);
    QCOMPARE(events.first().first, BreakpointOp::Update);
    const GdbMi bkpt = events.first().second.childAt(0);
    const QString newId = bkpt["number"].data();
    QVERIFY(!newId.isEmpty());
    QVERIFY(newId != id);
    QCOMPARE(bkpt["cond"].data(), QString("i == 5"));
    QVERIFY(!cdb.m_insertedBreakpoints.contains(id));

    // Disabling it changes it in place.
    events.clear();
    written.clear();
    update.requestId = 3;
    update.responseId = newId;
    update.params.enabled = false;
    cdb.changeBreakpoint(update);
    QVERIFY(written.join('\n').contains("\nbd" + newId + '\n'));
    QVERIFY(!written.join('\n').contains("bc "));
    QCOMPARE(events.size(), 1);
    QCOMPARE(events.first().first, BreakpointOp::Update);

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplAmbiguousBreakpointWhileRunning()
{
    CdbImpl cdb({});
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<GdbMi> inserted;
    QObject::connect(&cdb, &CdbImpl::breakpointEvent, &cdb,
                     [&inserted](quint64, BreakpointOp op, bool ok, const GdbMi &data) {
        if (op == BreakpointOp::Insert && ok)
            inserted.append(data);
    });

    cdb.m_inferiorRunning = true;
    cdb.m_callbackStop = true;
    BreakpointChangeRequest insert;
    insert.requestId = 1;
    insert.params = BreakpointParameters(BreakpointByFileAndLine);
    insert.params.fileName = FilePath::fromUserInput("C:/src/main.cpp");
    insert.params.textPosition.line = 42;
    cdb.changeBreakpoint(insert);

    // The insert goes in at the break-in, and the program is let go at once.
    cdb.handleCdbOutputLine(cdbOwnBreakIn);
    QCOMPARE(written.last(), QString("g"));
    QVERIFY(cdb.m_inferiorRunning);

    // So cdb's answer comes while the program runs. The locations it names
    // have to wait for the next stop, as cdb would not read them before.
    cdb.m_callbackStop = true;
    written.clear();
    const QString marker = cdb.m_tokenPrefix + QString::number(cdb.m_nextCommandToken);
    cdb.handleCdbOutputLine(marker + '<');
    cdb.handleCdbOutputLine("Matched: app!foo (00000000`00401000)");
    cdb.handleCdbOutputLine("Matched: app!foo+0x10 (00000000`00402000)");
    cdb.handleCdbOutputLine("Ambiguous symbol error at '`C:\\src\\main.cpp:42`'");
    cdb.handleCdbOutputLine(marker + '>');
    QCOMPARE(inserted.size(), 1);
    QCOMPARE(inserted.first().childAt(0)["locations"].childCount(), 2);
    QVERIFY(!written.join('\n').contains("bu"));
    QCOMPARE(cdb.m_deferredCommands.size(), 2);

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplSubBreakpointEnabled()
{
    CdbImpl cdb({});
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));

    BreakpointParameters params(BreakpointByFileAndLine);
    params.enabled = false;
    cdb.m_insertedBreakpoints.insert("7", params);
    cdb.m_parentForSubBreakpointId.insert("8", "7");
    cdb.m_parentForSubBreakpointId.insert("9", "7");

    const auto enableSub = [&cdb](const QString &subId, bool enabled) {
        BreakpointChangeRequest request;
        request.op = BreakpointOp::EnableSub;
        request.subResponseId = subId;
        request.enabled = enabled;
        cdb.changeBreakpoint(request);
    };
    const auto commands = [&written] {
        const QString all = written.join('\n');
        written.clear();
        return all;
    };

    // A location the user enables under a disabled breakpoint stays off.
    enableSub("9", false);
    commands();
    enableSub("8", true);
    const QString underDisabled = commands();
    QVERIFY(underDisabled.contains("bd8"));
    QVERIFY(!underDisabled.contains("be8"));

    // Enabling the breakpoint brings back the locations that are on, not the
    // one the user turned off.
    cdb.m_insertedBreakpoints["7"].enabled = true;
    enableSub("8", true);
    const QString underEnabled = commands();
    QVERIFY(underEnabled.contains("be8"));
    QVERIFY(underEnabled.contains("bd9"));
    QVERIFY(!underEnabled.contains("be9"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplAssignValue()
{
    CdbImpl cdb({});
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QStringList errors;
    QStringList statusMessages;
    QObject::connect(&cdb, &CdbImpl::message, &cdb,
                     [&errors, &statusMessages](const QString &text, int channel) {
        if (channel == LogError)
            errors.append(text);
        else if (channel == StatusBar)
            statusMessages.append(text);
    });

    // Without Python a local is found by its iname, whatever expression the
    // view sends along.
    WatchItemData item;
    item.iname = "local.x";
    cdb.assignValueInDebugger(item, "x", "35");
    QVERIFY(written.last().endsWith(".0 -h local.x=3335"));
    cdb.assignValueInDebugger(item, {}, "35");
    QVERIFY(written.last().endsWith(".0 -h local.x=3335"));

    // A watcher is evaluated by its expression, in the frame that is current.
    item.isWatcher = true;
    cdb.assignValueInDebugger(item, "x", "35");
    QVERIFY(written.last().endsWith(".0 -h -e 78=3335"));

    // With Python the expression is what can be evaluated.
    cdb.m_pythonVersion = 3;
    item.isWatcher = false;
    cdb.assignValueInDebugger(item, "x", "35");
    QVERIFY(written.last().endsWith(".0 -h -e 78=3335"));
    cdb.m_pythonVersion = 0;

    // A refusal is the user's to see.
    cdb.handleCdbOutputLine("<qtcreatorcdbext>|N|" + QString::number(cdb.m_nextCommandToken)
                            + "|0|assign|Cannot assign to a register variable.");
    QCOMPARE(errors.size(), 1);
    QVERIFY(errors.first().contains("register variable"));
    QCOMPARE(statusMessages.size(), 1);
    QVERIFY(statusMessages.first().contains("register variable"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplExtensionLocals()
{
    RefreshRequest request;
    request.kind = RefreshKind::Locals;
    request.expandedINames = {"local.b", "local.a"};
    request.typeFormats = QJsonObject{{"QString", Utf8StringFormat},
                                      {"int", HexadecimalIntegerFormat}};
    request.individualFormats = QJsonObject{{"local.s", Latin1StringFormat}};
    request.uninitializedVariables = {"u", "v"};
    request.watchers = QJsonArray{QJsonObject{{"iname", "watch.0"}, {"exp", toHex("a+b")}},
                                  QJsonObject{{"iname", "tooltip.7b"}, {"exp", toHex("c")}}};
    QCOMPARE(extensionLocalsArguments(request, 2),
             "-D -e local.a,local.b -v -c -T " + toHex("QString")
                 + "=utf8 -I local.s=latin -u \"local.u,local.v\" -W -w watch.0 \"a+b\" 2");

    // Sorting the members is the extension's job.
    request.dumperOptions.sortStructMembers = true;
    QVERIFY(extensionLocalsArguments(request, 2).contains(" -v -c -a -T "));
    request.dumperOptions.sortStructMembers = false;

    // A partial update leaves the others alone and only evaluates the watchers
    // when it is about one of them.
    request.dumperOptions.useDebuggingHelpers = false;
    request.partialVariable = "local.a";
    QCOMPARE(extensionLocalsArguments(request, 0),
             "-v -T " + toHex("QString")
                 + "=utf8 -I local.s=latin -u \"local.u,local.v\" 0 local.a");
    request.partialVariable = "watch.0";
    QVERIFY(extensionLocalsArguments(request, 0).endsWith("-w watch.0 \"a+b\" 0 watch.0"));

    // Without Python the extension fills the view.
    CdbImpl cdb({});
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QList<GdbMi> received;
    QObject::connect(&cdb, &CdbImpl::refreshDataReceived, &cdb,
                     [&received](quint64, RefreshKind kind, const GdbMi &data) {
        if (kind == RefreshKind::Locals)
            received.append(data);
    });
    RefreshRequest locals;
    locals.kind = RefreshKind::Locals;
    locals.requestId = 7;
    cdb.refresh(locals);
    QVERIFY(written.last().contains(".locals -t "));
    QVERIFY(written.last().endsWith(".0 -D -v -c -W 0"));
    cdb.handleCdbOutputLine("<qtcreatorcdbext>|R|" + QString::number(cdb.m_nextCommandToken)
                            + "|0|locals|[{iname=\"local.i\",name=\"i\",value=\"1\"}]");
    QCOMPARE(received.size(), 1);
    QCOMPARE(received.first()["partial"].data(), "0");
    QCOMPARE(received.first()["data"].childCount(), 1);

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplStatusReports()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QStringList reasons;
    QObject::connect(&cdb, &CdbImpl::stopReasonReported, &cdb, [&reasons](const QString &r) {
        reasons.append(r);
    });
    QStringList progress;
    QObject::connect(&cdb, &CdbImpl::progressMessage, &cdb, [&progress](const QString &text) {
        progress.append(text);
    });

    // The extension has no name for where a step ends.
    cdb.m_inferiorRunning = true;
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="unknown",)"
                            R"(threadId="1"})");
    QCOMPARE(reasons, QStringList(QString()));

    // A breakpoint and an exception are reported on their own.
    cdb.m_inferiorRunning = true;
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="breakpoint",)"
                            R"(breakpointId="9",threadId="1"})");
    QCOMPARE(reasons.size(), 1);

    cdb.handleCdbOutputLine("<qtcreatorcdbext>|E|0|0|event|Thread 2 created");
    QCOMPARE(progress, QStringList("Thread 2 created"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplInterpreterBreakpointWithoutPython()
{
    CdbImplStartData startData;
    startData.nativeMixed = true;
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<bool> inserted;
    QObject::connect(&cdb, &CdbImpl::breakpointEvent, &cdb,
                     [&inserted](quint64, BreakpointOp op, bool ok, const GdbMi &) {
        if (op == BreakpointOp::Insert)
            inserted.append(ok);
    });

    BreakpointChangeRequest request;
    request.requestId = 1;
    request.params = BreakpointParameters(BreakpointByFileAndLine);
    request.params.fileName = FilePath::fromString("/src/main.qml");
    request.params.textPosition.line = 3;

    // One that comes before the probe for Python waits for its answer.
    cdb.changeBreakpoint(request);
    QVERIFY(inserted.isEmpty());
    cdb.flushPendingBridgeWork();
    QCOMPARE(inserted, QList<bool>{false});

    // One that comes after it does not.
    request.requestId = 2;
    cdb.changeBreakpoint(request);
    QCOMPARE(inserted, QList<bool>({false, false}));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplPythonDumperOff()
{
    CdbImplStartData startData;
    startData.nativeMixed = true;
    startData.usePythonDumper = false;
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<bool> inserted;
    QObject::connect(&cdb, &CdbImpl::breakpointEvent, &cdb,
                     [&inserted](quint64, BreakpointOp op, bool ok, const GdbMi &) {
        if (op == BreakpointOp::Insert)
            inserted.append(ok);
    });

    BreakpointChangeRequest request;
    request.requestId = 1;
    request.params = BreakpointParameters(BreakpointByFileAndLine);
    request.params.fileName = FilePath::fromString("/src/main.qml");
    request.params.textPosition.line = 3;
    cdb.changeBreakpoint(request);
    QVERIFY(inserted.isEmpty());

    // No probe for Python goes out, and what waited for it is answered at once.
    cdb.setupScripting();
    QCOMPARE(inserted, QList<bool>{false});
    QVERIFY(!written.join('\n').contains("sys.version"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplExceptionAfterInternalStop()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });
    QStringList received;
    QObject::connect(&cdb, &CdbImpl::signalReceived, &cdb,
                     [&received](const QString &, const QString &meaning) {
        received.append(meaning);
    });

    // The engine broke in for a command of its own, and hands the program back.
    cdb.m_inferiorRunning = true;
    cdb.m_callbackStop = true;
    cdb.handleCdbOutputLine(cdbOwnBreakIn);
    QCOMPARE(written.last(), QString("g"));

    // The stop the break-in was is announced once more, and is nothing new.
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="unknown"})");
    QVERIFY(events.isEmpty());

    // A crash right after the resume is the program's.
    cdb.m_callbackStop = true;
    cdb.handleCdbOutputLine(cdbOwnBreakIn);
    QCOMPARE(written.last(), QString("g"));
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="exception",)"
                            R"(exceptionCode="3221225477",threadId="1"})");
    QCOMPARE(events, QList<InferiorEvent>{InferiorEvent::SpontaneousStop});
    QCOMPARE(received.size(), 1);

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplAttach_data()
{
    QTest::addColumn<bool>("continueAfterAttach");
    QTest::addColumn<QString>("crashParameter");
    QTest::addColumn<bool>("resumes");
    QTest::addColumn<bool>("reported");

    QTest::newRow("stay") << false << QString() << false << false;
    QTest::newRow("continue") << true << QString() << true << false;
    QTest::newRow("crash") << false << QString("42") << false << true;
    QTest::newRow("crash, continue") << true << QString("42") << false << true;
}

void DebuggerUnitTests::testCdbImplAttach()
{
    QFETCH(bool, continueAfterAttach);
    QFETCH(QString, crashParameter);
    QFETCH(bool, resumes);
    QFETCH(bool, reported);

    CdbImplStartData startData;
    startData.inferiorStartData = AttachToProcessData{{}, crashParameter};
    startData.continueAfterAttach = continueAfterAttach;
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });

    QStringList received;
    QObject::connect(&cdb, &CdbImpl::signalReceived, &cdb,
                     [&received](const QString &, const QString &meaning) {
        received.append(meaning);
    });

    GdbMi stopData;
    if (reported) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        stopData.fromString(R"({reason="exception",exceptionCode="3221225477",threadId="1"})",
                            decoder);
        QVERIFY(stopData.isValid());
    }
    cdb.handleInitialSessionIdle(stopData);
    const QRegularExpressionMatch pidCommand
        = QRegularExpression(R"(\.pid -t (\d+)\.0$)").match(written.last());
    QVERIFY(pidCommand.hasMatch());
    const QString pidToken = pidCommand.captured(1);
    QVERIFY(events.isEmpty());

    cdb.handleCdbOutputLine("<qtcreatorcdbext>|R|" + pidToken + "|0|pid|1234");
    const QList<InferiorEvent> expected = resumes
        ? QList<InferiorEvent>({InferiorEvent::EngineSetupOk,
                                InferiorEvent::RunAndInferiorStopOkAndResuming,
                                InferiorEvent::RunRequested, InferiorEvent::RunOk})
        : QList<InferiorEvent>({InferiorEvent::EngineSetupOk,
                                InferiorEvent::RunAndInferiorStopOk});
    QCOMPARE(events, expected);
    QCOMPARE(received.size(), reported ? 1 : 0);
    // The setup replies still outstanding hold the resume back.
    QVERIFY(!written.contains("g"));

    const int builtinFlag = DebuggerCommand::Silent << 1;
    while (!cdb.m_commandForToken.isEmpty()) {
        const auto it = cdb.m_commandForToken.cbegin();
        const int token = it.key();
        if (it.value().flags & builtinFlag) {
            answerCdbBuiltin(cdb, token);
        } else {
            cdb.handleCdbOutputLine("<qtcreatorcdbext>|R|" + QString::number(token)
                                    + "|0|reply|{}");
        }
    }
    QCOMPARE(written.contains("g"), resumes);

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplShutdownDetachesAttached()
{
    CdbImplStartData startData;
    startData.inferiorStartData = AttachToProcessData{};
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QList<InferiorEvent> events;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });

    // The process was there before the debugger came, and outlives it. The
    // detach waits for the break-in that cdb needs to read it.
    cdb.m_inferiorRunning = true;
    cdb.m_callbackStop = true;
    cdb.shutdownInferior(ShutdownMode::Detach);
    QVERIFY(written.isEmpty());
    QVERIFY(events.isEmpty());

    cdb.handleCdbOutputLine(cdbOwnBreakIn);
    QVERIFY(written.join('\n').contains("\n.detach\n"));
    QVERIFY(!written.contains("g"));
    QVERIFY(!cdb.m_quitWritten);

    answerCdbBuiltin(cdb, cdb.m_nextCommandToken);
    QVERIFY(cdb.m_quitWritten);
    QCOMPARE(events, QList<InferiorEvent>{InferiorEvent::ShutdownFinished});

    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());

    // Asked to, the debugger takes an attached process down with it.
    CdbImpl killing(startData);
    QVERIFY(startCdbStandIn(killing, &written));
    killing.shutdownInferior(ShutdownMode::Kill);
    QVERIFY(!killing.m_leavingSession);
    QVERIFY(killing.m_quitWritten);

    killing.m_cdbProc.kill();
    QVERIFY(killing.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplSessionPidFailure()
{
    // A session that cannot say what process it debugs cannot be interrupted,
    // so it does not come up. A restart has been set up once already, and goes
    // on.
    for (const bool resetRestart : {false, true}) {
        CdbImpl cdb({});
        QStringList written;
        QVERIFY(startCdbStandIn(cdb, &written));
        QList<InferiorEvent> events;
        QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
            events.append(event);
        });

        cdb.m_isResetRestart = resetRestart;
        bool ready = false;
        cdb.initializeSession([&ready] { ready = true; });
        // The pid is the last thing the setup asks for.
        cdb.handleCdbOutputLine("<qtcreatorcdbext>|N|" + QString::number(cdb.m_nextCommandToken)
                                + "|0|pid|no such process");
        QCOMPARE(ready, resetRestart);
        QCOMPARE(events,
                 resetRestart ? QList<InferiorEvent>{}
                              : QList<InferiorEvent>{InferiorEvent::EngineSetupFailed});

        cdb.m_shuttingDown = true;
        cdb.m_cdbProc.kill();
        QVERIFY(cdb.m_cdbProc.waitForFinished());
    }
}

void DebuggerUnitTests::testCdbImplStopReports()
{
    CdbImpl cdb({});
    cdb.m_wow64State = CdbImpl::Wow64State::None;
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    QStringList breakpointHits;
    QStringList watchpointHits;
    QStringList signalsReceived;
    QObject::connect(&cdb, &CdbImpl::breakpointTriggered, &cdb,
                     [&breakpointHits](const QString &id, const QString &thread) {
        breakpointHits.append(id + '/' + thread);
    });
    QObject::connect(&cdb, &CdbImpl::watchpointTriggered, &cdb,
                     [&watchpointHits](const QString &id, const QString &expression,
                                       const QString &, const QString &) {
        watchpointHits.append(id + '/' + expression);
    });
    QObject::connect(&cdb, &CdbImpl::signalReceived, &cdb,
                     [&signalsReceived](const QString &, const QString &meaning) {
        signalsReceived.append(meaning);
    });

    BreakpointParameters watchpoint(WatchpointAtAddress);
    watchpoint.address = 0x5000;
    cdb.m_insertedBreakpoints.insert("7", BreakpointParameters(BreakpointByFileAndLine));
    cdb.m_parentForSubBreakpointId.insert("8", "7");
    cdb.m_insertedBreakpoints.insert("9", watchpoint);
    const auto stopWith = [&cdb](const QString &stopData) {
        cdb.m_inferiorRunning = true;
        cdb.handleCdbOutputLine("<qtcreatorcdbext>|E|0|0|session_idle|" + stopData);
    };

    // A location is reported under the breakpoint it belongs to.
    stopWith(R"({reason="breakpoint",breakpointId="8",threadId="3"})");
    QCOMPARE(breakpointHits, QStringList{"7/3"});
    stopWith(R"({reason="breakpoint",breakpointId="7",threadId="4"})");
    QCOMPARE(breakpointHits, QStringList({"7/3", "7/4"}));
    QVERIFY(watchpointHits.isEmpty());

    // A data breakpoint is a watchpoint trigger, not a breakpoint hit.
    stopWith(R"({reason="breakpoint",breakpointId="9",threadId="3"})");
    QCOMPARE(watchpointHits, QStringList{"9/*0x5000"});
    QCOMPARE(breakpointHits.size(), 2);

    // A breakpoint the engine does not know of, and a stop of another kind,
    // report neither.
    stopWith(R"({reason="breakpoint",breakpointId="12",threadId="3"})");
    stopWith(R"({reason="exception",threadId="3",exceptionCode="3221225477"})");
    QCOMPARE(breakpointHits.size(), 2);
    QCOMPARE(watchpointHits.size(), 1);
    QCOMPARE(signalsReceived.size(), 1);
    QVERIFY2(signalsReceived.first().startsWith("Stopped in thread 3 by: "),
             qPrintable(signalsReceived.first()));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplCoreStopException()
{
    CdbImplStartData startData;
    startData.inferiorStartData = AttachToCoreData{};
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));
    cdb.m_initialSessionIdleHandled = false;
    QList<InferiorEvent> events;
    QStringList signalsReceived;
    QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
        events.append(event);
    });
    QObject::connect(&cdb, &CdbImpl::signalReceived, &cdb,
                     [&signalsReceived](const QString &, const QString &meaning) {
        signalsReceived.append(meaning);
    });

    // What the dump was written for comes with the first idle, and is told once
    // the session is set up. A dump has no process to answer the pid query.
    cdb.handleCdbOutputLine(R"(<qtcreatorcdbext>|E|0|0|session_idle|{reason="exception",)"
                            R"(threadId="4",exceptionCode="3221225477"})");
    QVERIFY(signalsReceived.isEmpty());
    cdb.handleCdbOutputLine("<qtcreatorcdbext>|N|" + QString::number(cdb.m_nextCommandToken)
                            + "|0|pid|no process");
    QCOMPARE(events, QList<InferiorEvent>({InferiorEvent::EngineSetupOk,
                                           InferiorEvent::RunOkAndInferiorUnrunnable}));
    QCOMPARE(signalsReceived.size(), 1);
    QVERIFY2(signalsReceived.first().startsWith("Stopped in thread 4 by: "),
             qPrintable(signalsReceived.first()));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

void DebuggerUnitTests::testCdbImplQuitStoppedSession()
{
    const auto engineShutdownFinished = [](const QList<InferiorEvent> &events) {
        return events.contains(InferiorEvent::EngineShutdownFinished);
    };

    // Not running: both shutdowns are over at once.
    {
        CdbImpl cdb({});
        QList<InferiorEvent> events;
        QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
            events.append(event);
        });
        cdb.shutdownInferior(ShutdownMode::Kill);
        QCOMPARE(events, QList<InferiorEvent>{InferiorEvent::ShutdownFinished});
        cdb.shutdownEngine();
        QVERIFY(engineShutdownFinished(events));
    }

    // A stopped session is asked to quit, and its end finishes the shutdown.
    // One that does not go is killed after a while.
    {
        CdbImpl cdb({});
        QStringList written;
        QVERIFY(startCdbStandIn(cdb, &written));
        QList<InferiorEvent> events;
        QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
            events.append(event);
        });
        cdb.m_inferiorRunning = false;
        cdb.shutdownInferior(ShutdownMode::Kill);
        QVERIFY(cdb.m_quitWritten);
        QCOMPARE(events, QList<InferiorEvent>{InferiorEvent::ShutdownFinished});

        cdb.shutdownEngine();
        QVERIFY(!engineShutdownFinished(events));
        QVERIFY(cdb.m_cdbProc.isRunning());
        QTRY_VERIFY(engineShutdownFinished(events));
        QVERIFY(!cdb.m_cdbProc.isRunning());
    }

    // A running inferior goes down with cdb, which is killed at once.
    {
        CdbImpl cdb({});
        QStringList written;
        QVERIFY(startCdbStandIn(cdb, &written));
        QList<InferiorEvent> events;
        QObject::connect(&cdb, &CdbImpl::inferiorEvent, &cdb, [&events](InferiorEvent event) {
            events.append(event);
        });
        cdb.m_inferiorRunning = true;
        cdb.shutdownInferior(ShutdownMode::Kill);
        QVERIFY(!cdb.m_quitWritten);
        cdb.shutdownEngine();
        QVERIFY(engineShutdownFinished(events));
        QVERIFY(cdb.m_cdbProc.waitForFinished());
    }
}

void DebuggerUnitTests::testCdbImplScriptMessages()
{
    const auto reply = [](const QString &contents) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString('{' + contents + '}', decoder);
        return data;
    };

    // What the dumper printed on its way to an answer, alongside the answer.
    QCOMPARE(scriptMessages(reply(R"(result="...",msg=["no such type","2 items shown"])")),
             QStringList({"no such type", "2 items shown"}));

    // The bridge wraps its own in a named tuple.
    QCOMPARE(scriptMessages(reply(R"(msg=[bridgemessage={msg="dumper is loaded"}])")),
             QStringList{"dumper is loaded"});

    // A quiet reply says nothing, and neither do we.
    QVERIFY(scriptMessages(reply(R"(result="...")")).isEmpty());

    // An empty entry is not worth a log line of its own.
    QVERIFY(scriptMessages(reply(R"(msg=[""])")).isEmpty());
}

void DebuggerUnitTests::testCdbImplDebuggeeOutput()
{
    const auto encoded = [](const QString &text) {
        return QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(text.utf16()),
                                              text.size() * 2).toHex());
    };

    QCOMPARE(debuggeeOutput(encoded("Hello\n")), QString("Hello\n"));

    // Each OutputDebugString call is a line of its own in the output pane.
    QCOMPARE(debuggeeOutput(encoded("no newline")), QString("no newline\n"));

    const QString umlaut = QString::fromUtf8("Gr\xc3\xbc\xc3\x9f\n");
    QCOMPARE(debuggeeOutput(encoded(umlaut)), umlaut);
}

void DebuggerUnitTests::testCdbImplExtensionCommandLines()
{
    QCOMPARE(extensionCommandLines("!qtcreatorcdbext.stack", 7, "unlimited"),
             QString("!qtcreatorcdbext.stack -t 7.0 unlimited\n"));
    QCOMPARE(extensionCommandLines("!qtcreatorcdbext.threads", 8, {}),
             QString("!qtcreatorcdbext.threads -t 8.0 \n"));

    // cdb cuts a line off at 4096 characters, so long arguments travel in pieces
    // numbered down to 0, the one the extension waits for.
    const QString prefix = "!qtcreatorcdbext.script";
    QString arguments;
    for (int i = 0; arguments.size() < 10000; ++i)
        arguments += QString::number(i) + ' ';
    const QStringList lines = extensionCommandLines(prefix, 12345, arguments)
                                  .split('\n', Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 3);
    QString reassembled;
    for (int i = 0; i < lines.size(); ++i) {
        QVERIFY2(lines.at(i).size() + 1 <= 4096, qPrintable(QString::number(lines.at(i).size())));
        const QString start = prefix + " -t 12345." + QString::number(lines.size() - 1 - i) + ' ';
        QVERIFY2(lines.at(i).startsWith(start), qPrintable(lines.at(i).left(60)));
        reassembled += lines.at(i).mid(start.size());
    }
    QCOMPARE(reassembled, arguments);

    // The token's length is not bounded.
    const QStringList longTokenLines = extensionCommandLines(prefix, 123456789, arguments)
                                           .split('\n', Qt::SkipEmptyParts);
    for (const QString &line : longTokenLines)
        QVERIFY2(line.size() + 1 <= 4096, qPrintable(QString::number(line.size())));

    // A blank at the start of a piece would be lost on the way.
    const QString blanks = QString(4000, 'x') + QString(200, ' ') + 'y';
    const QStringList blankLines = extensionCommandLines(prefix, 9, blanks)
                                       .split('\n', Qt::SkipEmptyParts);
    QCOMPARE(blankLines.size(), 2);
    QVERIFY(!blankLines.at(1).mid(QString(prefix + " -t 9.0 ").size()).startsWith(' '));
    QCOMPARE(blankLines.at(0).mid(QString(prefix + " -t 9.1 ").size())
                 + blankLines.at(1).mid(QString(prefix + " -t 9.0 ").size()),
             blanks);

    // The limit is in bytes, and a cut must not separate a surrogate pair.
    const QString wide = 'x' + QString(3000, QChar(0xe4)) + QString(1000, QChar(0x20ac))
                         + QString::fromUcs4(U"\U0001F600").repeated(1000);
    const QStringList wideLines = extensionCommandLines(prefix, 5, wide)
                                      .split('\n', Qt::SkipEmptyParts);
    QString wideReassembled;
    for (int i = 0; i < wideLines.size(); ++i) {
        const QString &line = wideLines.at(i);
        QVERIFY2(line.toUtf8().size() + 1 <= 4096, qPrintable(QString::number(i)));
        QVERIFY(!line.back().isHighSurrogate());
        const QString start = prefix + " -t 5." + QString::number(wideLines.size() - 1 - i) + ' ';
        QVERIFY(line.startsWith(start));
        wideReassembled += line.mid(start.size());
    }
    QCOMPARE(wideReassembled, wide);
}

void DebuggerUnitTests::testCdbImplPipedDumperModules()
{
    const FilePath dumperDir = Core::ICore::resourcePath("debugger");
    const Result<QList<PipedDumperModule>> modules = pipedDumperModules(dumperDir, "cdbbridge");
    if (!modules)
        QFAIL(qPrintable(modules.error()));
    const QStringList names = Utils::transform(*modules, &PipedDumperModule::name);

    // Each module comes after the ones it imports.
    QVERIFY(names.indexOf("utils") < names.indexOf("dumper"));
    QVERIFY(names.indexOf("dumper") < names.indexOf("cdbbridge"));
    QVERIFY(names.contains("qttypes"));
    QVERIFY(!names.contains("gdbbridge"));
    QCOMPARE(modules->first().source, (dumperDir / "utils.py").fileContents().value_or(""));

    QVERIFY(!pipedDumperModules(dumperDir / "nonexistent", "cdbbridge"));

    // A missing set of type dumpers is skipped, a missing bridge is not.
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath partialDir = FilePath::fromString(tempDir.path());
    QVERIFY(partialDir.pathAppended("loadorder_cdbbridge.txt")
                .writeFileContents("utils\nmissingtypes\n***bridge***\n"));
    QVERIFY(partialDir.pathAppended("utils.py").writeFileContents("pass\n"));
    QVERIFY(!pipedDumperModules(partialDir, "cdbbridge"));
    QVERIFY(partialDir.pathAppended("cdbbridge.py").writeFileContents("pass\n"));
    const Result<QList<PipedDumperModule>> partial = pipedDumperModules(partialDir, "cdbbridge");
    if (!partial)
        QFAIL(qPrintable(partial.error()));
    QCOMPARE(Utils::transform(*partial, &PipedDumperModule::name),
             QStringList({"utils", "cdbbridge"}));
}

// A cdb on a device, such as a remote Windows device, reads no files on this host:
// the dumpers travel as source, as to a cdb server.
void DebuggerUnitTests::testCdbImplDeviceCdbGetsPipedDumpers()
{
    CdbImplStartData startData;
    startData.debuggerRunData.command.setExecutable(
        FilePath::fromString("ssh://windows/C:/Debuggers/x64/cdb.exe"));
    startData.dumperScriptsDir = Core::ICore::resourcePath("debugger");
    CdbImpl cdb(startData);
    QStringList written;
    QVERIFY(startCdbStandIn(cdb, &written));

    cdb.setupScripting();
    cdb.handleCdbOutputLine("<qtcreatorcdbext>|R|" + QString::number(cdb.m_nextCommandToken)
                            + R"(|0|script|{msg=["3.12.4 (main) [MSC v.1940 64 bit (AMD64)]"]})");

    const QString sent = written.join('\n');
    QVERIFY(sent.contains("module = types.ModuleType("));
    QVERIFY(!sent.contains("sys.path.insert"));

    cdb.m_shuttingDown = true;
    cdb.m_cdbProc.kill();
    QVERIFY(cdb.m_cdbProc.waitForFinished());
}

// debugpy starts the main script with the run configuration's arguments, in the
// run configuration's working directory: not with the directory as an argument.
void DebuggerUnitTests::testPyDapScriptArguments()
{
    DebuggerRunParameters rp;
    ProcessRunData inferior;
    inferior.command = CommandLine("/usr/bin/python3", {"-u", "main.py", "--name", "two words"});
    inferior.workingDirectory = FilePath("/work");
    rp.setInferior(inferior);
    rp.setInterpreter(FilePath("/usr/bin/python3"));
    rp.setMainScript(FilePath("/src/main.py"));

    const ProcessRunData debugpy = debugpyRunData(rp);

    QCOMPARE(debugpy.workingDirectory, FilePath("/work"));
    QCOMPARE(debugpy.command.executable(), FilePath("/usr/bin/python3"));
    QCOMPARE(debugpy.command.splitArguments(),
             QStringList({"-Xfrozen_modules=off", "-m", "debugpy", "--listen", "127.0.0.1:5679",
                          "--wait-for-client", "/src/main.py", "--name", "two words"}));
}

void DebuggerUnitTests::testPipedDumperScripts()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const FilePath dir = FilePath::fromString(tempDir.path());
    QVERIFY(dir.pathAppended("loadorder_gdbbridge.txt")
                .writeFileContents("utils\nqttypes\n***bridge***\n"));
    QVERIFY(dir.pathAppended("utils.py").writeFileContents("pass\n"));
    QVERIFY(dir.pathAppended("qttypes.py").writeFileContents("pass\n"));
    QVERIFY(dir.pathAppended("gdbbridge.py").writeFileContents("pass\n"));
    const FilePath extra = dir.pathAppended("it's mine.py");
    QVERIFY(extra.writeFileContents("x = 1\n"));

    const Result<PipedDumperScripts> initial
        = pipedDumperScripts(dir, "gdbbridge", extra, DumperPipe::Initial);
    if (!initial)
        QFAIL(qPrintable(initial.error()));
    QVERIFY(initial->extraDumperFileError.isEmpty());
    QCOMPARE(Utils::transform(initial->modules, &PipedDumperModule::name),
             QStringList({"utils", "qttypes", "gdbbridge", "it's mine"}));
    QCOMPARE(Utils::transform(initial->modules, &PipedDumperModule::isTypes),
             QList<bool>({false, true, false, true}));
    QCOMPARE(initial->modules.at(0).file, dir / "utils.py");
    QCOMPARE(initial->modules.at(3).file, extra);
    QCOMPARE(initial->modules.at(3).source, QByteArray("x = 1\n"));

    const Result<PipedDumperScripts> reload
        = pipedDumperScripts(dir, "gdbbridge", extra, DumperPipe::Reload);
    if (!reload)
        QFAIL(qPrintable(reload.error()));
    QCOMPARE(Utils::transform(reload->modules, &PipedDumperModule::name),
             QStringList({"qttypes", "it's mine"}));

    const Result<PipedDumperScripts> noExtra
        = pipedDumperScripts(dir, "gdbbridge", dir / "missing.py", DumperPipe::Initial);
    if (!noExtra)
        QFAIL(qPrintable(noExtra.error()));
    QCOMPARE(noExtra->modules.size(), 3);
    QVERIFY(!pipedDumperScripts(dir / "nonexistent", "gdbbridge", extra, DumperPipe::Initial));

    const QStringList utils
        = pipedDumperStatements(initial->modules.at(0), "gdbbridge", DumperPipe::Initial);
    QCOMPARE(utils.first(), "module = types.ModuleType('utils')");
    QCOMPARE(utils.at(2), "code = bytes.fromhex('706173730a').decode('utf-8')");
    QCOMPARE(utils.last(), "import utils");
    const QStringList bridge
        = pipedDumperStatements(initial->modules.at(2), "gdbbridge", DumperPipe::Initial);
    QCOMPARE(bridge.last(), "sys.modules['gdbbridge'] = module");

    // A quote in a name or path must not end the string literal.
    const QStringList mine
        = pipedDumperStatements(reload->modules.at(1), "gdbbridge", DumperPipe::Reload);
    QCOMPARE(mine.first(),
             "module = sys.modules.get('it\\'s mine') or types.ModuleType('it\\'s mine')");
    QVERIFY(mine.at(1).endsWith("it\\'s mine.py'"));
    QCOMPARE(mine.last(), "sys.modules['it\\'s mine'] = module");
    QCOMPARE(pythonStringLiteral("it's mine"), "'it\\'s mine'");
}

void DebuggerUnitTests::testCdbImplBreakpointInsertCommand()
{
    const auto atLine = [] {
        BreakpointParameters params(BreakpointByFileAndLine);
        params.fileName = FilePath::fromUserInput("C:/src/main.cpp");
        params.textPosition.line = 42;
        return params;
    };
    // cdb takes a file name the way the device the file lives on spells it, so
    // the expected commands carry that spelling rather than a fixed one.
    const QString source = FilePath::fromUserInput("C:/src/main.cpp").nativePath();
    const QString buildSource = FilePath::fromUserInput("X:/buildsrv/main.cpp").nativePath();

    // The plain cases, as cdb spells them.
    BreakpointParameters params = atLine();
    QCOMPARE(breakpointInsertCommand(params, "7", {}),
             QString("bu7 `" + source + ":42`"));

    params.module = "app.exe";
    QCOMPARE(breakpointInsertCommand(params, "7", {}),
             QString("bu7 `app.exe!" + source + ":42`"));

    // Break on a memory address, offered as "Break on Memory Address".
    params = BreakpointParameters(BreakpointByAddress);
    params.address = 0x401000;
    QCOMPARE(breakpointInsertCommand(params, "7", {}), QString("bu7 0x401000"));

    // A watchpoint reads and writes, and a size of its own.
    params = BreakpointParameters(WatchpointAtAddress);
    params.address = 0x401000;
    params.size = 4;
    QCOMPARE(breakpointInsertCommand(params, "7", {}), QString("ba7 r4 0x401000"));

    // Break when a new process is executed: cdb has no such event, so it is a
    // breakpoint on what starts one.
    params = BreakpointParameters(BreakpointAtExec);
    QCOMPARE(breakpointInsertCommand(params, "7", {}),
             QString("bu7 kernel32!CreateProcessW"));

    // Break when "main" starts, and only the first time round.
    params = BreakpointParameters(BreakpointAtMain);
    params.module = "app.exe";
    QCOMPARE(breakpointInsertCommand(params, "7", {}), QString("bu7 /1 app.exe!main"));

    // The thread a breakpoint is restricted to comes before the command.
    params = atLine();
    params.threadSpec = 2;
    QCOMPARE(breakpointInsertCommand(params, "7", {}),
             QString("~2 bu7 `" + source + ":42`"));

    // cdb counts the passes it takes to stop, the view counts the ones to let by.
    params = atLine();
    params.ignoreCount = 3;
    QCOMPARE(breakpointInsertCommand(params, "7", {}),
             QString("bu7 `" + source + ":42` 0n4"));

    // What to run on a hit.
    params = atLine();
    params.command = ".echo here";
    QCOMPARE(breakpointInsertCommand(params, "7", {}),
             QString("bu7 `" + source + ":42` \".echo here\""));

    // The file name cdb matches is the one the inferior was built from, so the
    // source path mapping has to be applied the other way round.
    params = atLine();
    const QList<QPair<QString, QString>> map{{"X:/buildsrv", "C:/src"}};
    QCOMPARE(breakpointInsertCommand(params, "7", map),
             QString("bu7 `" + buildSource + ":42`"));

    // Unless the user asked for the file name alone.
    params.pathUsage = BreakpointUseShortPath;
    QCOMPARE(breakpointInsertCommand(params, "7", map), QString("bu7 `main.cpp:42`"));

    // A function resolved to an address keeps everything but its location.
    params = BreakpointParameters(BreakpointByFunction);
    params.functionName = "runFoo";
    params.ignoreCount = 1;
    QCOMPARE(breakpointInsertCommand(params, "7", {}, "0x401000"),
             QString("bu7 0x401000 0n2"));

    // Nothing cdb could break on.
    QVERIFY(breakpointInsertCommand(BreakpointParameters(BreakpointAtFork), "7", {}).isEmpty());
}

void DebuggerUnitTests::testCdbImplBreakpointModuleScope()
{
    // What gets loaded, spelled the way cdb names a module.
    QCOMPARE(cdbModuleName({FilePath::fromUserInput("C:/build/my-app.exe")}),
             QString("my_app"));
    QCOMPARE(cdbModuleName({FilePath::fromUserInput("C:/build/core.dll")}), QString("core"));

    // An import library is not a module, so the one DLL beside it still counts.
    QCOMPARE(cdbModuleName({FilePath::fromUserInput("C:/build/core.lib"),
                            FilePath::fromUserInput("C:/build/core.dll")}),
             QString("core"));

    // A file built into more than one binary names no single module, and one
    // built into none names nothing either.
    QVERIFY(cdbModuleName({FilePath::fromUserInput("C:/build/a.dll"),
                           FilePath::fromUserInput("C:/build/b.dll")}).isEmpty());
    QVERIFY(cdbModuleName({}).isEmpty());
    QVERIFY(cdbModuleName({FilePath::fromUserInput("C:/build/core.lib")}).isEmpty());

    // A source in several modules names each of them.
    QCOMPARE(cdbModuleNames({FilePath::fromUserInput("C:/build/a.dll"),
                             FilePath::fromUserInput("C:/build/b.lib"),
                             FilePath::fromUserInput("C:/build/b.dll")}),
             QStringList({"a", "b"}));

    // Binaries cdb cannot tell apart are one module, not one each.
    QCOMPARE(cdbModuleNames({FilePath::fromUserInput("C:/build/my-app.exe"),
                             FilePath::fromUserInput("C:/build/my+app.dll")}),
             QStringList("my_app"));

    const auto always = [](const FilePath &) { return QString("core"); };
    BreakpointParameters params(BreakpointByFileAndLine);
    params.fileName = FilePath::fromUserInput("C:/src/main.cpp");
    params.textPosition.line = 42;

    // Without a module cdb resolves the location right away and refuses a
    // breakpoint in a library that has not been loaded yet.
    QCOMPARE(scopedToModule(params, always).module, QString("core"));
    QCOMPARE(breakpointInsertCommand(scopedToModule(params, always), "7", {}),
             QString("bu7 `core!" + params.fileName.nativePath() + ":42`"));

    // What the user asked for wins over what the project says.
    params.module = "other";
    QCOMPARE(scopedToModule(params, always).module, QString("other"));

    // Only a breakpoint by file and line is placed this way.
    BreakpointParameters byFunction(BreakpointByFunction);
    byFunction.functionName = "runFoo";
    QVERIFY(scopedToModule(byFunction, always).module.isEmpty());

    // A session that cannot say, an attach without a project, leaves it alone.
    params.module.clear();
    QVERIFY(scopedToModule(params, {}).module.isEmpty());
}

void DebuggerUnitTests::testCdbImplDisassemblyRange()
{
    // The addresses of what a name matched, taken from cdb's own spelling.
    const QString reply = "00007ffb`842b1000 core!runFoo (void)\n"
                          "00007ffb`842b2000 core!runFoo (int)\n";
    QCOMPARE(symbolAddresses(reply), QList<quint64>({0x7ffb842b1000, 0x7ffb842b2000}));
    QVERIFY(symbolAddresses("Couldn't resolve error at 'core!runFoo'").isEmpty());

    // A name with no address to go by starts the disassembly at the function.
    QCOMPARE(disassemblyRange(0, {0x1000}).start, quint64(0x1000));
    QCOMPARE(disassemblyRange(0, {0x1000}).end, quint64(0x1100));
    QVERIFY(disassemblyRange(0, {}).isEmpty());

    // An address within a function starts at the function: an x86 instruction
    // has no length to find a boundary by, so a window that begins in the
    // middle of one decodes to something that is not the program.
    QCOMPARE(disassemblyRange(0x1040, {0x1000}).start, quint64(0x1000));
    QCOMPARE(disassemblyRange(0x1040, {0x1000}).end, quint64(0x1140));

    // The closest of the overloads below the address is the one it is in.
    QCOMPARE(disassemblyRange(0x2040, {0x1000, 0x2000, 0x3000}).start, quint64(0x2000));

    // Past what fits, the window wins over the start of a long function.
    QCOMPARE(disassemblyRange(0x2000, {0x1000}).start, quint64(0x1f00));

    // A function that begins above the address is not the one it is in, and
    // neither is anything at all when the name could not be resolved.
    QCOMPARE(disassemblyRange(0x1000, {0x2000}).start, quint64(0xf00));
    QCOMPARE(disassemblyRange(0x1000, {}).start, quint64(0xf00));
    QCOMPARE(disassemblyRange(0x1000, {}).end, quint64(0x1100));

    // An address the window reaches below zero from.
    QCOMPARE(disassemblyRange(0x40, {}).start, quint64(0));
}

void DebuggerUnitTests::testCdbImplNormalizedSourceFileName()
{
    const auto missing = [](const QString &) { return false; };
    const auto present = [](const QString &) { return true; };

    // A file that is there is spelled the way it is spelled on disk, which is
    // what normalizedPathName() answers with.
    QCOMPARE(normalizedSourceFileName("c:/src/main.cpp", nullptr, present),
             QString("c:/src/main.cpp"));

    // Without a file to ask, at least the drive letter is the one the editor
    // uses, so that a frame in a source that is not around does not open a
    // second editor for a file another frame named upper case.
    QCOMPARE(normalizedSourceFileName("c:/src/main.cpp", nullptr, missing),
             QString("C:/src/main.cpp"));
    QCOMPARE(normalizedSourceFileName("c:/src/./sub/../main.cpp", nullptr, missing),
             QString("C:/src/main.cpp"));
    QCOMPARE(normalizedSourceFileName("", nullptr, missing), QString());
    QCOMPARE(normalizedSourceFileName("/src/main.cpp", nullptr, missing),
             QString("/src/main.cpp"));

    // Normalizing goes to the file system, so an answer is given once.
    QHash<QString, QString> cache;
    QCOMPARE(normalizedSourceFileName("c:/src/main.cpp", &cache, missing),
             QString("C:/src/main.cpp"));
    QCOMPARE(cache.size(), 1);
    QCOMPARE(normalizedSourceFileName("c:/src/main.cpp", &cache, present),
             QString("C:/src/main.cpp"));
    QCOMPARE(cache.size(), 1);
}

void DebuggerUnitTests::testCdbImplModulesTree()
{
    const auto reply = [](const QString &contents) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString('[' + contents + ']', decoder);
        return data;
    };

    // The extension names a module by its cdb name and its addresses in hex, the
    // modules view reads gdb's names and decimal.
    const GdbMi modules = modulesTree(
        reply(R"({name="tst_inferior",image="C:\\build\\tst_inferior.exe",)"
              R"(start="0x7ff61f3a0000",end="0x7ff61f3affff"},)"
              R"({name="KERNEL32",image="C:\\Windows\\system32\\KERNEL32.DLL",)"
              R"(start="0x7ffb842b0000",end="0x7ffb843edfff",deferred="true"})"));
    QCOMPARE(modules.childCount(), 2);
    QCOMPARE(modules.childAt(0)["modulename"].data(), QString("tst_inferior"));
    QCOMPARE(modules.childAt(0)["modulepath"].data(),
             QString("C:\\build\\tst_inferior.exe"));
    QCOMPARE(modules.childAt(0)["startaddress"].data().toULongLong(),
             quint64(0x7ff61f3a0000));
    QCOMPARE(modules.childAt(0)["endaddress"].data().toULongLong(),
             quint64(0x7ff61f3affff));
    QCOMPARE(modules.childAt(0)["symbolsread"].data(), QString("Yes"));

    // A module whose symbols cdb has not read yet says so.
    QCOMPARE(modules.childAt(1)["symbolsread"].data(), QString("No"));

    // A reply that is not a list of modules is no modules.
    QCOMPARE(modulesTree(reply({})).childCount(), 0);
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi error;
    error.fromString(R"({msg="Unable to list modules"})", decoder);
    QCOMPARE(modulesTree(error).childCount(), 0);
}

void DebuggerUnitTests::testCdbImplSymbolName()
{
    // A function is looked up in the module of the frame it was asked for from,
    // which cdb names without the extension.
    QCOMPARE(cdbSymbolName("tst_inferior.exe", "main"), QString("tst_inferior!main"));
    QCOMPARE(cdbSymbolName("C:\\build\\Qt6Core.DLL", "qt_assert"),
             QString("Qt6Core!qt_assert"));
    QCOMPARE(cdbSymbolName("KERNEL32", "Sleep"), QString("KERNEL32!Sleep"));
    QCOMPARE(cdbSymbolName({}, "main"), QString("*!main"));
}

void DebuggerUnitTests::testCdbImplRegistersTree()
{
    // cdb names a register's type by its width, and Register::guessMissingData()
    // reads the kind off the names gdb uses.
    QCOMPARE(registerTypeName("I64"), QString("int"));
    QCOMPARE(registerTypeName("I8"), QString("int"));
    QCOMPARE(registerTypeName("F80"), QString("float"));
    QCOMPARE(registerTypeName("V128"), QString("vec"));
    QCOMPARE(registerTypeName(""), QString());

    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi reply;
    reply.fromString(R"([{number="0",name="rax",size="8",type="I64",value="0x0"},)"
                     R"({number="1",name="xmm0",size="16",type="V128",value="0x0"}])",
                     decoder);
    const GdbMi registers = registersTree(reply);
    QCOMPARE(registers.childCount(), 2);
    QCOMPARE(registers.childAt(0)["type"].data(), QString("int"));
    QCOMPARE(registers.childAt(1)["type"].data(), QString("vec"));

    // Everything else the view needs is passed on as it was reported.
    QCOMPARE(registers.childAt(0)["name"].data(), QString("rax"));
    QCOMPARE(registers.childAt(0)["size"].data(), QString("8"));
    QCOMPARE(registers.childAt(1)["value"].data(), QString("0x0"));

    // What the kind is read from, with what the register view then makes of it.
    Register reg;
    reg.name = "rax";
    reg.reportedType = registers.childAt(0)["type"].data();
    reg.guessMissingData();
    QCOMPARE(reg.kind, IntegerRegister);
    reg.reportedType = registers.childAt(1)["type"].data();
    reg.kind = UnknownRegister;
    reg.guessMissingData();
    QCOMPARE(reg.kind, VectorRegister);
}

void DebuggerUnitTests::testCdbImplSetParameterArguments()
{
    QCOMPARE(setParameterArguments(true, false),
             QString("setparameter firstChance=1 secondChance=0 maxStackDepth=25"));
    QCOMPARE(setParameterArguments(false, true),
             QString("setparameter firstChance=0 secondChance=1 maxStackDepth=25"));

    // The stack a stop reports is only read as deep as the scan for a native to
    // QML boundary goes, and that one needs 25 frames.
    const QString depth = setParameterArguments(true, true).section("maxStackDepth=", 1, 1);
    bool ok = false;
    QCOMPARE(depth.toInt(&ok), 25);
    QVERIFY(ok);
}

void DebuggerUnitTests::testHiddenLogKeepsHeadMarkerAndTail()
{
    LogWindow log(nullptr);
    log.doOutput();
    QVERIFY(log.combinedContents().contains("confidential"));

    int fed = 0;
    const auto feed = [&](int lines) {
        QString chunk = "~";
        for (int i = 0; i < lines; ++i)
            chunk += QString("LW%1 ").arg(fed++) + QString(90, 'x') + '\n';
        log.showOutput(LogOutput, chunk);
        log.doOutput();
    };
    // 7 MB is past the 4 MB limit of the pending output.
    for (int i = 0; i < 7; ++i)
        feed(10000);

    static const QRegularExpression lineRe("LW(\\d+) ");
    static const QRegularExpression markerRe("\\[\\.\\.\\. (\\d+) lines dropped \\.\\.\\.\\]");
    const auto check = [&](const QString &contents, int maxBlankBlocks = 0) {
        QVERIFY(contents.left(200).contains("Note:"));
        QCOMPARE(contents.count("lines dropped"), 1);
        QVERIFY(contents.contains(QString("LW%1 ").arg(fed - 1)));
        const QRegularExpressionMatch marker = markerRe.match(contents);
        QVERIFY(marker.hasMatch());
        qsizetype kept = 0;
        for (const QRegularExpressionMatch &m : lineRe.globalMatch(contents))
            kept += m.hasMatch();
        const qsizetype total = kept + marker.captured(1).toInt();
        QVERIFY(total >= fed);
        QVERIFY(total <= fed + maxBlankBlocks);
    };
    check(log.combinedContents());
    if (QTest::currentTestFailed())
        return;

    // A second trim adds to the count and leaves one marker.
    for (int i = 0; i < 7; ++i)
        feed(10000);
    check(log.combinedContents());
    if (QTest::currentTestFailed())
        return;

    // Showing the pane lays out what was held back and changes nothing.
    const QString hidden = log.combinedContents();
    log.show();
    QCOMPARE(log.combinedContents(), hidden);
    const QList<QPlainTextEdit *> panes = log.findChildren<QPlainTextEdit *>();
    QVERIFY(Utils::anyOf(panes, [&](QPlainTextEdit *p) { return p->toPlainText() == hidden; }));

    // A shown pane trims at 100000 blocks, which keeps the head and one marker as well.
    // Each appended batch ends in a newline, which leaves a blank block behind.
    for (int i = 0; i < 12; ++i)
        feed(10000);
    check(log.combinedContents(), 12);
}

void DebuggerUnitTests::testHiddenLogHeadEndingAtTheLimit()
{
    LogWindow log(nullptr);
    log.doOutput();
    log.clearContents();

    // The first line break of the empty pane is at the 64 KB limit of the head.
    // The output gets a channel character in front of every line, and lines are cut at 30000.
    log.showOutput(LogOutput,
                   "~" + QString(19999, 'h') + '\n' + QString(20000, 'h') + '\n'
                       + QString(25530, 'h') + "\nrest\n");
    log.doOutput();

    int fed = 0;
    for (int i = 0; i < 7; ++i) {
        QString chunk = "~";
        for (int j = 0; j < 10000; ++j)
            chunk += QString("LW%1 ").arg(fed++) + QString(90, 'x') + '\n';
        log.showOutput(LogOutput, chunk);
        log.doOutput();
    }

    const QString contents = log.combinedContents();
    QVERIFY(contents.contains("lines dropped"));
    QVERIFY(contents.contains(QString("LW%1 ").arg(fed - 1)));
}

// A session without a build configuration - an attach, or a foreign debug
// adapter - has none, and the debugger's own path stands in for one.
void DebuggerUnitTests::testMapsAnEmptyFileNameToNothing()
{
    Kit *kit = KitManager::defaultKit();
    QVERIFY(kit);

    const std::unique_ptr<RunControl> runControl(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    runControl->setKit(kit);
    const DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl.get());
    if (rp.buildDirectory().isEmpty())
        QSKIP("The kit has no debugger to stand in for a build directory.");

    // What a stack frame that names no file would otherwise be opened from.
    QVERIFY(rp.mapToProjectPath({}).isEmpty());
}

void DebuggerUnitTests::testFindsASourceFileOnTheDebuggerDevice()
{
    Kit *kit = KitManager::defaultKit();
    QVERIFY(kit);

    const std::unique_ptr<RunControl> runControl(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    runControl->setKit(kit);
    const DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl.get());

    const bool wasOn = commonSettings().lookUpSourcesOnDebuggerDevice();
    commonSettings().lookUpSourcesOnDebuggerDevice.setValue(true);
    const QScopeGuard restore(
        [wasOn] { commonSettings().lookUpSourcesOnDebuggerDevice.setValue(wasOn); });

    // The debugger binary itself is the one file the debugger's device is
    // known to have, so it stands in for a source only that device can see.
    const FilePath debugger = rp.debugger().command.executable();
    const FilePath dir = debugger.parentDir();
    if (!debugger.isReadableFile() || dir.fileName().isEmpty())
        QSKIP("The kit has no readable debugger below a named directory.");

    QCOMPARE(rp.findOnDebuggerDevice(debugger.path()), debugger);

    const QString viaParent = dir.path() + "/../" + dir.fileName() + "/" + debugger.fileName();
    QCOMPARE(rp.findOnDebuggerDevice(viaParent), debugger);

    // A relative name is rejected outright, and the only way to tell that
    // from failing the readability probe is to name a file that does exist
    // where a relative name would be resolved.
    const FilePaths here = FilePath::currentWorkingPath().dirEntries(DirFilterFlag::Files);
    if (here.isEmpty())
        QSKIP("The current directory has no file to name relatively.");
    QVERIFY(rp.findOnDebuggerDevice(here.first().fileName()).isEmpty());

    // Turning the lookup off has to reach both routes, so it sits in the one
    // place they share rather than in either engine's cleanupFullName().
    commonSettings().lookUpSourcesOnDebuggerDevice.setValue(false);
    QVERIFY(rp.findOnDebuggerDevice(debugger.path()).isEmpty());
}

void DebuggerUnitTests::testCdbSourcePathMapping()
{
    const QList<QPair<QString, QString>> native{{"X:\\buildsrv", "C:\\src"}};
    QCOMPARE(cdbSourcePathMapping("C:/src/foo.cpp", native, SourceToDebugger),
             QString("X:\\buildsrv/foo.cpp"));
    QCOMPARE(cdbSourcePathMapping("X:/buildsrv/foo.cpp", native, DebuggerToSource),
             QString("C:\\src/foo.cpp"));

    const QList<QPair<QString, QString>> portable{{"X:/buildsrv", "C:/src"}};
    QCOMPARE(cdbSourcePathMapping("C:\\src\\foo.cpp", portable, SourceToDebugger),
             QString("X:/buildsrv\\foo.cpp"));

    QCOMPARE(cdbSourcePathMapping("c:/SRC/foo.cpp", native, SourceToDebugger),
             QString("X:\\buildsrv/foo.cpp"));

    QCOMPARE(cdbSourcePathMapping("C:/srcery/foo.cpp", native, SourceToDebugger),
             QString("C:/srcery/foo.cpp"));

    QCOMPARE(cdbSourcePathMapping("C:/src/foo.cpp", {}, SourceToDebugger),
             QString("C:/src/foo.cpp"));
}

void DebuggerUnitTests::testMappedSourcePath()
{
    // The prebuilt Qt names its sources like this, and the built-in guess for
    // its build path is spelled in lower case.
    const QString reported = "C:/Users/qt/work/qt/qtbase/src/corelib/text/qbytearray.cpp";
    const QList<QPair<QString, QString>> qt{{"c:/users/qt/work/qt", "C:/Qt/6.12.0/Src"}};
    QCOMPARE(mappedSourcePath(qt, reported, true),
             QString("C:/Qt/6.12.0/Src/qtbase/src/corelib/text/qbytearray.cpp"));
    QCOMPARE(mappedSourcePath(qt, "C:/Qt/6.12.0/Src/qtbase/x.cpp", false),
             QString("c:/users/qt/work/qt/qtbase/x.cpp"));
    QCOMPARE(mappedSourcePath(qt, "C:/Users/qt/work/qtbase/x.cpp", true),
             QString("C:/Users/qt/work/qtbase/x.cpp"));

    const QList<QPair<QString, QString>> build{{"/build/src", "/home/me/src"}};
    QCOMPARE(mappedSourcePath(build, "/build/src/foo.cpp", true), QString("/home/me/src/foo.cpp"));
    QCOMPARE(mappedSourcePath(build, "/build/src", true), QString("/home/me/src"));
    QCOMPARE(mappedSourcePath(build, "/Build/src/foo.cpp", true), QString("/Build/src/foo.cpp"));
    QCOMPARE(mappedSourcePath(build, "/build/srcery/foo.cpp", true),
             QString("/build/srcery/foo.cpp"));

    const QList<QPair<QString, QString>> unsetTarget{{"/build/src", ""}};
    QCOMPARE(mappedSourcePath(unsetTarget, "/home/me/foo.cpp", false),
             QString("/home/me/foo.cpp"));

    const QList<QPair<QString, QString>> root{{"/", "/sysroot"}};
    QCOMPARE(mappedSourcePath(root, "/usr/foo.cpp", true), QString("/sysroot/usr/foo.cpp"));
}

static const char noWindowsTestDevice[]
    = "Set QTC_SSH_TEST_WIN_HOST (and _USER/_PORT/_KEYFILE) to a Windows-over-SSH host, "
      "and load the Remote plugin.";

// Registers a device for the Windows-over-SSH test host, if there is one.
static IDevicePtr addWindowsTestDevice()
{
    const SshParameters params = SshTest::getParameters("WIN");
    if (!SshTest::hasVariantHost("WIN") || !SshTest::checkParameters(params))
        return {};
    IDeviceFactory *factory
        = Utils::findOrDefault(IDeviceFactory::allDeviceFactories(), [](IDeviceFactory *f) {
              return f->deviceType() == Id("GenericWindowsOsType");
          });
    if (!factory)
        return {};

    const IDevicePtr device = factory->construct();
    QTC_ASSERT(device, return {});
    device->sshParametersAspectContainer().setSshParameters(params);
    DeviceManager::addDevice(device);
    return device;
}

static bool connectToDevice(const IDevicePtr &device)
{
    QEventLoop loop;
    QTimer::singleShot(60 * 1000, &loop, [&loop] { loop.exit(1); });
    device->tryToConnect(Continuation<>(&loop, [&loop](const Result<> &res) {
        loop.exit(res ? 0 : 1);
    }));
    return loop.exec() == 0;
}

// A kit that builds on the host and runs on a Windows device keeps the cdb chosen
// from that device: fixing the kit, as at each start, does not set it back.
void DebuggerUnitTests::testKitKeepsDebuggerOfRunDevice()
{
    IDeviceFactory *factory
        = Utils::findOrDefault(IDeviceFactory::allDeviceFactories(), [](IDeviceFactory *f) {
              return f->deviceType() == Id("GenericWindowsOsType");
          });
    if (!factory)
        QSKIP("Needs the Windows device: load the Remote plugin.");
    const IDevicePtr device = factory->construct();
    QVERIFY(device);
    DeviceManager::addDevice(device);
    const auto removeDevice = qScopeGuard([id = device->id()] { DeviceManager::removeDevice(id); });

    DebuggerItem cdb;
    cdb.createId();
    cdb.setUnexpandedDisplayName("cdb on the device");
    cdb.setEngineType(CdbEngineType);
    cdb.setCommand(device->rootPath().withNewPath("C:/Debuggers/x64/cdb.exe"));
    const QVariant cdbId = DebuggerItemManager::registerDebugger(cdb);
    const auto deregister = qScopeGuard([cdbId] { DebuggerItemManager::deregisterDebugger(cdbId); });

    Kit kit;
    BuildDeviceKitAspect::setDevice(&kit, DeviceManager::defaultDesktopDevice());
    RunDeviceTypeKitAspect::setDeviceTypeId(&kit, device->type());
    RunDeviceKitAspect::setDevice(&kit, device);
    DebuggerKitAspect::setDebugger(&kit, cdbId);

    kit.fix();

    QCOMPARE(DebuggerKitAspect::debugger(&kit).id(), cdbId);
}

void DebuggerUnitTests::testCdbBreakpointFileName()
{
    BreakpointParameters params(BreakpointByFileAndLine);
    params.fileName = FilePath::fromUserInput("C:/src/foo.cpp");
    params.textPosition.line = 42;

    const QList<QPair<QString, QString>> mapping{{"X:/buildsrv", "C:/src"}};
    const QString mapped = HostOsInfo::isWindowsHost() ? QString("X:\\buildsrv\\foo.cpp")
                                                       : QString("X:/buildsrv/foo.cpp");
    QCOMPARE(breakpointInsertCommand(params, "100000", mapping),
             QString("bu100000 `%1:42`").arg(mapped));

    // What reaches cdb is spelled the way the file's own device spells it,
    // which is not necessarily the way the host does.
    const QString unmapped = HostOsInfo::isWindowsHost() ? QString("C:\\src\\foo.cpp")
                                                         : QString("C:/src/foo.cpp");
    QCOMPARE(breakpointInsertCommand(params, "100000", {}),
             QString("bu100000 `%1:42`").arg(unmapped));

    // A short path takes part in no mapping at all.
    params.pathUsage = BreakpointUseShortPath;
    QCOMPARE(breakpointInsertCommand(params, "100000", mapping),
             QString("bu100000 `foo.cpp:42`"));
}

void DebuggerUnitTests::testCdbEnvironmentScript()
{
    const Environment device({"SystemRoot=C:\\Windows", "KEPT=1", "UNSET=2", "DISABLED=3",
                              "LONGKEPT=" + QString(9000, 'x')},
                             OsTypeWindows);
    Environment env = device;
    env.unset("UNSET");
    env.set("DISABLED", "3", false);
    env.set("QUOTED", "\"C:\\Program Files\";a&b|c<d>e(f)^");
    env.set("PERCENT", "50%");
    env.set("NEWLINE", "a\nb");
    env.set("LONG", QString(5000, '('));

    QStringList skipped;
    const CommandLine cdb(FilePath::fromParts(u"ssh", u"somehost", u"C:/dbg/cdb.exe"),
                          "-cf \"C:\\R&D 50%\\init.cmd\"", CommandLine::Raw);
    const Result<QByteArray> scriptResult = cdbEnvironmentScript(env, device, {}, cdb, &skipped);
    QVERIFY(scriptResult);
    const QByteArray script = *scriptResult;
    // A variable the device has already is inherited, even one too long to be set.
    QVERIFY(!script.contains("KEPT"));
    QVERIFY(script.contains("set UNSET=\r\n"));
    QVERIFY(script.contains("set DISABLED=\r\n"));
    QVERIFY(script.contains("set PERCENT=50%%\r\n"));
    QVERIFY(script.contains("set QUOTED=^\"C:\\Program Files^\";a^&b^|c^<d^>e^(f^)^^\r\n"));
    QVERIFY(!script.contains("NEWLINE"));
    QVERIFY(!script.contains("LONG"));
    QCOMPARE(skipped, QStringList({"LONG", "NEWLINE"}));
    // cdb runs last, after the code page is restored, from a line read before that.
    QVERIFY(script.contains(QByteArray("set QTC_CDB=^\"" + cdb.executable().nativePath().toUtf8()
                                       + "^\" -cf ^\"C:\\R^&D 50%%\\init.cmd^\"\r\n")));
    QVERIFY(script.endsWith("\"%QTC_CHCP%\" %QTC_OLD_CP% > nul\r\n"
                            "set QTC_CHCP=\r\nset QTC_OLD_CP=\r\n"
                            "set \"QTC_CDB=\" & %QTC_CDB%\r\n"));

    // A cdb command line that cmd.exe cannot take is an error, not a skipped variable.
    const CommandLine longCdb(cdb.executable(), QString(5000, '('), CommandLine::Raw);
    QVERIFY(!cdbEnvironmentScript(env, device, {}, longCdb));
    const CommandLine brokenCdb(cdb.executable(), "a\nb", CommandLine::Raw);
    QVERIFY(!cdbEnvironmentScript(env, device, {}, brokenCdb));

    // The default shell of the device parses the command line before cmd.exe does.
    const FilePath scriptDir = FilePath::fromParts(u"ssh", u"somehost", u"C:/Users/A B/Temp");
    const FilePath cmdExe = scriptDir.withNewPath("C:/Windows/System32/cmd.exe");
    const Result<CommandLine> command = cdbDeviceCommandLine(scriptDir / "x.cmd", cmdExe);
    QVERIFY(command);
    QCOMPARE(command->executable(), cmdExe);
    QCOMPARE(command->arguments(),
             "/d /v:off /c \"" + (scriptDir / "x.cmd").nativePath() + '"');
    QVERIFY(!cdbDeviceCommandLine(scriptDir.withNewPath("C:/R&D/x.cmd"), cmdExe));
    // PowerShell expands a '$' in a double-quoted string.
    QVERIFY(!cdbDeviceCommandLine(scriptDir.withNewPath("C:/Users/svc$x/x.cmd"), cmdExe));

    const Environment withTemp({"TEMP=C:\\Users\\A B\\AppData\\Local\\Temp"}, OsTypeWindows);
    QCOMPARE(cdbScriptDir(cdb.executable(), withTemp),
             cdb.executable().withNewPath("C:/Users/A B/AppData/Local/Temp"));
    QVERIFY(cdbScriptDir(cdb.executable(), Environment(OsTypeWindows)).isEmpty());
    // The script then goes next to the inferior.
    const Environment withSpecialTemp({"TEMP=C:\\Users\\R&D\\AppData\\Local\\Temp"},
                                      OsTypeWindows);
    QVERIFY(cdbScriptDir(cdb.executable(), withSpecialTemp).isEmpty());

    // cmd.exe ignores the case of a key, a host-typed env does not.
    const Environment windowsDevice({"SystemRoot=C:\\Windows", "Path=C:\\Windows"},
                                    OsTypeWindows);
    Environment linuxEnv(OsTypeLinux);
    linuxEnv.set("SYSTEMROOT", "C:\\Windows");
    for (const QString &path : {QString("C:\\Qt\\bin"), QString("C:\\Windows")}) {
        linuxEnv.set("PATH", path);
        const Result<QByteArray> linuxScript
            = cdbEnvironmentScript(linuxEnv, windowsDevice, {}, {});
        QVERIFY(linuxScript);
        const QStringList lines = QString::fromUtf8(*linuxScript).split("\r\n");
        const QStringList pathLines = Utils::filtered(lines, [](const QString &line) {
            return line.startsWith("set PATH=", Qt::CaseInsensitive);
        });
        // With the value of the device, PATH is inherited from Path.
        QCOMPARE(pathLines, path == windowsDevice.value("Path") ? QStringList()
                                                                : QStringList("set PATH=" + path));
    }

    // A staged script that cmd.exe cannot be pointed at is removed again.
    QTemporaryDir stageDir;
    QVERIFY(stageDir.isValid());
    const FilePath specialDir = FilePath::fromString(stageDir.path()) / "R&D";
    QVERIFY(specialDir.ensureWritableDir());
    const FilePath staged = specialDir / "x.cmd";
    const Result<CdbDeviceStart> refused = cdbDeviceStart(
        cdb, env, device, {}, [&staged](const QByteArray &contents, const FilePath &) {
            return staged.writeFileContents(contents).transform([&staged](qint64) {
                return staged;
            });
        });
    QVERIFY(!refused);
    QVERIFY(specialDir.exists());
    QVERIFY(!staged.exists());

    // A run environment that was not built on the one of the device only adds to it.
    Environment additions(OsTypeWindows);
    additions.set("QT_LOGGING_TO_CONSOLE", "0");
    const Result<QByteArray> additionsScript = cdbEnvironmentScript(additions, device, {}, {});
    QVERIFY(additionsScript);
    QVERIFY(additionsScript->contains("set QT_LOGGING_TO_CONSOLE=0\r\n"));
    QVERIFY(!additionsScript->contains("set SystemRoot="));
    QVERIFY(!additionsScript->contains("set KEPT="));
    // Prepending to PATH keeps the entries of the device, whatever the case of the key.
    Environment pathAdditions(OsTypeWindows);
    pathAdditions.prependOrSet("PATH", "C:\\Qt\\bin");
    const Result<QByteArray> pathScript
        = cdbEnvironmentScript(pathAdditions, windowsDevice, {}, {});
    QVERIFY(pathScript);
    const QStringList pathScriptLines = Utils::filtered(
        QString::fromUtf8(*pathScript).split("\r\n"),
        [](const QString &line) { return line.startsWith("set PATH=", Qt::CaseInsensitive); });
    QCOMPARE(pathScriptLines, QStringList("set Path=C:\\Qt\\bin;C:\\Windows"));
}

// The batch file holds up in a real cmd.exe, run the way a cdb on a device is.
void DebuggerUnitTests::testCdbEnvironmentScriptOnDevice()
{
    const IDevicePtr device = addWindowsTestDevice();
    if (!device)
        QSKIP(noWindowsTestDevice);
    const QScopeGuard cleanup([id = device->id()] { DeviceManager::removeDevice(id); });
    QVERIFY2(connectToDevice(device), "Cannot connect to the device.");

    const FilePath root = device->rootPath();
    const Environment deviceEnvironment = root.deviceEnvironment();
    QVERIFY(deviceEnvironment.hasKey("USERNAME"));
    QVERIFY(deviceEnvironment.hasKey("COMPUTERNAME"));
    const FilePath tempDir
        = root.withNewPath(FilePath::fromUserInput(deviceEnvironment.value("TEMP")).path());
    QVERIFY(tempDir.isDir());

    Environment env = deviceEnvironment;
    env.set("QTC_TEST_PERCENT", "100% sure %NOPE");
    env.set("QTC_TEST_BANG", "a!PATH!b");
    env.set("QTC_TEST_META", "\"C:\\Program Files\";\"a&b|c<d>e(f)^");
    env.set("QTC_TEST_UMLAUT", QString::fromUtf8("Gr\xc3\xbc\xc3\x9f" "e"));
    const QString quotedPathEntry = "\"C:\\Qtc Test;Dir\"";
    // Without System32, which the restoring chcp in the batch file must not depend on.
    env.set("PATH", quotedPathEntry);
    env.unset("USERNAME");
    env.set("COMPUTERNAME", deviceEnvironment.value("COMPUTERNAME"), false);
    const FilePath workDir = tempDir / "qtc a&b";
    QVERIFY(workDir.ensureWritableDir());
    const QScopeGuard removeWorkDir([workDir] { workDir.removeRecursively(); });

    // The stand-in for cdb gets an argument that is not safe in cmd.exe and not ASCII.
    // The commands after it run in the batch file, once the code page is restored.
    const FilePath cmdExe = root.findCmdExe(deviceEnvironment);
    const QString launchArgs = QString::fromUtf8("/d /c echo \"QTC_ARG=a&b \xc3\xbc\"")
                               + " & set & cd & "
                               + cmdExe.parentDir().pathAppended("chcp.com").nativePath();
    const CommandLine launch(cmdExe, launchArgs, CommandLine::Raw);
    // An ssh session may well be in 65001 already. Start from another code page, which
    // the batch file has to switch away from and back to.
    const Result<QByteArray> contents = cdbEnvironmentScript(env, deviceEnvironment, workDir,
                                                             launch);
    QVERIFY(contents);
    const FilePath script = tempDir / "qtc-cdb-environment-test.cmd";
    QVERIFY(script.writeFileContents("@chcp 850 > nul\r\n@chcp\r\n" + *contents));
    const QScopeGuard removeScript([script] { script.removeFile(); });

    const Result<CommandLine> command = cdbDeviceCommandLine(script, cmdExe);
    QVERIFY(command);
    Process cmd;
    cmd.setCommand(*command);
    cmd.runBlocking(std::chrono::seconds(60));
    QCOMPARE(cmd.result(), ProcessResult::FinishedWithSuccess);
    const QStringList lines = cmd.cleanedStdOut().split('\n', Qt::SkipEmptyParts);
    QVERIFY(lines.contains("QTC_TEST_PERCENT=100% sure %NOPE"));
    QVERIFY(lines.contains("QTC_TEST_BANG=a!PATH!b"));
    QVERIFY(lines.contains("QTC_TEST_META=\"C:\\Program Files\";\"a&b|c<d>e(f)^"));
    // Read in 65001 and printed in 850. Read in 850, the UTF-8 bytes would come back as they are.
    QVERIFY(cmd.rawStdOut().contains("QTC_TEST_UMLAUT=Gr\x81\xe1" "e\r\n"));
    QVERIFY(cmd.rawStdOut().contains("\"QTC_ARG=a&b \x81\""));
    static const QRegularExpression codePageLine(": *\\d+\\.?$");
    const QStringList codePages = Utils::filtered(lines, [](const QString &line) {
        return !line.contains('=') && codePageLine.match(line).hasMatch();
    });
    QCOMPARE(codePages.size(), 2);
    QCOMPARE(codePages.at(0), codePages.at(1));
    const auto isSet = [&lines](const QString &key) {
        return Utils::anyOf(lines, [key](const QString &line) {
            return line.startsWith(key + '=', Qt::CaseInsensitive);
        });
    };
    QVERIFY(!isSet("USERNAME"));
    QVERIFY(!isSet("COMPUTERNAME"));
    QVERIFY(!isSet("QTC_CDB"));
    QVERIFY(!isSet("QTC_CHCP"));
    QVERIFY(lines.contains("PATH=" + quotedPathEntry, Qt::CaseInsensitive));
    QVERIFY(lines.contains(workDir.nativePath(), Qt::CaseInsensitive));
}

static QByteArray debugStrings(const QStringList &strings)
{
    QByteArray result;
    for (const QString &string : strings)
        result += string.toUtf8() + '\0';
    return result;
}

void DebuggerUnitTests::testQtBuildSourceRoots_data()
{
    QTest::addColumn<QByteArray>("blob");
    QTest::addColumn<QStringList>("roots");

    QTest::newRow("empty") << QByteArray() << QStringList();

    QTest::newRow("no marker")
        << debugStrings({"/usr/include/stdio.h", "int"}) << QStringList();

    QTest::newRow("one root")
        << debugStrings({"/home/qt/work/qt/qtbase/src/corelib/global/qglobal.h"})
        << QStringList{"/home/qt/work/qt"};

    QTest::newRow("directory only")
        << debugStrings({"/opt/src/qt/qtbase/src/corelib/global"})
        << QStringList{"/opt/src/qt"};

    QTest::newRow("two roots")
        << debugStrings({"/build/a/qtbase/src/corelib/kernel/qobject.cpp",
                         "/build/b/qtbase/src/gui/kernel/qwindow.cpp"})
        << QStringList{"/build/a", "/build/b"};

    QTest::newRow("same root twice")
        << debugStrings({"/build/a/qtbase/src/corelib/kernel/qobject.cpp",
                         "/build/a/qtbase/src/gui/kernel/qwindow.cpp"})
        << QStringList{"/build/a"};

    QTest::newRow("relative path")
        << debugStrings({"../../qtbase/src/corelib/global/qglobal.h"}) << QStringList();

    QTest::newRow("empty root")
        << debugStrings({"/qtbase/src/corelib/global/qglobal.h"}) << QStringList();

    QTest::newRow("marker in a neighbor string")
        << debugStrings({"/build/a", "/qtbase/src/corelib"}) << QStringList();

    QTest::newRow("drive letter")
        << debugStrings({"C:/Users/qt/work/qt/qtbase/src/corelib/global/qglobal.cpp"})
        << QStringList{"C:/Users/qt/work/qt"};

    QTest::newRow("drive root")
        << debugStrings({"c:/qtbase/src/corelib/global/qglobal.cpp"}) << QStringList();

    QTest::newRow("no drive letter")
        << debugStrings({"1:/qt/qtbase/src/corelib/global/qglobal.cpp",
                         "C:qt/qtbase/src/corelib/global/qglobal.cpp"})
        << QStringList();
}

void DebuggerUnitTests::testQtBuildSourceRoots()
{
    QFETCH(QByteArray, blob);
    QFETCH(QStringList, roots);

    QCOMPARE(qtBuildSourceRoots(blob), roots);
}

static QByteArray le32(quint32 value)
{
    QByteArray result(4, '\0');
    qToLittleEndian(value, result.data());
    return result;
}

// A PDB with just an info stream and a string table, whose blocks are out of
// order so that they have to be gathered, and partly consecutive.
static QByteArray fakePdb(const QByteArray &strings)
{
    const int blockSize = 512;
    const QByteArray streamNames("/LinkInfo\0/names\0", 17);
    QByteArray info(28, '\0'); // Version, signature, age, GUID.
    info += le32(streamNames.size()) + streamNames;
    info += le32(2) + le32(4);          // Entries, capacity.
    info += le32(1) + le32(0b11);       // Present buckets.
    info += le32(0);                    // Deleted buckets.
    info += le32(0) + le32(0);          // "/LinkInfo" is stream 0.
    info += le32(10) + le32(2);         // "/names" is stream 2.

    const QByteArray names = le32(0xeffeeffe) + le32(1) + le32(strings.size()) + strings
                             + le32(0);
    const QList<quint32> namesBlocks = {7, 5, 6};

    QByteArray directory = le32(3) + le32(0) + le32(info.size()) + le32(names.size());
    directory += le32(4);
    for (const quint32 block : namesBlocks)
        directory += le32(block);

    QList<QByteArray> blocks(8, QByteArray(blockSize, '\0'));
    const auto put = [&blocks](int block, const QByteArray &data) {
        blocks[block].replace(0, data.size(), data);
    };
    QByteArray super("Microsoft C/C++ MSF 7.00\r\n\x1a" "DS\0\0\0", 32);
    super += le32(blockSize) + le32(1) + le32(blocks.size()) + le32(directory.size());
    super += le32(0) + le32(2);
    put(0, super);
    put(2, le32(3));
    put(3, directory);
    put(4, info);
    for (int i = 0; i < namesBlocks.size(); ++i)
        put(namesBlocks.at(i), names.mid(i * blockSize, blockSize));
    return blocks.join();
}

void DebuggerUnitTests::testPdbSourceFileNames()
{
    QStringList files{"", "C:\\Users\\qt\\work\\qt\\qtbase\\src\\corelib\\global\\qglobal.cpp"};
    for (int i = 0; i < 25; ++i)
        files << QString("C:\\Users\\qt\\work\\qt\\qtbase_build\\gen\\file%1.h").arg(i);
    const QByteArray strings = debugStrings(files);
    // The string table has to take all three of its blocks.
    QVERIFY(strings.size() + 16 > 2 * 512 && strings.size() + 16 <= 3 * 512);

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const FilePath pdb = FilePath::fromString(tmp.path()) / "Qt6Core.pdb";
    const QByteArray contents = fakePdb(strings);

    QVERIFY(pdb.writeFileContents(contents));
    QCOMPARE(pdbSourceFileNames(pdb), strings);
    QCOMPARE(qtBuildSourceRoots(pdbSourceFileNames(pdb).replace('\\', '/')),
             QStringList{"C:/Users/qt/work/qt"});

    // Anything but an intact PDB yields nothing.
    QVERIFY(pdb.writeFileContents(contents.first(4 * 512)));
    QCOMPARE(pdbSourceFileNames(pdb), QByteArray());

    QByteArray noMagic = contents;
    noMagic[0] = 'm';
    QVERIFY(pdb.writeFileContents(noMagic));
    QCOMPARE(pdbSourceFileNames(pdb), QByteArray());

    QByteArray badBlock = contents;
    qToLittleEndian<quint32>(100, badBlock.data() + 3 * 512 + 20);
    QVERIFY(pdb.writeFileContents(badBlock));
    QCOMPARE(pdbSourceFileNames(pdb), QByteArray());
}

struct FakeSection
{
    QByteArray name;
    QByteArray data;
    QByteArray padding;
};

// A PE file without optional header whose sections all have long names, which
// makes it need a string table. lld puts the names of the symbols first.
static QByteArray fakePe(const QList<FakeSection> &sections, qsizetype symbolNames = 0)
{
    QByteArray dos(64, '\0');
    dos[0] = 'M';
    dos[1] = 'Z';
    qToLittleEndian<quint32>(dos.size(), dos.data() + 0x3c);

    const int tableStart = dos.size() + 24;
    qsizetype dataStart = tableStart + sections.size() * 40;
    QByteArray table;
    QByteArray data;
    QByteArray names = le32(0) + QByteArray(symbolNames, 's');
    for (const FakeSection &section : sections) {
        QByteArray entry = "/" + QByteArray::number(names.size());
        entry.resize(8, '\0');
        names += section.name + '\0';
        entry += le32(section.data.size()) + le32(0);
        entry += le32(section.data.size() + section.padding.size());
        entry += le32(dataStart + data.size()) + QByteArray(16, '\0');
        table += entry;
        data += section.data + section.padding;
    }
    qToLittleEndian<quint32>(names.size(), names.data());

    QByteArray header = QByteArray("PE\0\0", 4) + QByteArray(20, '\0');
    qToLittleEndian<quint16>(0x8664, header.data() + 4);
    qToLittleEndian<quint16>(sections.size(), header.data() + 6);
    qToLittleEndian<quint32>(dataStart + data.size(), header.data() + 12);
    return dos + header + table + data + names;
}

void DebuggerUnitTests::testPeDebugStrings()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const FilePath dir = FilePath::fromString(tmp.path());
    const FilePath library = dir / "Qt6Core.dll";
    const FilePath companion = dir / "Qt6Core.debug";

    const QByteArray str = debugStrings({"C:/Users/qt/work/qt/qtbase/src/corelib/io"});
    const QByteArray lineStr = debugStrings({"C:\\Users\\qt\\work\\qt\\qtbase_build",
                                             "D:/qt/qtbase/src/corelib/qglobal.cpp"});
    // Past the end of the data, the padding up to the file alignment is no string.
    const QByteArray padding("/padding/qtbase/src/", 20);
    const QStringList roots{"C:/Users/qt/work/qt", "D:/qt"};

    QVERIFY(companion.writeFileContents(fakePe({{".debug_str", str, padding},
                                                {".debug_line_str", lineStr, padding}},
                                               512 * 1024)));
    QCOMPARE(qtBuildSourceRoots(peDebugStrings(companion).replace('\\', '/')), roots);

    // A stripped library leads to its companion.
    QVERIFY(library.writeFileContents(
        fakePe({{".text", "code", {}},
                {".gnu_debuglink", QByteArray("Qt6Core.debug\0\0\0", 16) + le32(0), {}}})));
    QCOMPARE(qtBuildSourceRoots(peDebugStrings(library).replace('\\', '/')), roots);

    QVERIFY(companion.removeFile());
    QCOMPARE(qtBuildSourceRoots(peDebugStrings(library)), QStringList());

    QVERIFY(library.writeFileContents(str));
    QCOMPARE(peDebugStrings(library), QByteArray(1, '\0'));
}

// The PDB of a Qt on a Windows device is read through the device's file access,
// piecewise at the offsets of its blocks.
void DebuggerUnitTests::testPdbSourceFileNamesOnDevice()
{
    const IDevicePtr device = addWindowsTestDevice();
    if (!device)
        QSKIP(noWindowsTestDevice);
    const QScopeGuard cleanup([id = device->id()] { DeviceManager::removeDevice(id); });
    QVERIFY2(connectToDevice(device), "Cannot connect to the device.");

    FilePath pdb;
    const FilePath qtRoot = device->rootPath().withNewPath("C:/Qt");
    const DirFilterFlags dirs = DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot;
    for (const FilePath &version : qtRoot.dirEntries(dirs)) {
        for (const FilePath &qt : version.dirEntries(FileFilter({"msvc*"}, dirs))) {
            if ((qt / "bin/Qt6Core.pdb").isReadableFile())
                pdb = qt / "bin/Qt6Core.pdb";
        }
    }
    if (pdb.isEmpty())
        QSKIP("The device has no MSVC Qt with a Qt6Core.pdb below C:/Qt.");

    QElapsedTimer timer;
    timer.start();
    const QByteArray names = pdbSourceFileNames(pdb);
    qDebug() << "Read the string table of" << pdb.toUserOutput() << "in" << timer.elapsed()
             << "ms:" << names.size() << "bytes";
    QVERIFY(!qtBuildSourceRoots(QByteArray(names).replace('\\', '/')).isEmpty());
}

void DebuggerUnitTests::testDebugInfoDirectory()
{
    DebuggerRunParameters rp;

    // Without a location of its own, gdb's default is used, whether or not the
    // parameters were enriched.
    QCOMPARE(debugInfoDirectory(rp), FilePath::fromString("/usr/lib/debug"));

    rp.setSysRoot(FilePath::fromString("/sysroots/target"));
    QCOMPARE(debugInfoDirectory(rp), FilePath::fromString("/sysroots/target/usr/lib/debug"));

    rp.setDebugInfoLocation(FilePath::fromString("/elsewhere/debug"));
    QCOMPARE(debugInfoDirectory(rp), FilePath::fromString("/elsewhere/debug"));
}

void DebuggerUnitTests::testDebugInfoFile()
{
    if (HostOsInfo::isWindowsHost()) {
        QSKIP("The lookup is for ELF binaries, and the debug file directory candidate "
              "cannot be built from a path carrying a drive letter.");
    }

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const FilePath root = FilePath::fromString(tmp.path());
    const FilePath libDir = root / "lib";
    const FilePath library = libDir / "libQt6Core.so.6";
    const FilePath debugInfoDir = root / "debug";
    const QByteArray link = "libQt6Core.so.6.debug";
    const QByteArray buildId = "abcdef0123";

    QVERIFY(libDir.ensureWritableDir());
    QVERIFY(library.ensureExistingFile());

    // Nothing to find yet, and neither a missing link nor a stub of a build id
    // may send it anywhere else.
    QCOMPARE(debugInfoFile(library, link, buildId, debugInfoDir), library);
    QCOMPARE(debugInfoFile(library, {}, {}, debugInfoDir), library);
    QCOMPARE(debugInfoFile(library, link, "ab", debugInfoDir), library);

    // Create the candidates in reverse order of precedence, so each one has to
    // take over from the one created before it.
    const FilePath byBuildId = debugInfoDir / ".build-id" / "ab" / "cdef0123.debug";
    const FilePath global = debugInfoDir.pathAppended(libDir.path()) / QString::fromUtf8(link);
    const FilePath subdir = libDir / ".debug" / QString::fromUtf8(link);
    const FilePath adjacent = libDir / QString::fromUtf8(link);

    for (const FilePath &candidate : {global, subdir, adjacent, byBuildId}) {
        QVERIFY(candidate.parentDir().ensureWritableDir());
        QVERIFY(candidate.ensureExistingFile());
        QCOMPARE(debugInfoFile(library, link, buildId, debugInfoDir), candidate);
    }

    // Without a debug information directory only the candidates next to the
    // library remain, and the build id cannot be resolved at all.
    QCOMPARE(debugInfoFile(library, link, buildId, {}), adjacent);
    QCOMPARE(debugInfoFile(library, {}, buildId, {}), library);
}

void DebuggerUnitTests::testMergePlatformQtPath()
{
    const QString sources = "/home/dev/qt-src";
    const QString elsewhere = "/elsewhere";
    const SourcePathMap empty;

    // A build root read from the debug information is mapped onto the sources.
    QCOMPARE(mergePlatformQtPath(sources, {"/build/qt"}, empty).value("/build/qt"), sources);

    // A developer build records the source location itself. Mapping that onto
    // itself is pointless, so it is skipped.
    QVERIFY(!mergePlatformQtPath(sources, {sources}, empty).contains(sources));

    // A user setting for the same root wins.
    SourcePathMap user;
    user.insert("/build/qt", elsewhere);
    QCOMPARE(mergePlatformQtPath(sources, {"/build/qt"}, user).value("/build/qt"), elsewhere);

    // The hardcoded build paths are added even without a root from the debug
    // information, and are left alone where the user has set one.
    const SourcePathMap platform = mergePlatformQtPath(sources, {}, empty);
    QVERIFY(!platform.isEmpty());
    for (auto it = platform.cbegin(), end = platform.cend(); it != end; ++it)
        QCOMPARE(it.value(), sources);

    SourcePathMap platformUser;
    platformUser.insert(platform.firstKey(), elsewhere);
    QCOMPARE(mergePlatformQtPath(sources, {}, platformUser).value(platform.firstKey()),
             elsewhere);
}

void DebuggerUnitTests::testNormalizedSourcePathPrefix()
{
    // The prefix is matched against the debug information, so nothing but the
    // separators may be touched. In particular a leading "./" has to survive.
    QCOMPARE(normalizedSourcePathPrefix("  ./ogr  "), QString("./ogr"));
    QCOMPARE(normalizedSourcePathPrefix("/build/../qt"), QString("/build/../qt"));

    // Backslashes go, on every host: a Windows prefix can be entered while
    // debugging a Windows target from a Linux host.
    QCOMPARE(normalizedSourcePathPrefix("C:\\work\\qt"), QString("C:/work/qt"));
    QCOMPARE(normalizedSourcePathPrefix("(C:\\work\\.*)\\src"), QString("(C:/work/.*)/src"));
}

// A backend that records what it is asked to do and answers only when told to,
// so the engine's side of a breakpoint's life can be driven a step at a time.
// A deferred report carries a placeholder number, a final one the number or a refusal.
enum class Report { Final, Deferred };

using HandoffAnswers = QList<HandoffOutcome>;

class RecordingBackend : public DebuggerEngineInterface
{
public:
    explicit RecordingBackend(DebuggerExtraCapabilities extraCapabilities = {},
                              bool needsRunningCompanion = false,
                              unsigned capabilities = 0)
        : DebuggerEngineInterface(setupData(extraCapabilities, needsRunningCompanion,
                                            capabilities))
    {}

    static DebuggerEngineSetupData setupData(DebuggerExtraCapabilities extraCapabilities,
                                             bool needsRunningCompanion,
                                             unsigned capabilities)
    {
        DebuggerEngineSetupData data;
        data.capabilities = capabilities;
        data.extraCapabilities = extraCapabilities;
        data.needsRunningCompanion = needsRunningCompanion;
        data.startModes = DebuggerStartModeFlag::Launch;
        data.acceptsBreakpoint = [](const AcceptsBreakpointQuery &) { return true; };
        return data;
    }

    void changeBreakpoint(const BreakpointChangeRequest &request) override
    {
        requests.append(request);
    }

    // What the QML debug service reports: its own spelling, and the model id
    // the request went out with.
    static GdbMi interpreterReport(int modelId, const QString &number,
                                   Report report = Report::Final)
    {
        GdbMi bkpt;
        bkpt.m_type = GdbMi::Tuple;
        bkpt.addConst("number", number);
        bkpt.addConst("enabled", "1");
        bkpt.addConst("condition", QString());
        bkpt.addConst("ignorecount", "0");
        bkpt.addConst("line", "10");
        bkpt.addConst("modelid", QString::number(modelId));
        bkpt.addConst("pending", report == Report::Deferred ? "1" : "0");
        GdbMi list;
        list.m_type = GdbMi::List;
        list.addChild(bkpt);
        return list;
    }

    // Answer the latest request this breakpoint's op went out as. Picking the
    // request by model id keeps whatever else the session had claimed out of it.
    bool answerAsInterpreter(int modelId, BreakpointOp op, const QString &number,
                             Report report = Report::Final)
    {
        for (qsizetype i = requests.size() - 1; i >= 0; --i) {
            const BreakpointChangeRequest &request = requests.at(i);
            if (request.modelId == modelId && request.op == op) {
                emit breakpointEvent(request.requestId, op, true,
                                     interpreterReport(modelId, number, report));
                return true;
            }
        }
        return false;
    }

    // What a backend answers for an insert the service could not take yet:
    // done, but no number.
    bool answerAsDeferred(int modelId)
    {
        for (const BreakpointChangeRequest &request : std::as_const(requests)) {
            if (request.modelId == modelId && request.op == BreakpointOp::Insert) {
                emit breakpointEvent(request.requestId, BreakpointOp::Insert, true);
                return true;
            }
        }
        return false;
    }

    void reportAsInterpreter(int modelId, const QString &number,
                             Report report = Report::Final)
    {
        emit breakpointModified(interpreterReport(modelId, number, report));
    }

    QList<BreakpointChangeRequest> requests;
    // What the engine went on to read, which is how a view that was filled is
    // told from one that was left alone.
    QList<RefreshKind> refreshes;

    void start() override {}
    void retryConnection() override { ++connectionRetries; }
    int connectionRetries = 0;
    void shutdownInferior(ShutdownMode) override {}
    void shutdownEngine() override {}
    void execute(const ExecutionRequest &request) override
    {
        executed.append(request.command);
        lastExecuted = request;
    }
    QList<ExecutionCommand> executed;
    ExecutionRequest lastExecuted;
    void companionOutput(const QString &output) override { companionOutputs.append(output); }
    QStringList companionOutputs;
    void showInspectorTree(bool shown) override { inspectorTreeShown << shown; }
    QList<bool> inspectorTreeShown;
    void selectInspectorItem(const QString &iname) override { selectedInspectorItems << iname; }
    QStringList selectedInspectorItems;
    void setSelectTool(bool active) override { selectToolChanges << active; }
    QList<bool> selectToolChanges;
    void setShowAppOnTop(bool onTop) override { appOnTopChanges << onTop; }
    QList<bool> appOnTopChanges;
    void refresh(const RefreshRequest &request) override
    {
        refreshes.append(request.kind);
        if (request.kind == RefreshKind::FullStack)
            lastStackRequest = request;
        if (request.kind == RefreshKind::ConsoleItem)
            lastConsoleItemRequest = request;
    }
    RefreshRequest lastStackRequest;
    RefreshRequest lastConsoleItemRequest;
    void accessMemory(MemoryOp, quint64, quint64, quint64, const QByteArray &) override {}
    void executeDebuggerCommand(const QString &command, const WatchItemData &) override
    {
        consoleCommands.append(command);
    }
    QStringList consoleCommands;
    void selectThread(const QString &threadId) override { selectedThreads.append(threadId); }
    QStringList selectedThreads;
    void activateFrame(int level) override { activatedFrames.append(level); }
    QList<int> activatedFrames;
    void fetchDisassembly(quint64, quint64, const QString &, const QString &,
                          DisassemblyFlavor flavor) override
    {
        disassemblyFlavors.append(flavor);
    }
    QList<DisassemblyFlavor> disassemblyFlavors;
    void assignValueInDebugger(const WatchItemData &, const QString &, const QString &) override {}
    void setRegisterValue(const QString &, const QString &) override {}
    void setPeripheralRegisterValue(quint64, quint64) override {}
    void watchPoint(quint64, const QPoint &) override {}
    void createSnapshot(quint64) override {}
    void setHandoffPossible(bool possible) override { handoffPossible << possible; }
    QList<bool> handoffPossible;
    void resumeAfterHandoff(HandoffOutcome outcome) override { handoffAnswers << outcome; }
    HandoffAnswers handoffAnswers;
};

// The model is the session's own, so the breakpoint has to go again.
static GlobalBreakpoint createInterpreterBreakpoint()
{
    BreakpointParameters params;
    params.type = BreakpointByFileAndLine;
    params.fileName = FilePath::fromUserInput("Main.qml");
    params.textPosition = {10, -1};
    params.enabled = true;
    return BreakpointManager::createBreakpoint(params);
}

// A backend that evaluates script takes the console's QML input for as long as
// its session lasts, and the label above the input names where it evaluates.
void DebuggerUnitTests::testScriptConsoleEvaluatesThroughTheBackend()
{
    auto backend = new RecordingBackend(DebuggerExtraCapability::ScriptConsole);
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});
    BoolAspect &showTree = settings().showQmlObjectTree;
    const QScopeGuard restoreShowTree([&showTree, shown = showTree()] {
        showTree.setValue(shown);
    });
    showTree.setValue(true);

    Console *console = debuggerConsole();
    auto modeSelector = qobject_cast<QComboBox *>(console->toolBarWidgets().value(0));
    auto contextLabel = qobject_cast<QLabel *>(console->toolBarWidgets().value(5));
    QVERIFY(modeSelector);
    QVERIFY(contextLabel);
    const int originalMode = modeSelector->currentIndex();
    const QScopeGuard restoreMode([modeSelector, originalMode] {
        modeSelector->setCurrentIndex(originalMode);
    });

    engine->setupEngine();
    modeSelector->setCurrentIndex(int(ConsoleMode::Qml));
    QCOMPARE(console->mode(), ConsoleMode::Qml);
    engine->setState(InferiorRunOk, true);
    console->evaluate("6 * 7");
    QCOMPARE(backend->consoleCommands, QStringList("6 * 7"));

    StackFrame frame;
    frame.level = "0";
    frame.function = "onTriggered";
    frame.usable = true;
    engine->stackHandler()->setFrames({frame});
    engine->setState(InferiorStopOk, true);
    QCOMPARE(contextLabel->text(), QString("Context: onTriggered"));

    GdbMi items;
    items.m_type = GdbMi::List;
    items.m_name = "data";
    for (const auto &[iname, name, id] : {
             std::tuple(QString("inspect.1"), QString("Engine"), 1),
             std::tuple(QString("inspect.1.7"), QString("Item"), 7),
             std::tuple(QString("inspect.1.7.[properties]"), QString("Properties"), 7),
             std::tuple(QString("inspect.1.7.[properties].list"), QString("list"), 7),
             std::tuple(QString("inspect.1.7.[properties].list.0"), QString("[0]"), 7),
             std::tuple(QString("inspect.1.[parentless]"), QString("Other"), -1)}) {
        GdbMi item;
        item.m_type = GdbMi::Tuple;
        item.addConst("iname", iname);
        item.addConst("name", name);
        if (id >= 0)
            item.addConst("id", QString::number(id));
        item.addConst("value", "1");
        item.addConst("numchild", "0");
        items.addChild(item);
    }
    GdbMi tree;
    tree.m_type = GdbMi::Tuple;
    tree.addChild(items);
    emit backend->refreshDataReceived(0, RefreshKind::InspectorTree, tree);
    WatchHandler *handler = engine->watchHandler();
    QVERIFY(handler->findItem("inspect.1.7"));
    engine->inspectorView()->setCurrentIndex(
        handler->model()->indexForItem(handler->findItem("inspect.1.7")));
    engine->setState(InferiorRunOk, true);
    QCOMPARE(contextLabel->text(), QString("Context: Global QML Context"));
    emit backend->consoleObjectContextReported(true);
    QCOMPARE(contextLabel->text(), QString("Context: Item"));
    const auto select = [engine, handler](const QString &iname) {
        engine->inspectorView()->setCurrentIndex(
            handler->model()->indexForItem(handler->findItem(iname)));
    };
    select("inspect.1.7.[properties].list.0");
    QCOMPARE(contextLabel->text(), QString("Context: Item"));
    select("inspect.1.[parentless]");
    QCOMPARE(contextLabel->text(), QString("Context: Global QML Context"));
    select("inspect.1.7");
    emit backend->consoleObjectContextReported(false);
    QCOMPARE(contextLabel->text(), QString("Context: Global QML Context"));

    engine->setState(EngineShutdownRequested, true);
    QCOMPARE(contextLabel->text(), QString());
    engine->shutdownEngine();
    console->evaluate("1");
    QCOMPARE(backend->consoleCommands, QStringList("6 * 7"));
    engine->setState(DebuggerFinished, true);
}

// The console's input waits until the runtime can answer: not while the
// session sets up, and not while the companion has the runtime stopped.
void DebuggerUnitTests::testScriptConsoleWaitsForAnAnsweringRuntime()
{
    auto backend = new RecordingBackend(DebuggerExtraCapability::ScriptConsole, true);
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    auto companion = new GenericDebuggerEngine("test", new RecordingBackend);
    const QScopeGuard deleteCompanion([companion] { delete companion; });
    engine->setRunParameters({});
    engine->setDevice({});
    engine->addCompanionEngine(companion);

    Console *console = debuggerConsole();
    auto modeSelector = qobject_cast<QComboBox *>(console->toolBarWidgets().value(0));
    QVERIFY(modeSelector);
    const int originalMode = modeSelector->currentIndex();
    const QScopeGuard restoreMode([modeSelector, originalMode] {
        modeSelector->setCurrentIndex(originalMode);
    });

    engine->start();
    QCOMPARE(engine->state(), EngineSetupRequested);
    modeSelector->setCurrentIndex(int(ConsoleMode::Qml));
    QCOMPARE(console->mode(), ConsoleMode::Qml);
    console->evaluate("1");
    QVERIFY(backend->consoleCommands.isEmpty());

    engine->setState(InferiorRunOk, true);
    QVERIFY(companion->state() != InferiorRunOk);
    console->evaluate("2");
    QVERIFY(backend->consoleCommands.isEmpty());

    // Expanding an entry asks the runtime as much as evaluating does.
    GdbMi folded;
    folded.m_type = GdbMi::Tuple;
    folded.addConst("text", "one: Object");
    folded.addConst("handle", "17");
    TreeModel<> model;
    ConsoleItem *item = engine->toConsoleItem(folded);
    model.rootItem()->appendChild(item);
    const QModelIndex index = model.indexForItem(item);
    const auto expand = [&] {
        model.fetchMore(index);
        return backend->refreshes.count(RefreshKind::ConsoleItem);
    };
    QCOMPARE(expand(), 0);
    QVERIFY(model.canFetchMore(index));

    companion->setState(InferiorRunOk, true);
    console->evaluate("3");
    QCOMPARE(backend->consoleCommands, QStringList("3"));
    QCOMPARE(expand(), 1);
    engine->setState(DebuggerFinished, true);
    companion->setState(DebuggerFinished, true);
}

// A stop while the backend is still setting up finishes the engine at once, so
// the backend has to give up what it is bringing up, and what it says about
// that afterwards must not finish the engine a second time.
void DebuggerUnitTests::testQuitDuringSetupAbortsTheBackend()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});
    engine->start();
    QCOMPARE(engine->state(), EngineSetupRequested);

    QSignalSpy finished(engine, &DebuggerEngine::engineFinished);
    engine->quitDebugger();
    QCOMPARE(engine->state(), DebuggerFinished);
    QVERIFY2(backend->executed.contains(ExecutionCommand::Abort),
             "the backend went on setting up after the session was stopped");

    emit backend->inferiorEvent(InferiorEvent::EngineSetupFailed);
    QCOMPARE(finished.count(), 1);
}

// The recording backend ignores the request to quit, as a stuck debugger does.
void DebuggerUnitTests::testShutdownKillsADebuggerThatDoesNotQuit()
{
    IntegerAspect &timeout = settings().gdbWatchdogTimeout;
    const QScopeGuard restoreTimeout([&timeout, seconds = timeout()] {
        timeout.setValue(seconds);
    });
    timeout.setValue(1);

    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});
    engine->setState(EngineShutdownRequested, true);
    engine->shutdownEngine();
    QTRY_VERIFY2(backend->executed.contains(ExecutionCommand::Abort),
                 "a debugger that ignored the quit was never killed");
    engine->setState(DebuggerFinished, true);
}

// The actions behind the tool bar buttons that show them, as the user clicks them.
static QList<QAction *> toolBarActions(const QString &text)
{
    QList<QAction *> found;
    const QWidgetList widgets = QApplication::allWidgets();
    for (QWidget *widget : widgets) {
        auto button = qobject_cast<QToolButton *>(widget);
        if (button && button->defaultAction() && button->defaultAction()->text() == text)
            found.append(button->defaultAction());
    }
    return found;
}

static QAction *toolBarAction(const QString &text)
{
    const QList<QAction *> found = toolBarActions(text);
    return found.size() == 1 ? found.first() : nullptr;
}

static const char s_recordText[] = "Record Information to Allow Reversal of Direction";
static const char s_reverseText[] = "Operate in Reverse Direction";

// Without the recording there is nothing to go back through, so Continue and
// Step Out go forward again once it stops.
void DebuggerUnitTests::testStoppingTheRecordingEndsTheReverseDirection()
{
    BoolAspect &enableReverse = settings().enableReverseDebugging;
    const QScopeGuard restoreReverse([&enableReverse, enabled = enableReverse()] {
        enableReverse.setValue(enabled);
    });
    enableReverse.setValue(true);

    auto backend = new RecordingBackend({}, false, ReverseSteppingCapability);
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});
    engine->start();
    engine->setState(InferiorStopOk, true);

    QAction *record = toolBarAction(s_recordText);
    QAction *reverse = toolBarAction(s_reverseText);
    QVERIFY(record);
    QVERIFY(reverse);
    QVERIFY(record->isVisible());
    QVERIFY(!reverse->isEnabled());

    record->trigger();
    QVERIFY(backend->lastExecuted.command == ExecutionCommand::RecordReverse);
    QVERIFY(backend->lastExecuted.flag);
    reverse->trigger();
    QVERIFY(engine->isReverseDebugging());
    engine->handleExecContinue();
    QVERIFY(backend->lastExecuted.command == ExecutionCommand::Continue);
    QVERIFY(backend->lastExecuted.reverse);

    record->trigger();
    QVERIFY(backend->lastExecuted.command == ExecutionCommand::RecordReverse);
    QVERIFY(!backend->lastExecuted.flag);
    QVERIFY(!engine->isReverseDebugging());
    QVERIFY(!reverse->isEnabled());
    engine->handleExecContinue();
    QVERIFY(backend->lastExecuted.command == ExecutionCommand::Continue);
    QVERIFY(!backend->lastExecuted.reverse);
    engine->handleExecStepOut();
    QVERIFY(backend->lastExecuted.command == ExecutionCommand::StepOut);
    QVERIFY(!backend->lastExecuted.reverse);

    engine->setState(DebuggerFinished, true);
}

// A target that keeps the history itself, like rr's replay server, goes back
// without the debugger recording, also when the settings leave reversing off.
void DebuggerUnitTests::testReplayTargetOffersTheReverseDirection()
{
    BoolAspect &enableReverse = settings().enableReverseDebugging;
    const QScopeGuard restoreReverse([&enableReverse, enabled = enableReverse()] {
        enableReverse.setValue(enabled);
    });
    enableReverse.setValue(false);

    auto backend = new RecordingBackend({}, false, ReverseSteppingCapability);
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});
    engine->start();
    engine->setState(InferiorStopOk, true);

    QAction *record = toolBarAction(s_recordText);
    QAction *reverse = toolBarAction(s_reverseText);
    QVERIFY(record);
    QVERIFY(reverse);
    QVERIFY(!reverse->isVisible());

    emit backend->targetHasReverseHistory();
    QVERIFY(!record->isVisible());
    QVERIFY(reverse->isVisible());
    QVERIFY(reverse->isEnabled());

    reverse->trigger();
    QVERIFY(engine->isReverseDebugging());
    engine->handleExecStepOut();
    QVERIFY(backend->lastExecuted.command == ExecutionCommand::StepOut);
    QVERIFY(backend->lastExecuted.reverse);
    QVERIFY(!backend->executed.contains(ExecutionCommand::RecordReverse));

    engine->setState(DebuggerFinished, true);
}

static QMessageBox *openRetryConnectionBox()
{
    const QWidgetList windows = QApplication::topLevelWidgets();
    for (QWidget *window : windows) {
        if (window->objectName() == "RetryConnectionBox" && window->isVisible())
            return qobject_cast<QMessageBox *>(window);
    }
    return nullptr;
}

// A backend that could not connect leaves it to the user whether to try again,
// and the setup stays open until they decide.
void DebuggerUnitTests::testAFailedConnectionAsksWhetherToRetry()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});
    engine->start();
    QCOMPARE(engine->state(), EngineSetupRequested);

    emit backend->connectionFailed("Nobody listens.");
    QMessageBox *box = openRetryConnectionBox();
    QVERIFY(box);
    QVERIFY(box->text().contains("Nobody listens."));
    box->button(QMessageBox::Retry)->click();
    QCOMPARE(backend->connectionRetries, 1);
    QCOMPARE(engine->state(), EngineSetupRequested);

    emit backend->connectionFailed("Nobody listens.");
    box = openRetryConnectionBox();
    QVERIFY(box);
    box->button(QMessageBox::Cancel)->click();
    QCOMPARE(backend->connectionRetries, 1);
    QCOMPARE(engine->state(), DebuggerFinished);

    // A session stopped while the question is open does not connect again.
    auto stoppedBackend = new RecordingBackend;
    auto stopped = new GenericDebuggerEngine("test", stoppedBackend);
    const QScopeGuard deleteStopped([stopped] { delete stopped; });
    stopped->setRunParameters({});
    stopped->setDevice({});
    stopped->start();
    emit stoppedBackend->connectionFailed("Nobody listens.");
    box = openRetryConnectionBox();
    QVERIFY(box);
    stopped->quitDebugger();
    box->button(QMessageBox::Retry)->click();
    QCOMPARE(stoppedBackend->connectionRetries, 0);
}

// The debuggee is the companion's, so what it prints reaches the backend through
// the companion, and nothing can be asked of it while the companion stops it.
void DebuggerUnitTests::testABackendOnACompanionsDebuggeeFollowsTheCompanion()
{
    auto backend = new RecordingBackend({}, true);
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    auto companion = new GenericDebuggerEngine("test", new RecordingBackend);
    const QScopeGuard deleteCompanion([companion] { delete companion; });
    auto plainBackend = new RecordingBackend;
    auto plain = new GenericDebuggerEngine("test", plainBackend);
    const QScopeGuard deletePlain([plain] { delete plain; });
    for (GenericDebuggerEngine *e : {engine, plain}) {
        e->setRunParameters({});
        e->setDevice({});
        e->addCompanionEngine(companion);
        e->start();
    }

    emit companion->postMessageRequested("QML Debugger: Ignoring", StdErrFormat, true);
    QCOMPARE(backend->companionOutputs, QStringList("QML Debugger: Ignoring"));
    QVERIFY(plainBackend->companionOutputs.isEmpty());

    QVERIFY(companion->state() != InferiorRunOk);
    QVERIFY(engine->companionPreventsActions());
    QVERIFY(!plain->companionPreventsActions());
}

// The tools act on the running application only, and only while the backend
// has them. What the application selects shows in the editor.
void DebuggerUnitTests::testInspectorToolsGoThroughTheBackend()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setState(InferiorStopOk, true);
    auto bystanderBackend = new RecordingBackend;
    auto bystander = new GenericDebuggerEngine("test", bystanderBackend);
    const QScopeGuard deleteBystander([bystander] { delete bystander; });
    QAction *showAppOnTop = settings().showAppOnTop.action();
    const bool wasOnTop = showAppOnTop->isChecked();
    const QScopeGuard restoreOnTop([showAppOnTop, wasOnTop] {
        showAppOnTop->setChecked(wasOnTop);
    });
    showAppOnTop->setChecked(true);

    emit backend->inspectorToolsAvailable(true);
    QCOMPARE(backend->appOnTopChanges, QList<bool>{true});
    QVERIFY(engine->m_selectToolAction);
    QVERIFY(!engine->m_selectToolAction->isEnabled());
    engine->setState(InferiorRunOk, true);
    QVERIFY(engine->m_selectToolAction->isEnabled());
    QVERIFY(showAppOnTop->isEnabled());

    engine->m_selectToolAction->trigger();
    QCOMPARE(backend->selectToolChanges, QList<bool>{true});
    showAppOnTop->trigger();
    QCOMPARE(backend->appOnTopChanges, QList<bool>({true, false}));
    QVERIFY(bystanderBackend->appOnTopChanges.isEmpty());

    engine->selectWatchData("local.x");
    engine->selectWatchData("inspect.1.7");
    QCOMPARE(backend->selectedInspectorItems, QStringList("inspect.1.7"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath qmlFile = FilePath::fromString(dir.path()) / "Main.qml";
    QVERIFY(qmlFile.writeFileContents("import QtQuick\nItem {\n    Item {}\n}\n"));
    const QScopeGuard closeEditors([] { EditorManager::closeAllEditors(false); });
    emit backend->inspectorObjectSelected("inspect.1.7", qmlFile, 3);
    QVERIFY(EditorManager::currentDocument());
    QCOMPARE(EditorManager::currentDocument()->filePath(), qmlFile);
    QCOMPARE(EditorManager::currentEditor()->currentLine(), 3);
    // A source that exists only on the device, or in its resources, opens nothing.
    const FilePath missing = FilePath::fromString(dir.path()) / "Missing.qml";
    emit backend->inspectorObjectSelected("inspect.1.7", missing, 1);
    QVERIFY(!DocumentModel::documentForFilePath(missing));
    QCOMPARE(EditorManager::currentDocument()->filePath(), qmlFile);

    emit backend->inspectorToolsAvailable(false);
    QVERIFY(!engine->m_selectToolAction->isEnabled());
    showAppOnTop->trigger();
    QCOMPARE(backend->appOnTopChanges, QList<bool>({true, false}));
}

void DebuggerUnitTests::testInspectorTreeFollowsTheSettings()
{
    BoolAspect &showTree = settings().showQmlObjectTree;
    BoolAspect &sortMembers = settings().sortStructMembers;
    const QScopeGuard restoreSettings([&, shown = showTree(), sorted = sortMembers()] {
        showTree.setValue(shown);
        sortMembers.setValue(sorted);
    });
    showTree.setValue(true);
    sortMembers.setValue(true);

    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setState(InferiorRunOk, true);
    QCOMPARE(backend->inspectorTreeShown, QList<bool>{true});
    // A backend that never filled the tree has nothing to sort.
    auto bystanderBackend = new RecordingBackend;
    auto bystander = new GenericDebuggerEngine("test", bystanderBackend);
    const QScopeGuard deleteBystander([bystander] { delete bystander; });
    bystander->setRunParameters({});
    bystander->setState(InferiorRunOk, true);

    GdbMi items;
    items.m_type = GdbMi::List;
    items.m_name = "data";
    const auto addItem = [&items](const QString &iname, const QString &name) {
        GdbMi item;
        item.m_type = GdbMi::Tuple;
        item.addConst("iname", iname);
        item.addConst("name", name);
        item.addConst("value", "1");
        item.addConst("numchild", "0");
        items.addChild(item);
    };
    addItem("inspect.1", "Engine");
    addItem("inspect.1.7", "Item");
    addItem("inspect.1.7.[properties]", "Properties");
    addItem("inspect.1.7.[properties].width", "width");
    addItem("inspect.1.7.[properties].height", "height");
    GdbMi tree;
    tree.m_type = GdbMi::Tuple;
    tree.addChild(items);
    WatchHandler *handler = engine->watchHandler();
    const auto propertyNames = [handler] {
        QStringList names;
        if (const WatchItem *properties = handler->findItem("inspect.1.7.[properties]")) {
            properties->forFirstLevelChildren([&names](const WatchItem *item) {
                names << item->name;
            });
        }
        return names;
    };
    const auto treeRequests = [backend] {
        return backend->refreshes.count(RefreshKind::InspectorTree);
    };

    emit backend->refreshDataReceived(0, RefreshKind::InspectorTree, tree);
    QCOMPARE(propertyNames(), QStringList({"height", "width"}));

    sortMembers.setValue(false);
    QCOMPARE(treeRequests(), 1);
    QCOMPARE(bystanderBackend->refreshes.count(RefreshKind::InspectorTree), 0);
    emit backend->refreshDataReceived(0, RefreshKind::InspectorTree, tree);
    QCOMPARE(propertyNames(), QStringList({"width", "height"}));

    showTree.setValue(false);
    QCOMPARE(backend->inspectorTreeShown, QList<bool>({true, false}));
    QCOMPARE(handler->findItem("inspect")->childCount(), 0);
    emit backend->refreshDataReceived(0, RefreshKind::InspectorTree, tree);
    QCOMPARE(handler->findItem("inspect")->childCount(), 0);
    sortMembers.setValue(true);
    QCOMPARE(treeRequests(), 1);

    showTree.setValue(true);
    QCOMPARE(backend->inspectorTreeShown, QList<bool>({true, false, true}));
}

// An entry whose children the backend did not send fetches them when it is
// expanded, but only while the session that printed it is alive.
void DebuggerUnitTests::testConsoleEntryExpandsThroughTheBackend()
{
    auto backend = new RecordingBackend(DebuggerExtraCapability::ScriptConsole);
    auto engine = new GenericDebuggerEngine("test", backend);
    QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setState(InferiorStopOk, true);

    GdbMi folded;
    folded.m_type = GdbMi::Tuple;
    folded.addConst("text", "one: Object");
    folded.addConst("handle", "17");
    GdbMi child;
    child.m_type = GdbMi::Tuple;
    child.addConst("text", "two: 2");
    GdbMi children;
    children.m_type = GdbMi::List;
    children.m_name = "children";
    children.addChild(child);
    GdbMi answer;
    answer.m_type = GdbMi::Tuple;
    answer.addConst("text", "Object");
    answer.addChild(children);

    TreeModel<> model;
    ConsoleItem *item = engine->toConsoleItem(folded);
    model.rootItem()->appendChild(item);
    const QModelIndex index = model.indexForItem(item);
    QVERIFY(model.canFetchMore(index));
    model.fetchMore(index);
    QCOMPARE(backend->lastConsoleItemRequest.handle, 17);
    emit backend->refreshDataReceived(backend->lastConsoleItemRequest.requestId,
                                      RefreshKind::ConsoleItem, answer);
    QCOMPARE(item->childCount(), 1);
    QCOMPARE(static_cast<ConsoleItem *>(item->childAt(0))->expression(), QString("two: 2"));

    ConsoleItem *afterSession = engine->toConsoleItem(folded);
    model.rootItem()->appendChild(afterSession);
    ConsoleItem *afterEngine = engine->toConsoleItem(folded);
    model.rootItem()->appendChild(afterEngine);
    const quint64 lastRequestId = backend->lastConsoleItemRequest.requestId;
    engine->setState(DebuggerFinished, true);
    model.fetchMore(model.indexForItem(afterSession));
    QCOMPARE(backend->lastConsoleItemRequest.requestId, lastRequestId);

    deleteEngine.dismiss();
    delete engine;
    model.fetchMore(model.indexForItem(afterEngine));
    QCOMPARE(afterEngine->childCount(), 0);
}

void DebuggerUnitTests::testConsoleChildrenFollowSortStructMembers()
{
    BoolAspect &sortMembers = settings().sortStructMembers;
    const QScopeGuard restoreSorting([&, sorted = sortMembers()] {
        sortMembers.setValue(sorted);
    });
    auto backend = new RecordingBackend(DebuggerExtraCapability::ScriptConsole);
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setState(InferiorStopOk, true);

    GdbMi children;
    children.m_type = GdbMi::List;
    children.m_name = "children";
    for (const QString &text : {QString("b: 2"), QString("a: 1")}) {
        GdbMi child;
        child.m_type = GdbMi::Tuple;
        child.addConst("text", text);
        children.addChild(child);
    }
    GdbMi object;
    object.m_type = GdbMi::Tuple;
    object.addConst("text", "Object");
    object.addChild(children);
    const auto childTexts = [](const ConsoleItem *item) {
        QStringList texts;
        for (int row = 0; row < item->childCount(); ++row)
            texts << static_cast<ConsoleItem *>(item->childAt(row))->expression();
        return texts;
    };

    TreeModel<> model;
    sortMembers.setValue(false);
    ConsoleItem *unsorted = engine->toConsoleItem(object);
    model.rootItem()->appendChild(unsorted);
    QCOMPARE(childTexts(unsorted), QStringList({"b: 2", "a: 1"}));

    sortMembers.setValue(true);
    ConsoleItem *sorted = engine->toConsoleItem(object);
    model.rootItem()->appendChild(sorted);
    QCOMPARE(childTexts(sorted), QStringList({"a: 1", "b: 2"}));

    GdbMi folded;
    folded.m_type = GdbMi::Tuple;
    folded.addConst("text", "Object");
    folded.addConst("handle", "17");
    ConsoleItem *fetched = engine->toConsoleItem(folded);
    model.rootItem()->appendChild(fetched);
    model.fetchMore(model.indexForItem(fetched));
    emit backend->refreshDataReceived(backend->lastConsoleItemRequest.requestId,
                                      RefreshKind::ConsoleItem, object);
    QCOMPARE(childTexts(fetched), QStringList({"a: 1", "b: 2"}));
}

// The service spells an enabled breakpoint "1", gdb spells it "y". Read as gdb
// output, the reply to the insert turns the breakpoint off the moment it is
// made, and nothing the user does in the view can turn it back on, since the
// report answering the update is read the same way.
void DebuggerUnitTests::testInterpreterBreakpointStaysEnabled()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    const Breakpoint bp = engine->breakHandler()->findBreakpointByModelId(modelId);
    QVERIFY(bp);

    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "1"));
    QVERIFY2(bp->isEnabled(), "the reply to the insert turned the breakpoint off");
    QCOMPARE(bp->responseId(), QString("1"));

    // What enabling a breakpoint in the view comes down to: the service
    // reports the change, and reading that as gdb output turns it off again.
    bp->setEnabled(false);
    backend->reportAsInterpreter(modelId, "1");
    QVERIFY2(bp->isEnabled(), "the report of the change turned the breakpoint off");

    // A report left over from a breakpoint that is gone names a model id no
    // longer in the model. Its number is the interpreter's own counting and
    // says nothing about whose breakpoint it is, so nothing may be looked up
    // by it.
    bp->setCondition("x > 1");
    backend->reportAsInterpreter(modelId + 1000, "1");
    QVERIFY2(bp->isEnabled(), "a report for another breakpoint was applied by number");
    QCOMPARE(bp->condition(), QString("x > 1"));
}

// A QML breakpoint set before the service is up gets its number only when the
// interpreter takes it later. Removed before that, it has no number to be
// removed by, and was left in BreakpointRemoveRequested while the service
// went on to stop at it.
void DebuggerUnitTests::testDeferredInterpreterBreakpointIsRemoved()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint taken = createInterpreterBreakpoint();
    const GlobalBreakpoint refused = createInterpreterBreakpoint();
    QVERIFY(taken && refused);
    const QScopeGuard removeBreakpoints([taken, refused] {
        taken->removeBreakpointFromModel();
        refused->removeBreakpointFromModel();
    });
    const int takenId = taken->modelId();
    const int refusedId = refused->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    for (const int modelId : {takenId, refusedId}) {
        const Breakpoint bp = handler->findBreakpointByModelId(modelId);
        QVERIFY(bp);
        QVERIFY(backend->answerAsDeferred(modelId));
        QCOMPARE(bp->state(), BreakpointInserted);
        QVERIFY(bp->responseId().isEmpty());
        handler->requestBreakpointRemoval(bp);
        QCOMPARE(bp->state(), BreakpointRemoveRequested);
    }
    const auto removals = [backend] {
        return Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
            return r.op == BreakpointOp::Remove;
        });
    };
    QVERIFY(removals().isEmpty());

    // Still deferred: the removal goes on waiting.
    backend->reportAsInterpreter(takenId, "-1", Report::Deferred);
    QVERIFY(removals().isEmpty());
    QCOMPARE(handler->findBreakpointByModelId(takenId)->state(), BreakpointRemoveRequested);

    backend->reportAsInterpreter(takenId, "3");
    QCOMPARE(removals().size(), 1);
    QCOMPARE(removals().first().modelId, takenId);
    QCOMPARE(removals().first().responseId, QString("3"));
    QVERIFY(backend->answerAsInterpreter(takenId, BreakpointOp::Remove, "3"));
    QVERIFY2(!handler->findBreakpointByModelId(takenId), "the taken breakpoint stayed");

    // The interpreter gave up on it, so there is nothing left to remove.
    backend->reportAsInterpreter(refusedId, "-1");
    QCOMPARE(removals().size(), 1);
    QVERIFY2(!handler->findBreakpointByModelId(refusedId), "the refused breakpoint stayed");

    // The refusal comes first: no report is left to finish the removal.
    const GlobalBreakpoint early = createInterpreterBreakpoint();
    QVERIFY(early);
    const QScopeGuard removeEarly([early] { early->removeBreakpointFromModel(); });
    const int earlyId = early->modelId();
    BreakpointManager::claimBreakpointsForEngine(engine);
    const Breakpoint earlyBp = handler->findBreakpointByModelId(earlyId);
    QVERIFY(earlyBp);
    QVERIFY(backend->answerAsDeferred(earlyId));
    backend->reportAsInterpreter(earlyId, "-1");
    QCOMPARE(earlyBp->state(), BreakpointInserted);
    handler->requestBreakpointRemoval(earlyBp);
    QCOMPARE(removals().size(), 1);
    QVERIFY2(!handler->findBreakpointByModelId(earlyId), "the early refused breakpoint stayed");
}

// The removal comes while the insert is in flight, or the insert is answered
// with the placeholder number of a deferred breakpoint. Neither is a number
// to remove by.
void DebuggerUnitTests::testDeferredInterpreterBreakpointRemovedOnTheWay()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint early = createInterpreterBreakpoint();
    const GlobalBreakpoint placeholder = createInterpreterBreakpoint();
    const GlobalBreakpoint answered = createInterpreterBreakpoint();
    QVERIFY(early && placeholder && answered);
    const QScopeGuard removeBreakpoints([early, placeholder, answered] {
        early->removeBreakpointFromModel();
        placeholder->removeBreakpointFromModel();
        answered->removeBreakpointFromModel();
    });
    const int earlyId = early->modelId();
    const int answeredId = answered->modelId();
    const int placeholderId = placeholder->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const auto removals = [backend] {
        return Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
            return r.op == BreakpointOp::Remove;
        });
    };

    // Removed before the deferred answer.
    const Breakpoint earlyBp = handler->findBreakpointByModelId(earlyId);
    QVERIFY(earlyBp);
    handler->requestBreakpointRemoval(earlyBp);
    QVERIFY(backend->answerAsDeferred(earlyId));
    QCOMPARE(earlyBp->state(), BreakpointRemoveRequested);
    QVERIFY(removals().isEmpty());
    backend->reportAsInterpreter(earlyId, "3");
    QCOMPARE(removals().size(), 1);
    QCOMPARE(removals().first().responseId, QString("3"));

    // Answered with the placeholder, then removed.
    const Breakpoint placeholderBp = handler->findBreakpointByModelId(placeholderId);
    QVERIFY(placeholderBp);
    QVERIFY(backend->answerAsInterpreter(placeholderId, BreakpointOp::Insert, "-1", Report::Deferred));
    handler->requestBreakpointRemoval(placeholderBp);
    QCOMPARE(placeholderBp->state(), BreakpointRemoveRequested);
    QCOMPARE(removals().size(), 1);
    backend->reportAsInterpreter(placeholderId, "4");
    QCOMPARE(removals().size(), 2);
    QCOMPARE(removals().last().responseId, QString("4"));

    // Removed before the insert is answered, with the placeholder as data.
    const Breakpoint answeredBp = handler->findBreakpointByModelId(answeredId);
    QVERIFY(answeredBp);
    handler->requestBreakpointRemoval(answeredBp);
    QVERIFY(backend->answerAsInterpreter(answeredId, BreakpointOp::Insert, "-1", Report::Deferred));
    QCOMPARE(answeredBp->state(), BreakpointRemoveRequested);
    QCOMPARE(removals().size(), 2);
    backend->reportAsInterpreter(answeredId, "6");
    QCOMPARE(removals().size(), 3);
    QCOMPARE(removals().last().responseId, QString("6"));
}

// Deleting the global breakpoint, as the editor and the view do, takes the model
// id and the parameters of the engine's breakpoint with it.
void DebuggerUnitTests::testDeferredInterpreterBreakpointIsDeleted()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const int modelId = gbp->modelId();
    BreakpointManager::claimBreakpointsForEngine(engine);
    const Breakpoint bp = engine->breakHandler()->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    QVERIFY(backend->answerAsDeferred(modelId));

    // What GlobalBreakpointItem::deleteBreakpoint() does for each engine, which
    // the test engine is not registered with.
    engine->breakHandler()->removeBreakpoint(bp);
    gbp->removeBreakpointFromModel();
    QCOMPARE(bp->state(), BreakpointRemoveRequested);
    const auto removals = [backend] {
        return Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
            return r.op == BreakpointOp::Remove;
        });
    };
    QVERIFY(removals().isEmpty());

    backend->reportAsInterpreter(modelId, "3");
    QCOMPARE(removals().size(), 1);
    QCOMPARE(removals().first().responseId, QString("3"));
    QCOMPARE(removals().first().modelId, modelId);
    QVERIFY(!removals().first().params.isCppBreakpoint());
}

// Changed while deferred, the breakpoint has no number to be changed by, and a
// backend that rejects the request kills it.
void DebuggerUnitTests::testDeferredInterpreterBreakpointIsUpdated()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "-1", Report::Deferred));
    const auto updates = [backend] {
        return Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
            return r.op == BreakpointOp::Update;
        });
    };

    handler->requestBreakpointUpdate(bp);
    QVERIFY(updates().isEmpty());
    QCOMPARE(bp->state(), BreakpointInserted);

    backend->reportAsInterpreter(modelId, "-1", Report::Deferred);
    QVERIFY(updates().isEmpty());

    backend->reportAsInterpreter(modelId, "5");
    QCOMPARE(updates().size(), 1);
    QCOMPARE(updates().first().responseId, QString("5"));
}

// The held-back update can wait for seconds, until the service is up. Deleted in
// that time, the breakpoint has to go once it has a number, like one that was
// never changed.
void DebuggerUnitTests::testDeferredInterpreterBreakpointChangedThenDeleted()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const int modelId = gbp->modelId();
    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    QVERIFY(backend->answerAsDeferred(modelId));

    handler->requestBreakpointUpdate(bp);
    // What GlobalBreakpointItem::deleteBreakpoint() does for each engine.
    handler->removeBreakpoint(bp);
    gbp->removeBreakpointFromModel();
    QCOMPARE(bp->state(), BreakpointRemoveRequested);

    backend->reportAsInterpreter(modelId, "3");
    const QList<BreakpointChangeRequest> removals
        = Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
              return r.op == BreakpointOp::Remove;
          });
    QCOMPARE(removals.size(), 1);
    QCOMPARE(removals.first().responseId, QString("3"));
    QCOMPARE(removals.first().modelId, modelId);
    QVERIFY(Utils::allOf(backend->requests, [](const BreakpointChangeRequest &r) {
        return r.op != BreakpointOp::Update;
    }));
}

// The interpreter holds nothing of a breakpoint it refused, so a change sets it
// anew, and a refusal of that leaves it to be changed or removed again.
void DebuggerUnitTests::testRefusedInterpreterBreakpointIsSetAnewByAChange()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "-1", Report::Deferred));

    handler->requestBreakpointUpdate(bp);
    QCOMPARE(bp->state(), BreakpointInserted);

    const auto requestCount = [backend](BreakpointOp op) {
        return Utils::count(backend->requests, [op](const BreakpointChangeRequest &r) {
            return r.op == op;
        });
    };
    // The refusal brings the update the deferral held back.
    backend->reportAsInterpreter(modelId, "-1");
    QCOMPARE(requestCount(BreakpointOp::Insert), 2);
    QCOMPARE(bp->state(), BreakpointUpdateProceeding);
    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "-1"));
    QCOMPARE(bp->state(), BreakpointInserted);

    handler->requestBreakpointUpdate(bp);
    QCOMPARE(requestCount(BreakpointOp::Insert), 3);
    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "5"));
    QCOMPARE(bp->state(), BreakpointInserted);
    QCOMPARE(bp->responseId(), QString("5"));
    QCOMPARE(requestCount(BreakpointOp::Update), 0);

    handler->removeBreakpoint(bp);
    QCOMPARE(requestCount(BreakpointOp::Remove), 1);
    QCOMPARE(backend->requests.last().responseId, QString("5"));
}

// Changed again while the insertion that sets it anew is in flight, the
// breakpoint gets the second change once the answer brings the number.
void DebuggerUnitTests::testRefusedInterpreterBreakpointChangedTwice()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "-1"));
    QCOMPARE(bp->state(), BreakpointInserted);

    BreakpointParameters params = gbp->requestedParameters();
    params.condition = "first";
    gbp->setParameters(params);
    handler->requestBreakpointUpdate(bp);
    QCOMPARE(bp->state(), BreakpointUpdateProceeding);
    params.condition = "second";
    gbp->setParameters(params);
    handler->requestBreakpointUpdate(bp);

    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "5"));
    const QList<BreakpointChangeRequest> updates
        = Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
              return r.op == BreakpointOp::Update;
          });
    QCOMPARE(updates.size(), 1);
    QCOMPARE(updates.first().responseId, QString("5"));
    QCOMPARE(updates.first().params.condition, QString("second"));
}

// Changed while the insertion is in flight, the update is held back until the
// answer to the insertion brings the number to change it by.
void DebuggerUnitTests::testInterpreterBreakpointChangedDuringInsert()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    const auto updates = [backend] {
        return Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
            return r.op == BreakpointOp::Update;
        });
    };

    handler->requestBreakpointUpdate(bp);
    QCOMPARE(bp->state(), BreakpointUpdateRequested);
    QVERIFY(updates().isEmpty());

    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "7"));
    QCOMPARE(updates().size(), 1);
    QCOMPARE(updates().first().responseId, QString("7"));
}

// Deleted while the update is held back, the breakpoint has to go once it has a
// number, also when the answer to the insertion comes without one.
void DebuggerUnitTests::testInterpreterBreakpointChangedAndDeletedDuringInsert()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const int modelId = gbp->modelId();
    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);

    handler->requestBreakpointUpdate(bp);
    // What GlobalBreakpointItem::deleteBreakpoint() does for each engine.
    handler->removeBreakpoint(bp);
    gbp->removeBreakpointFromModel();
    QCOMPARE(bp->state(), BreakpointRemoveRequested);

    QVERIFY(backend->answerAsDeferred(modelId));
    backend->reportAsInterpreter(modelId, "3");
    const QList<BreakpointChangeRequest> removals
        = Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
              return r.op == BreakpointOp::Remove;
          });
    QCOMPARE(removals.size(), 1);
    QCOMPARE(removals.first().responseId, QString("3"));
    QCOMPARE(removals.first().modelId, modelId);
    QVERIFY(Utils::allOf(backend->requests, [](const BreakpointChangeRequest &r) {
        return r.op != BreakpointOp::Update;
    }));
}

// The insertion is answered without a number when the service deferred it, and
// the update then waits for the report that gives it one.
void DebuggerUnitTests::testInterpreterBreakpointDeferredDuringChange()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    BreakHandler *handler = engine->breakHandler();
    const Breakpoint bp = handler->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    const auto updates = [backend] {
        return Utils::filtered(backend->requests, [](const BreakpointChangeRequest &r) {
            return r.op == BreakpointOp::Update;
        });
    };

    handler->requestBreakpointUpdate(bp);
    QVERIFY(backend->answerAsDeferred(modelId));
    QCOMPARE(bp->state(), BreakpointInserted);
    QVERIFY(updates().isEmpty());

    backend->reportAsInterpreter(modelId, "5");
    QCOMPARE(updates().size(), 1);
    QCOMPARE(updates().first().responseId, QString("5"));
}

// The debuggers match the file name case-sensitively. A breakpoint restored from
// a session that spells the file differently than the disk does is never hit.
// The disk is asked only once a debugger takes the breakpoint, so that restoring
// a session does not wait for a network share that does not answer.
void DebuggerUnitTests::testBreakpointFileNameSpelledAsOnDisk()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    // A breakpoint without a file, or with a bare file name, has no spelling on
    // disk to take over.
    BreakpointParameters function(BreakpointByFunction);
    function.functionName = "main";
    const GlobalBreakpoint functionGbp = BreakpointManager::createBreakpoint(function);
    QVERIFY(functionGbp);
    const QScopeGuard removeFunctionBreakpoint(
        [functionGbp] { functionGbp->removeBreakpointFromModel(); });
    const GlobalBreakpoint relativeGbp = createInterpreterBreakpoint();
    QVERIFY(relativeGbp);
    const QScopeGuard removeRelativeBreakpoint(
        [relativeGbp] { relativeGbp->removeBreakpointFromModel(); });
    BreakpointManager::claimBreakpointsForEngine(engine);
    QVERIFY(engine->breakHandler()->findBreakpointByModelId(functionGbp->modelId()));
    QCOMPARE(functionGbp->requestedParameters().fileName, FilePath());
    QVERIFY(engine->breakHandler()->findBreakpointByModelId(relativeGbp->modelId()));
    QCOMPARE(relativeGbp->requestedParameters().fileName.path(), QString("Main.qml"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath onDisk = FilePath::fromString(dir.path()).pathAppended("Source.cpp");
    QVERIFY(onDisk.writeFileContents("int main() {}\n"));
    const FilePath misspelled = onDisk.parentDir().pathAppended("source.CPP");
    if (!QFileInfo::exists(misspelled.path()))
        QSKIP("The file system is case-sensitive.");

    BreakpointParameters params;
    params.type = BreakpointByFileAndLine;
    params.fileName = misspelled;
    params.textPosition = {1, -1};
    const GlobalBreakpoint gbp = BreakpointManager::createBreakpoint(params);
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    QCOMPARE(gbp->requestedParameters().fileName.fileName(), QString("source.CPP"));

    BreakpointManager::claimBreakpointsForEngine(engine);
    const Breakpoint bp = engine->breakHandler()->findBreakpointByModelId(gbp->modelId());
    QVERIFY(bp);
    QCOMPARE(bp->requestedParameters().fileName.fileName(), QString("Source.cpp"));
}

// Insertion and removal both say they are proceeding, and the state machine
// takes the answer only from there. An update that skips it leaves the
// breakpoint stuck, so the view never shows what the user asked for.
void DebuggerUnitTests::testBreakpointUpdateAnnouncesItIsProceeding()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    const GlobalBreakpoint gbp = createInterpreterBreakpoint();
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    const int modelId = gbp->modelId();

    BreakpointManager::claimBreakpointsForEngine(engine);
    const Breakpoint bp = engine->breakHandler()->findBreakpointByModelId(modelId);
    QVERIFY(bp);
    QVERIFY(backend->answerAsInterpreter(modelId, BreakpointOp::Insert, "1"));
    QCOMPARE(bp->state(), BreakpointInserted);

    engine->breakHandler()->requestBreakpointUpdate(bp);
    QCOMPARE(bp->state(), BreakpointUpdateProceeding);
}

static QString preCheckStepTests(Kit **kit = nullptr, Toolchain **toolchain = nullptr)
{
    const auto buildsForThisMachine = [](Kit *candidate) {
        if (!candidate->isValid())
            return false;
        Toolchain *toolchain = ToolchainKitAspect::cxxToolchain(candidate);
        return toolchain && toolchain->targetAbi() == Abi::hostAbi();
    };
    Kit *usableKit = Utils::findOr(KitManager::kits(), nullptr, buildsForThisMachine);
    if (!usableKit)
        return "no kit of this machine's own architecture to build with";
    Toolchain *usedToolchain = ToolchainKitAspect::cxxToolchain(usableKit);
    if (kit)
        *kit = usableKit;
    if (toolchain)
        *toolchain = usedToolchain;
    return {};
}

// A program small enough to say exactly where a step should land in it.
static const char s_steppingSource[] = R"CPP(
int addOne(int value)
{
    int raised = value + 1; // MARKER: in-callee
    return raised;
}

int main(int argc, char **)
{
    int first = argc;
    int second = addOne(first); // MARKER: at-call
    int third = second + first; // MARKER: after-call
    return third - third;
}
)CPP";

static QTemporaryDir makeTestDir()
{
    QTemporaryDir inBuild(QCoreApplication::applicationDirPath() + "/qtc_debugger_XXXXXX");
    if (inBuild.isValid())
        return inBuild;
    return QTemporaryDir();
}

// Builds that program and runs it up to a marked line, holding it there so a
// test can ask for a step and see where it ends up. It needs no project: a
// compiler and a kit to name the debugger are the whole of it.
class SteppingSession
{
public:
    explicit SteppingSession(const char *source = s_steppingSource,
                             const QStringList &extraFlags = {})
        : m_sourceText(source)
        , m_extraFlags(extraFlags)
    {
        // Nothing here can answer a dialog, and the engine puts one up for a
        // breakpoint it cannot place. A breakpoint that does not take shows
        // up as a session that never stops where it was told to.
        m_warnedAboutBreakpoints = settings().showUnsupportedBreakpointWarning();
        settings().showUnsupportedBreakpointWarning.setValue(false);
    }

    ~SteppingSession()
    {
        QObject::disconnect(m_stoppedConnection);
        settings().showUnsupportedBreakpointWarning.setValue(m_warnedAboutBreakpoints);
        if (m_runControl && m_runControl->isRunning()) {
            m_runControl->initiateStop();
            if (!QTest::qWaitFor([this] { return m_runControl->isStopped(); }, 30000))
                m_runControl->forceStop();
        }
        delete m_runControl;
        if (m_breakpoint)
            m_breakpoint->deleteBreakpoint();
        for (const GlobalBreakpoint &other : std::as_const(m_disabledBreakpoints)) {
            if (other)
                other->setEnabled(true);
        }
    }

    // Empty when the session is up, otherwise why it is not.
    QString start(const QString &marker)
    {
        if (!m_dir.isValid())
            return "no temporary directory to build in";

        Kit *kit = nullptr;
        Toolchain *toolchain = nullptr;
        if (QString reason = preCheckStepTests(&kit, &toolchain); !reason.isEmpty())
            return reason;
        QTC_ASSERT(kit && toolchain, return "kit or toolchain invalid");
        if (m_gdbDap) {
            // gdb only grew its DAP mode along the way.
            if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
                m_skipReason = "The debugger of the kit is not gdb.";
            else if (QVersionNumber::fromString(DebuggerKitAspect::version(kit))
                     < QVersionNumber(14, 0, 50))
                m_skipReason = "The gdb of the kit is too old for its DAP mode.";
            if (!m_skipReason.isEmpty())
                return m_skipReason;
        }

        const FilePath dir = FilePath::fromString(m_dir.path());
        m_source = dir / "stepping.cpp";
        m_executable = (dir / "stepping").withExecutableSuffix();
        if (!m_source.writeFileContents(m_sourceText))
            return "could not write " + m_source.toUserOutput();

        m_line = markerLine(marker);
        if (m_line <= 0)
            return "no line marked " + marker;

        Process compiler;
        if (toolchain->typeId() == ProjectExplorer::Constants::MSVC_TOOLCHAIN_TYPEID) {
            // cl needs the environment of its Visual Studio installation, and
            // its own spelling of what the gcc-style flags say.
            Environment env = Environment::systemEnvironment();
            toolchain->addToEnvironment(env);
            compiler.setEnvironment(env);
            compiler.setWorkingDirectory(dir);
            compiler.setCommand({toolchain->compilerCommand(),
                                 {"/nologo", "/Zi", "/Od", "/EHsc", "/std:c++17",
                                  m_source.nativePath(), "/Fe" + m_executable.nativePath(),
                                  "/link", "/DEBUG"}});
        } else {
            compiler.setCommand({toolchain->compilerCommand(),
                                 QStringList{"-g", "-O0", m_source.nativePath(),
                                             "-o", m_executable.nativePath()}
                                     + m_extraFlags});
        }
        compiler.runBlocking(std::chrono::seconds(60));
        if (compiler.exitCode() != 0 || !m_executable.isExecutableFile())
            return "the inferior would not build: " + compiler.allOutput().left(300);

        // The session the tests run in may hold breakpoints of its own, and
        // CDB takes one on a file of the same name elsewhere for this one.
        for (const GlobalBreakpoint &other : BreakpointManager::globalBreakpoints()) {
            if (other && other->isEnabled() && !m_keptBreakpoints.contains(other)) {
                other->setEnabled(false);
                m_disabledBreakpoints.append(other);
            }
        }

        if (m_breakpointAtMain) {
            BreakpointParameters params(BreakpointAtMain);
            params.enabled = true;
            m_breakpoint = BreakpointManager::createBreakpoint(params);
        } else if (!m_breakOnMain) {
            BreakpointParameters params;
            params.type = BreakpointByFileAndLine;
            params.fileName = m_source;
            params.textPosition = {m_line, -1};
            params.enabled = true;
            params.condition = m_breakpointCondition;
            m_breakpoint = BreakpointManager::createBreakpoint(params);
        }

        QString channel;
        if (m_startServer) {
            const Result<QString> started = m_startServer(m_executable);
            if (!started)
                return started.error();
            channel = *started;
        }

        const QList<QPointer<DebuggerEngine>> before = EngineManager::engines();
        m_runControl = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        m_runControl->setKit(kit);
        DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(m_runControl);
        rp.setInferior(ProcessRunData{CommandLine{m_executable}, dir});
        if (m_gdbDap)
            rp.setCppEngineType(GdbDapEngineType);
        if (m_startServer) {
            // As the rr replay attaches.
            rp.setStartMode(AttachToRemoteServer);
            rp.setUseContinueInsteadOfRun(true);
            rp.setTargetSupportsNonStop(false);
            rp.setRemoteChannel(channel);
            rp.setSymbolFile(m_executable);
        }
        rp.setBreakOnMain(m_breakOnMain);
        QObject::connect(m_runControl, &RunControl::stopped,
                         &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);
        m_stoppedConnection = QObject::connect(m_runControl, &RunControl::stopped,
                                               m_runControl, [this] { m_stopped = true; });
        m_runControl->setRunRecipe(debuggerRecipe(m_runControl, rp));
        // The fixture owns this run control; do not transfer it to the output pane.
        m_runControl->initiateStart();

        // EngineManager holds every engine the application ever made, and other
        // tests leave theirs behind, so take the one that was not there before.
        // A session that has already ended will not stop anywhere any more.
        const bool arrived = QTest::qWaitFor([this, &before] {
            for (const QPointer<DebuggerEngine> &candidate : EngineManager::engines()) {
                if (candidate && !before.contains(candidate))
                    m_engine = candidate;
            }
            if (m_stopped)
                return true;
            // Stopped is not yet arrived: the stack the test reads about comes
            // in after the state does.
            return m_engine && m_engine->state() == InferiorStopOk
                   && m_engine->stackHandler()->currentFrame().line == m_line;
        }, 90000);
        if (!arrived || m_stopped) {
            QString why = "the session never stopped at " + marker;
            if (m_stopped)
                why += ", it ended first";
            if (m_engine) {
                why += ". The end of the log:\n"
                       + m_engine->logWindow()->combinedContents().right(3000);
            }
            return why;
        }
        return {};
    }

    DebuggerEngine *engine() const { return m_engine; }
    FilePath source() const { return m_source; }
    int line() const { return m_line; }
    FilePath sourceFile() const { return FilePath::fromString(m_dir.path()) / "stepping.cpp"; }
    // A breakpoint of the test's own, which start() leaves as it is.
    void keepBreakpoint(const GlobalBreakpoint &breakpoint) { m_keptBreakpoints.append(breakpoint); }

    // Runs the session with gdb's DAP mode instead of its machine interface.
    void useGdbDap() { m_gdbDap = true; }
    // Attaches to a server that startServer starts for the built program and
    // whose channel it returns, instead of running the program.
    void attachToServer(const std::function<Result<QString>(const FilePath &)> &startServer)
    {
        m_startServer = startServer;
    }
    bool hasEnded() const { return m_stopped; }
    // Puts the breakpoint start() runs to under a condition.
    void setBreakpointCondition(const QString &condition) { m_breakpointCondition = condition; }
    // Stops at the main function instead of a breakpoint on the marked line.
    void breakOnMain() { m_breakOnMain = true; }
    // The same through a "Break at main" breakpoint of the view.
    void breakpointAtMain() { m_breakpointAtMain = true; }
    // Why start() did not get to a session that it could test.
    QString skipReason() const { return m_skipReason; }

    int markerLine(const QString &marker) const
    {
        const QStringList lines = QString::fromUtf8(m_sourceText).split('\n');
        for (int i = 0; i < lines.size(); ++i) {
            if (lines.at(i).contains(marker))
                return i + 1;
        }
        return 0;
    }

private:
    QByteArray m_sourceText;
    QStringList m_extraFlags;
    QTemporaryDir m_dir = makeTestDir();
    FilePath m_source;
    FilePath m_executable;
    RunControl *m_runControl = nullptr;
    QMetaObject::Connection m_stoppedConnection;
    bool m_stopped = false;
    QPointer<DebuggerEngine> m_engine;
    GlobalBreakpoint m_breakpoint;
    GlobalBreakpoints m_disabledBreakpoints;
    GlobalBreakpoints m_keptBreakpoints;
    bool m_warnedAboutBreakpoints = false;
    bool m_gdbDap = false;
    std::function<Result<QString>(const FilePath &)> m_startServer;
    QString m_breakpointCondition;
    bool m_breakOnMain = false;
    bool m_breakpointAtMain = false;
    QString m_skipReason;
    int m_line = 0;
};

void DebuggerUnitTests::testGdbConsoleFinish()
{
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of the selected kit is not gdb.");
    const bool useGeneric = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(false);
    const QScopeGuard restoreGeneric([useGeneric] {
        commonSettings().useGenericDebugger.setValue(useGeneric);
    });
    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    const QPointer<DebuggerEngine> engine = session.engine();
    QVERIFY(engine && engine->consoleCommandAdapter());
    bool runRequested = false;
    QObject connectionContext;
    connect(EngineManager::instance(), &EngineManager::engineStateChanged, &connectionContext,
            [engine, &runRequested](DebuggerEngine *changed) {
                if (engine && changed == engine)
                    runRequested |= engine->state() == InferiorRunRequested;
            });
    engine->consoleCommandAdapter()->executeCommand("fin", [](const QString &, auto) {});
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->state() == InferiorStopOk
                             && engine->stackHandler()->currentFrame().function.startsWith("main"),
                             30000);
    QVERIFY(runRequested);
}

void DebuggerUnitTests::testGdbConsoleCommands()
{
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of the selected kit is not gdb.");

    const bool useGeneric = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(false);
    const QScopeGuard restoreGeneric([useGeneric] {
        commonSettings().useGenericDebugger.setValue(useGeneric);
    });

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    const QPointer<DebuggerEngine> engine = session.engine();
    QVERIFY(engine);
    DebuggerConsoleCommandAdapter *adapter = engine->consoleCommandAdapter();
    QVERIFY(adapter);
    QCOMPARE(adapter->commandModeName(), QString("GDB commands"));

    Console *console = debuggerConsole();
    console->clearContents();
    const QScopeGuard clearConsole([console] { console->clearContents(); });
    console->updateModes();
    const QList<QWidget *> toolbarWidgets = console->toolBarWidgets();
    auto *modeSelector = qobject_cast<QComboBox *>(toolbarWidgets.value(0));
    QVERIFY(modeSelector);
    QVERIFY(modeSelector->isEnabled());
    QCOMPARE(modeSelector->itemText(int(ConsoleMode::Backend)), QString("GDB commands"));
    const int originalMode = modeSelector->currentIndex();
    const QScopeGuard restoreMode([modeSelector, originalMode] {
        modeSelector->setCurrentIndex(originalMode);
    });
    modeSelector->setCurrentIndex(int(ConsoleMode::Backend));
    QCOMPARE(console->mode(), ConsoleMode::Backend);
    QCOMPARE(modeSelector->currentText(), QString("GDB commands"));

    QWidget *consoleWidget = console->outputWidget(nullptr);
    auto *consoleView = consoleWidget->findChild<QTreeView *>();
    QVERIFY(consoleView);
    auto *proxyModel = qobject_cast<QAbstractProxyModel *>(consoleView->model());
    QVERIFY(proxyModel);
    auto *consoleModel = qobject_cast<ConsoleItemModel *>(proxyModel->sourceModel());
    QVERIFY(consoleModel);
    console->evaluate("print first");
    const auto hasPrintOutput = [consoleModel] {
        for (int row = 0; row < consoleModel->rowCount(); ++row) {
            const QModelIndex index = consoleModel->index(row, 0);
            if (index.data(ConsoleItem::TypeRole).toInt() != ConsoleItem::InputType
                && index.data(Qt::DisplayRole).toString().contains("= 1")) {
                return true;
            }
        }
        return false;
    };
    QTRY_VERIFY(hasPrintOutput());

    const auto output = std::make_shared<QString>();
    adapter->executeCommand("step not-a-number", [output](const QString &text, auto) {
        *output += text;
    });
    QVERIFY(QTest::qWaitFor([&] { return !output->isEmpty(); }, 30000));
    QVERIFY(!output->isEmpty());
    QCOMPARE(engine->state(), InferiorStopOk);

    output->clear();
    adapter->executeCommand("ru ignored-argument", [output](const QString &text, auto kind) {
        *output += text;
        QCOMPARE(kind, DebuggerConsoleOutputKind::Error);
    });
    QVERIFY(!output->isEmpty());
    QVERIFY(output->contains("run does not accept arguments"));
    QCOMPARE(engine->state(), InferiorStopOk);

    output->clear();
    adapter->executeCommand(
        QString("break %1:%2").arg(session.source().nativePath())
            .arg(session.markerLine("MARKER: after-call")),
        [output](const QString &text, auto) {
        *output += text;
    });
    QVERIFY(QTest::qWaitFor([&] { return !output->isEmpty(); }, 30000));
    QVERIFY2(output->contains("Breakpoint"), qPrintable(*output));

    const int calleeLine = session.markerLine("MARKER: in-callee");
    adapter->executeCommand("step", [](const QString &, auto) {});
    QVERIFY(QTest::qWaitFor([&] {
        return engine && engine->state() == InferiorStopOk
               && engine->stackHandler()->currentFrame().line == calleeLine;
    }, 30000));

    const int afterCallLine = session.markerLine("MARKER: after-call");
    adapter->executeCommand("ru", [](const QString &, auto) {});
    QVERIFY(QTest::qWaitFor([&] {
        return engine && engine->state() == InferiorStopOk
               && engine->stackHandler()->currentFrame().line == afterCallLine;
    }, 30000));

    // A software breakpoint at the assignment's next instruction would mask the
    // watchpoint stop tested below.
    output->clear();
    adapter->executeCommand(
        QString("clear %1:%2").arg(session.source().nativePath()).arg(afterCallLine),
        [output](const QString &text, auto) { *output += text; });
    QTRY_VERIFY_WITH_TIMEOUT(!output->isEmpty(), 30000);

    const int mainLine = session.markerLine("int first = argc;");
    QVERIFY(mainLine > 0);
    bool rejectedStarti = false;
    adapter->executeCommand("starti", [&rejectedStarti](const QString &, auto kind) {
        rejectedStarti = kind == DebuggerConsoleOutputKind::Error;
    });
    QVERIFY(rejectedStarti);
    adapter->executeCommand("star console-argument", [](const QString &, auto) {});
    QVERIFY2(QTest::qWaitFor([&] {
        return engine && engine->state() == InferiorStopOk
               && engine->stackHandler()->currentFrame().line == mainLine;
    }, 30000), qPrintable(engine ? engine->logWindow()->combinedContents().right(4000)
                                : QString("The debugger session already finished.")));
    // start stops before main's first statement; continue to the fixture's breakpoint.
    const int callLine = session.markerLine("MARKER: at-call");
    adapter->executeCommand("cont", [](const QString &, auto) {});
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->state() == InferiorStopOk
                             && engine->stackHandler()->currentFrame().line == callLine, 30000);

    const auto consoleOutputContains = [consoleModel](const QString &text) {
        for (int row = 0; row < consoleModel->rowCount(); ++row) {
            if (consoleModel->index(row, 0).data(Qt::DisplayRole).toString().contains(text))
                return true;
        }
        return false;
    };
    console->evaluate("set variable second = -1");
    console->evaluate("watch second");
    QVERIFY(QTest::qWaitFor([&] { return consoleOutputContains("watchpoint"); }, 30000));
    console->evaluate("continue");
    QVERIFY2(QTest::qWaitFor([&] { return consoleOutputContains("Value changed from"); }, 30000),
             qPrintable(engine ? engine->logWindow()->combinedContents().right(4000)
                               : QString("The debugger session already finished.")));
    QCOMPARE(engine->state(), InferiorStopOk);

    output->clear();
    adapter->executeCommand("print argc", [output](const QString &text, auto) {
        *output += text;
    });
    QVERIFY(QTest::qWaitFor([&] { return !output->isEmpty(); }, 30000));
    QVERIFY2(output->contains("= 2"), qPrintable(*output));
}

void DebuggerUnitTests::testGdbConsoleBreakpointCommands_data()
{
    QTest::addColumn<bool>("resume");
    QTest::newRow("silent-stop") << false;
    QTest::newRow("silent-continue") << true;
}

void DebuggerUnitTests::testGdbConsoleBreakpointCommands()
{
    QFETCH(bool, resume);
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of the selected kit is not gdb.");
    const bool useGeneric = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(false);
    const QScopeGuard restoreGeneric([useGeneric] {
        commonSettings().useGenericDebugger.setValue(useGeneric);
    });
    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    const QPointer<DebuggerEngine> engine = session.engine();
    Console *console = debuggerConsole();
    console->clearContents();
    const QScopeGuard clearConsole([console] { console->clearContents(); });
    console->updateModes();
    auto *view = console->outputWidget(nullptr)->findChild<QTreeView *>();
    QVERIFY(view);
    auto *proxy = qobject_cast<QAbstractProxyModel *>(view->model());
    QVERIFY(proxy);
    auto *model = qobject_cast<ConsoleItemModel *>(proxy->sourceModel());
    QVERIFY(model);
    const auto contains = [model](const QString &text) {
        for (int row = 0; row < model->rowCount(); ++row) {
            if (model->index(row, 0).data(ConsoleItem::ExpressionRole).toString().contains(text))
                return true;
        }
        return false;
    };
    const int afterCall = session.markerLine("MARKER: after-call");
    BreakpointParameters params(BreakpointByFileAndLine);
    params.fileName = session.source();
    params.textPosition = {afterCall, -1};
    params.command = "silent\nprintf \"trace-second=%d\\n\", second";
    if (resume)
        params.command += "\ncontinue";
    const GlobalBreakpoint trace = BreakpointManager::createBreakpoint(params);
    QVERIFY(trace);
    const QScopeGuard removeTrace([trace] {
        if (trace)
            trace->deleteBreakpoint();
    });
    const Breakpoint bp = engine->breakHandler()->findBreakpointByModelId(trace->modelId());
    QVERIFY(bp);
    QTRY_COMPARE_WITH_TIMEOUT(bp->state(), BreakpointInserted, 30000);
    engine->consoleCommandAdapter()->executeCommand("cont", [](const QString &, auto) {});
    QTRY_VERIFY2_WITH_TIMEOUT(contains("trace-second=2"),
        qPrintable(engine ? engine->logWindow()->combinedContents().right(4000)
                          : QString("The debugger session already finished.")), 30000);
    if (resume) {
        QTRY_VERIFY_WITH_TIMEOUT(!engine || engine->state() == DebuggerFinished, 30000);
    } else {
        QTRY_VERIFY_WITH_TIMEOUT(engine->state() == InferiorStopOk
                                 && engine->stackHandler()->currentFrame().line == afterCall, 30000);
        const auto output = std::make_shared<QString>();
        engine->consoleCommandAdapter()->executeCommand("printf \"ordinary-output\\n\"",
            [output](const QString &text, auto) { *output += text; });
        QTRY_VERIFY_WITH_TIMEOUT(!output->isEmpty(), 30000);
        QVERIFY(output->contains("ordinary-output"));
        console->printCommandOutput("output-barrier\n", ConsoleItem::DefaultType);
        QTRY_VERIFY(contains("output-barrier"));
        QVERIFY(!contains("ordinary-output"));
    }
}

void DebuggerUnitTests::testGdbConsoleInterrupt()
{
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of the selected kit is not gdb.");
    const bool useGeneric = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(false);
    const QScopeGuard restoreGeneric([useGeneric] {
        commonSettings().useGenericDebugger.setValue(useGeneric);
    });
    static const char source[] = R"CPP(
volatile int keepRunning = 1;
int main()
{
    volatile unsigned counter = 0; // MARKER: before-loop
    while (keepRunning)
        counter = counter + 1;
    return 0;
}
)CPP";
    SteppingSession session(source);
    const QString problem = session.start("MARKER: before-loop");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    const QPointer<DebuggerEngine> engine = session.engine();
    DebuggerConsoleCommandAdapter *adapter = engine->consoleCommandAdapter();
    QVERIFY(adapter);
    bool requested = false;
    const auto connection = connect(EngineManager::instance(), &EngineManager::engineStateChanged, this,
        [engine, &requested](DebuggerEngine *changed) {
            if (changed == engine)
                requested |= engine->state() == InferiorStopRequested;
        });
    const QScopeGuard disconnectState([connection] { QObject::disconnect(connection); });
    adapter->executeCommand("cont", [](const QString &, auto) {});
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->state() == InferiorRunOk, 30000);
    adapter->executeCommand("interrupt", [](const QString &, auto) {});
    QTRY_VERIFY_WITH_TIMEOUT(engine && engine->state() == InferiorStopOk, 30000);
    QVERIFY(requested);
}

// Asks for a step and waits for the engine to settle somewhere else. Reports
// where it ended up, which is what the test has to say something about.
static StackFrame stepAndSettle(DebuggerEngine *engine, void (DebuggerEngine::*ask)(),
                                QString *complaint)
{
    const StackFrame before = engine->stackHandler()->currentFrame();
    (engine->*ask)();
    const bool moved = QTest::qWaitFor([engine, before] {
        const StackFrame now = engine->stackHandler()->currentFrame();
        return engine->state() == InferiorStopOk
               && (now.function != before.function || now.line != before.line);
    }, 30000);
    const StackFrame after = engine->stackHandler()->currentFrame();
    if (!moved) {
        *complaint = QString("the step never arrived - state %1, still at %2:%3")
                         .arg(engine->state()).arg(after.function).arg(after.line);
    }
    return after;
}

// The generic backends are what these exercise. Nothing here can say anything
// about them when the environment has turned them off.
static QString reasonTheGenericBackendsAreNotUnderTest()
{
    if (isUseGenericDebuggerOverride() && !useGenericDebuggerEnabled())
        return "QTC_USE_GENERIC_DEBUGGER turns the backends under test off.";
    return {};
}

void DebuggerUnitTests::testStepsIntoACalledFunction()
{
    if (const QString reason = reasonTheGenericBackendsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    Toolchain *toolchain = nullptr;
    if (const QString reason = preCheckStepTests(nullptr, &toolchain); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (toolchain->typeId() == ProjectExplorer::Constants::MSVC_TOOLCHAIN_TYPEID)
        QSKIP("MSVC puts the start of a function on its opening brace, which is where "
              "stepping in stops, not on the line after it.");

    const bool wasOn = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(true);
    const QScopeGuard restore([wasOn] { commonSettings().useGenericDebugger.setValue(wasOn); });

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    QString complaint;
    const StackFrame frame = stepAndSettle(session.engine(),
                                           &DebuggerEngine::handleExecStepIn, &complaint);
    QVERIFY2(complaint.isEmpty(), qPrintable(complaint));
    // Backends spell a function with its signature or without it.
    QVERIFY2(frame.function.startsWith("addOne"),
             qPrintable(QString("stepping in at the call landed in %1:%2")
                            .arg(frame.function).arg(frame.line)));
    QCOMPARE(frame.line, session.markerLine("MARKER: in-callee"));
}

void DebuggerUnitTests::testStepsOverACallWithoutEnteringIt()
{
    if (const QString reason = reasonTheGenericBackendsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (const QString reason = preCheckStepTests(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    const bool wasOn = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(true);
    const QScopeGuard restore([wasOn] { commonSettings().useGenericDebugger.setValue(wasOn); });

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    QString complaint;
    const StackFrame frame = stepAndSettle(session.engine(),
                                           &DebuggerEngine::handleExecStepOver, &complaint);
    QVERIFY2(complaint.isEmpty(), qPrintable(complaint));
    QVERIFY2(frame.function.startsWith("main"),
             qPrintable(QString("stepping over the call left main for %1:%2")
                            .arg(frame.function).arg(frame.line)));
    QCOMPARE(frame.line, session.markerLine("MARKER: after-call"));
}

void DebuggerUnitTests::testStepsOutOfACalledFunction()
{
    if (const QString reason = reasonTheGenericBackendsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (const QString reason = preCheckStepTests(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    const bool wasOn = commonSettings().useGenericDebugger();
    commonSettings().useGenericDebugger.setValue(true);
    const QScopeGuard restore([wasOn] { commonSettings().useGenericDebugger.setValue(wasOn); });

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    QVERIFY(session.engine()->stackHandler()->currentFrame().function.startsWith("addOne"));

    QString complaint;
    const StackFrame frame = stepAndSettle(session.engine(),
                                           &DebuggerEngine::handleExecStepOut, &complaint);
    QVERIFY2(complaint.isEmpty(), qPrintable(complaint));
    QVERIFY2(frame.function.startsWith("main"),
             qPrintable(QString("stepping out of addOne landed in %1:%2")
                            .arg(frame.function).arg(frame.line)));
}

// Calls a debugger MCP tool and waits for its answer. Some tools wait for the
// debugger themselves, so the answer can take as long as a step does.
static Result<QJsonObject> callDebuggerTool(const QString &name, const QJsonObject &args = {})
{
    auto answer = std::make_shared<std::optional<Result<QJsonObject>>>();
    callMcpToolForTests(name, args, [answer](Result<QJsonObject> result) { *answer = result; });
    if (!QTest::qWaitFor([answer] { return answer->has_value(); }, 60000))
        return ResultError(QString("The tool \"%1\" never answered.").arg(name));
    return **answer;
}

// QVERIFY2 evaluates its message on success too.
static QString errorOf(const Result<QJsonObject> &result)
{
    return result ? QString() : result.error();
}

static int stopIdOf(const QJsonObject &result)
{
    return result.value("context").toObject().value("stop_id").toInt(-1);
}

static QString threadIdOf(const QJsonObject &result)
{
    return result.value("context").toObject().value("thread_id").toString();
}

static QJsonObject variableNamed(const QJsonObject &variables, const QString &name)
{
    for (const QJsonValue &v : variables.value("variables").toArray()) {
        if (v.toObject().value("name").toString() == name)
            return v.toObject();
    }
    return {};
}

// Puts either the engine's own implementation or the generic front end under
// test, and says why not if the environment has decided that already.
class BackendUnderTest
{
public:
    explicit BackendUnderTest(bool generic)
        : m_wasOn(commonSettings().useGenericDebugger())
    {
        if (kitDebuggerHasOnlyItsImpl()) {
            if (!generic)
                m_reason = "LLDB and CDB always run their Impl.";
        } else if (isUseGenericDebuggerOverride() && useGenericDebuggerEnabled() != generic) {
            m_reason = "QTC_USE_GENERIC_DEBUGGER decides which backends run.";
        }
        commonSettings().useGenericDebugger.setValue(generic);
    }
    ~BackendUnderTest() { commonSettings().useGenericDebugger.setValue(m_wasOn); }

    QString reasonItIsNotUnderTest() const { return m_reason; }

private:
    static bool kitDebuggerHasOnlyItsImpl()
    {
        Kit *kit = nullptr;
        if (!preCheckStepTests(&kit).isEmpty())
            return false;
        const DebuggerEngineType type = DebuggerKitAspect::engineType(kit);
        return type == LldbEngineType || type == CdbEngineType;
    }

    bool m_wasOn = false;
    QString m_reason;
};

static void addBackendRows()
{
    QTest::addColumn<bool>("generic");
    QTest::newRow("engine") << false;
    QTest::newRow("generic") << true;
}

static const char s_plainMainSource[] = R"(
int main()
{
    return 0; // MARKER: main
}
)";

static const char s_qMainSource[] = R"(
int qMain(int, char **)
{
    return 0; // MARKER: main
}

int main(int argc, char **argv)
{
    return qMain(argc, argv);
}
)";

void DebuggerUnitTests::testGdbBreakOnMain_data()
{
    QTest::addColumn<bool>("generic");
    QTest::addColumn<QByteArray>("source");
    QTest::addColumn<QString>("function");
    QTest::addColumn<bool>("breakpoint");
    QTest::newRow("engine, main") << false << QByteArray(s_plainMainSource) << "main" << false;
    QTest::newRow("engine, qMain") << false << QByteArray(s_qMainSource) << "qMain" << false;
    QTest::newRow("generic, main") << true << QByteArray(s_plainMainSource) << "main" << false;
    QTest::newRow("generic, qMain") << true << QByteArray(s_qMainSource) << "qMain" << false;
    QTest::newRow("engine, qMain, breakpoint")
        << false << QByteArray(s_qMainSource) << "qMain" << true;
    QTest::newRow("generic, qMain, breakpoint")
        << true << QByteArray(s_qMainSource) << "qMain" << true;
}

void DebuggerUnitTests::testGdbBreakOnMain()
{
    QFETCH(bool, generic);
    QFETCH(QByteArray, source);
    QFETCH(QString, function);
    QFETCH(bool, breakpoint);
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of the selected kit is not gdb.");
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(source.constData());
    if (breakpoint)
        session.breakpointAtMain();
    else
        session.breakOnMain();
    const QString problem = session.start("MARKER: main");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    QVERIFY(session.engine()->stackHandler()->currentFrame().function.startsWith(function));
}

// The engines that report the threads of a stop one by one, after its stack.
static void addBackendRowsWithGdbDap()
{
    QTest::addColumn<bool>("generic");
    QTest::addColumn<bool>("gdbDap");
    QTest::newRow("engine") << false << false;
    QTest::newRow("generic") << true << false;
    QTest::newRow("gdb-dap") << false << true;
}

static QByteArray rspPacket(const QByteArray &payload)
{
    uchar sum = 0;
    for (const char c : payload)
        sum += uchar(c);
    return '$' + payload + '#' + QByteArray::number(sum, 16).rightJustified(2, '0');
}

// Hands each complete packet at the front of a stream to relay and returns what
// is to be passed on. Anything outside a packet, like acks, passes as it is.
static QByteArray relayRspPackets(QByteArray &stream,
                                  const std::function<QByteArray(const QByteArray &,
                                                                 const QByteArray &)> &relay)
{
    QByteArray out;
    while (!stream.isEmpty()) {
        const qsizetype start = stream.indexOf('$');
        if (start < 0) {
            out += stream;
            stream.clear();
            break;
        }
        out += stream.left(start);
        stream.remove(0, start);
        const qsizetype end = stream.indexOf('#');
        if (end < 0 || stream.size() < end + 3)
            break;
        out += relay(stream.mid(1, end - 1), stream.left(end + 3));
        stream.remove(0, end + 3);
    }
    return out;
}

// Stands between gdb and a gdbserver and passes the server off as one that
// keeps the history of the program, like rr's replay server. A request to go
// backwards stops the program where it is, and is counted. While holding, the
// request runs until gdb interrupts it.
class ReverseReplayProxy : public QObject
{
public:
    explicit ReverseReplayProxy(quint16 serverPort)
        : m_serverPort(serverPort)
    {
        m_listener.listen(QHostAddress::LocalHost);
        connect(&m_listener, &QTcpServer::newConnection, this, &ReverseReplayProxy::accept);
    }

    quint16 port() const { return m_listener.serverPort(); }

    QByteArrayList reversePackets;
    bool holding = false;

private:
    void accept()
    {
        m_gdb = m_listener.nextPendingConnection();
        m_server.connectToHost(QHostAddress::LocalHost, m_serverPort);
        if (!m_server.waitForConnected(10000)) {
            m_gdb->close();
            return;
        }
        connect(m_gdb, &QTcpSocket::readyRead, this, [this] {
            m_fromGdb += m_gdb->readAll();
            QByteArray toServer = relayRspPackets(m_fromGdb, [this](const QByteArray &payload,
                                                                    const QByteArray &packet) {
                if (payload != "bc" && payload != "bs")
                    return packet;
                reversePackets.append(payload);
                m_reverseRunning = holding;
                m_gdb->write(holding ? QByteArray("+") : '+' + rspPacket("S05"));
                return QByteArray();
            });
            if (m_reverseRunning && toServer.contains('\x03')) {
                toServer.replace('\x03', QByteArray());
                m_reverseRunning = false;
                m_gdb->write(rspPacket("S02"));
            }
            m_server.write(toServer);
        });
        connect(&m_server, &QTcpSocket::readyRead, this, [this] {
            m_fromServer += m_server.readAll();
            m_gdb->write(relayRspPackets(m_fromServer, [](const QByteArray &payload,
                                                          const QByteArray &packet) {
                if (!payload.contains("PacketSize="))
                    return packet;
                // gdb acks the made up stop reply then, which keeps it apart
                // from the packets that follow it.
                QByteArrayList features = payload.split(';');
                features.removeAll("QStartNoAckMode+");
                features << "ReverseContinue+" << "ReverseStep+";
                return rspPacket(features.join(';'));
            }));
        });
        connect(m_gdb, &QTcpSocket::disconnected, &m_server, &QTcpSocket::disconnectFromHost);
        connect(&m_server, &QTcpSocket::disconnected, m_gdb, &QTcpSocket::disconnectFromHost);
    }

    QTcpServer m_listener;
    QTcpSocket m_server;
    QTcpSocket *m_gdb = nullptr;
    quint16 m_serverPort = 0;
    QByteArray m_fromGdb;
    QByteArray m_fromServer;
    bool m_reverseRunning = false;
};

void DebuggerUnitTests::testReplayTargetRunsBackwards_data()
{
    addBackendRows();
}

// gdb finds out that the target keeps a history, and Continue and Step Out then
// ask the target to go backwards, also when the settings leave reversing off.
void DebuggerUnitTests::testReplayTargetRunsBackwards()
{
    QFETCH(bool, generic);
    if (!HostOsInfo::isLinuxHost())
        QSKIP("The stand-in for a replay server is a gdbserver on Linux.");
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("The debugger of the kit is not gdb.");
    const FilePath gdbServer = FilePath("gdbserver").searchInPath();
    if (!gdbServer.isExecutableFile())
        QSKIP("There is no gdbserver.");
    BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    BoolAspect &enableReverse = settings().enableReverseDebugging;
    const QScopeGuard restoreReverse([&enableReverse, enabled = enableReverse()] {
        enableReverse.setValue(enabled);
    });
    enableReverse.setValue(false);

    Process server;
    std::unique_ptr<ReverseReplayProxy> proxy;
    SteppingSession session;
    session.attachToServer([&](const FilePath &executable) -> Result<QString> {
        server.setCommand({gdbServer, {"--once", "127.0.0.1:0", executable.nativePath()}});
        server.start();
        static const QRegularExpression listening("Listening on port (\\d+)");
        QString output;
        QRegularExpressionMatch match;
        std::ignore = QTest::qWaitFor([&] {
            output += server.readAllStandardError();
            match = listening.match(output);
            return match.hasMatch() || server.state() == ProcessState::NotRunning;
        }, 30000);
        if (!match.hasMatch())
            return ResultError("gdbserver did not start: " + output);
        proxy = std::make_unique<ReverseReplayProxy>(match.captured(1).toUShort());
        return QString("127.0.0.1:%1").arg(proxy->port());
    });
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    DebuggerEngine *engine = session.engine();

    // Engines of earlier sessions keep their buttons, disabled.
    const QList<QAction *> offered = Utils::filtered(toolBarActions(s_reverseText),
                                                     [](QAction *action) {
        return action->isVisible() && action->isEnabled();
    });
    QCOMPARE(offered.size(), 1);
    offered.first()->trigger();
    QVERIFY(engine->isReverseDebugging());

    // Going forward instead ends the program or stops it in main, and the
    // proxy sees no request then.
    const auto wentBack = [&](qsizetype requests) {
        return QTest::qWaitFor([&] {
            return session.hasEnded()
                   || (proxy->reversePackets.size() == requests
                       && engine->state() == InferiorStopOk);
        }, 30000) && !session.hasEnded();
    };
    engine->handleExecContinue();
    QVERIFY(wentBack(1));
    QCOMPARE(proxy->reversePackets.first(), "bc");
    engine->handleExecStepOut();
    QVERIFY(wentBack(2));

    // A breakpoint set meanwhile needs the inferior stopped for a moment. It
    // goes on backwards afterwards, or runs to its end.
    proxy->holding = true;
    const auto runsBack = [&](qsizetype requests) {
        return QTest::qWaitFor([&] {
            return session.hasEnded()
                   || (proxy->reversePackets.size() == requests
                       && engine->state() == InferiorRunOk);
        }, 30000) && !session.hasEnded();
    };
    engine->handleExecContinue();
    QVERIFY(runsBack(3));
    BreakpointParameters params;
    params.type = BreakpointByFunction;
    params.functionName = "main";
    const GlobalBreakpoint gbp = BreakpointManager::createBreakpoint(params);
    QVERIFY(gbp);
    const QScopeGuard removeBreakpoint([gbp] { gbp->removeBreakpointFromModel(); });
    QVERIFY2(runsBack(4), "the inferior did not go on backwards after a temporary stop");
    QCOMPARE(proxy->reversePackets.last(), "bc");
    engine->handleExecInterrupt();
    QVERIFY(QTest::qWaitFor([&] { return engine->state() == InferiorStopOk; }, 30000));
}

// One thread stops at a breakpoint while another, created after it, runs on
// in code of its own. Neither waits in a library, so both have a source line,
// which is also why the flags are not atomics: their loads are calls at -O0.
static const char s_hitterAndStepperSource[] = R"CPP(
#include <thread>

volatile bool stepperStarted = false;
volatile bool done = false;
volatile int spins = 0;

void hitter()
{
    while (!stepperStarted) {
    }
    spins = 0; // MARKER: hit
    while (!done) {
    }
}

void stepper()
{
    stepperStarted = true;
    while (!done) {
        spins = spins + 1;
        spins = spins - 1;
    }
}

int main()
{
    std::thread first(hitter);
    std::thread second(stepper);
    first.join();
    second.join();
}
)CPP";

// Only LLDB reports why each thread stopped, and a thread keeps that reason
// for as long as it does not run.
static QString reasonTheThreadStopReasonsAreNotUnderTest()
{
    if (const QString reason = reasonTheGenericBackendsAreNotUnderTest(); !reason.isEmpty())
        return reason;
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        return reason;
    if (DebuggerKitAspect::engineType(kit) != LldbEngineType)
        return "Only LLDB reports why each thread stopped.";
    return {};
}

static ThreadItem *threadIn(DebuggerEngine *engine, const QString &function)
{
    return engine->threadsHandler()->findItemAtLevel<1>([&function](ThreadItem *thread) {
        return thread->threadData.function.startsWith(function);
    });
}

// Selects the thread the way a click in the Threads view does, and waits for
// the stack to show it.
static QString selectThreadIn(DebuggerEngine *engine, const QString &function)
{
    ThreadItem *thread = nullptr;
    const bool listed = QTest::qWaitFor([engine, &function, &thread] {
        thread = threadIn(engine, function);
        return thread != nullptr;
    }, 30000);
    if (!listed) {
        QStringList listedThreads;
        engine->threadsHandler()->forItemsAtLevel<1>([&listedThreads](ThreadItem *thread) {
            listedThreads.append(thread->id() + ':' + thread->threadData.function);
        });
        return "no thread in " + function + " was listed, only " + listedThreads.join(", ");
    }
    QAbstractItemModel *model = engine->threadsHandler()->model();
    model->setData(engine->threadsHandler()->indexForItem(thread), {},
                   BaseTreeView::ItemActivatedRole);
    const bool shown = QTest::qWaitFor([engine, &function] {
        return engine->stackHandler()->currentFrame().function.startsWith(function);
    }, 30000);
    if (!shown) {
        return "the stack never showed the thread in " + function + ", but "
               + engine->stackHandler()->currentFrame().function;
    }
    return {};
}

void DebuggerUnitTests::testStepsInTheSelectedThreadWhileAnotherSitsAtABreakpoint()
{
    if (const QString reason = reasonTheThreadStopReasonsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    const BackendUnderTest backend(true);
    SteppingSession session(s_hitterAndStepperSource, {"-std=c++17", "-pthread"});
    const QString problem = session.start("MARKER: hit");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    QVERIFY(session.engine()->stackHandler()->currentFrame().function.startsWith("hitter"));

    const QString selected = selectThreadIn(session.engine(), "stepper");
    QVERIFY2(selected.isEmpty(), qPrintable(selected));

    // Stepping a line runs the stepping thread alone, so the hitter still
    // answers with the breakpoint it stopped at, and it has the lower number.
    QString complaint;
    const StackFrame frame = stepAndSettle(session.engine(),
                                           &DebuggerEngine::handleExecStepOver, &complaint);
    QVERIFY2(complaint.isEmpty(), qPrintable(complaint));
    QVERIFY2(frame.function.startsWith("stepper"),
             qPrintable(QString("stepping in stepper() showed the stop in %1:%2")
                            .arg(frame.function).arg(frame.line)));
}

void DebuggerUnitTests::testShowsAThreadThatSitsAtABreakpoint()
{
    if (const QString reason = reasonTheThreadStopReasonsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    const BackendUnderTest backend(true);
    SteppingSession session(s_hitterAndStepperSource, {"-std=c++17", "-pthread"});
    const QString problem = session.start("MARKER: hit");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    // The current thread is marked as that, so the mark of a breakpoint only
    // shows on another one.
    const QString selected = selectThreadIn(session.engine(), "stepper");
    QVERIFY2(selected.isEmpty(), qPrintable(selected));

    ThreadsHandler *handler = session.engine()->threadsHandler();
    ThreadItem *hitter = threadIn(session.engine(), "hitter");
    ThreadItem *stepper = threadIn(session.engine(), "stepper");
    QVERIFY(hitter && stepper);
    QCOMPARE(hitter->threadData.stopReason, StopReason::Breakpoint);

    const Breakpoint bp = session.engine()->breakHandler()->findBreakpointByResponseId(
        hitter->threadData.stopBreakpoint);
    QVERIFY2(bp, qPrintable("the hitter stopped at an unknown breakpoint \""
                            + hitter->threadData.stopBreakpoint + '"'));
    QCOMPARE(bp->textPosition().line, session.markerLine("MARKER: hit"));

    const QModelIndex hitterIndex = handler->indexForItem(hitter);
    QCOMPARE(hitterIndex.siblingAtColumn(ThreadData::StateColumn).data().toString(),
             Tr::tr("Stopped at breakpoint %1").arg(hitter->threadData.stopBreakpoint));
    const QImage shown = hitterIndex.data(Qt::DecorationRole).value<QIcon>().pixmap(16).toImage();
    QVERIFY2(shown == Icons::BREAKPOINT.icon().pixmap(16).toImage(),
             "the thread at the breakpoint carries no breakpoint mark");

    const QModelIndex stepperIndex = handler->indexForItem(stepper);
    QVERIFY(stepperIndex.data(Qt::DecorationRole).value<QIcon>().pixmap(16).toImage()
            != Icons::BREAKPOINT.icon().pixmap(16).toImage());

    // A console command reloads the threads, now with another one current.
    // The thread the stop is shown in is the only one at a breakpoint.
    QSignalSpy reported(handler, &ThreadsHandler::threadsReported);
    session.engine()->executeDebuggerCommand("version");
    QVERIFY2(reported.wait(30000), "the threads were not reported after a console command");
    // The log is written in batches, and in order: a message would have come
    // before the marker.
    const QString marker = "-- the threads of the console command are in --";
    session.engine()->showMessage(marker, LogMisc);
    QString log;
    const bool marked = QTest::qWaitFor([&session, &log, &marker] {
        log = session.engine()->logWindow()->combinedContents();
        return log.contains(marker);
    }, 30000);
    QVERIFY2(marked, "the marker never reached the log");
    QVERIFY2(!log.contains("stopped at a breakpoint as well"),
             qPrintable("the log counts other threads at the breakpoint:\n" + log.right(2000)));
}

// Threads that run into the same breakpoint over and over, all at once.
static const char s_crowdedBreakpointSource[] = R"CPP(
#include <atomic>
#include <thread>
#include <vector>

std::atomic<bool> go{false};
volatile long sink = 0;

void work(int value)
{
    sink += value; // MARKER: hit
}

int main()
{
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([t] {
            while (!go) {
            }
            for (int k = 0; k < 100000; ++k)
                work(t);
        });
    }
    go = true;
    for (std::thread &thread : threads)
        thread.join();
}
)CPP";

void DebuggerUnitTests::testCountsTheOtherThreadsStoppedAtABreakpoint()
{
    if (const QString reason = reasonTheThreadStopReasonsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    const BackendUnderTest backend(true);
    SteppingSession session(s_crowdedBreakpointSource, {"-std=c++17", "-pthread"});
    const QString problem = session.start("MARKER: hit");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    DebuggerEngine *engine = session.engine();

    int reports = 0;
    QObject::connect(engine->threadsHandler(), &ThreadsHandler::threadsReported,
                     engine, [&reports] { ++reports; });

    // Which threads arrive at the breakpoint together is up to the scheduler,
    // so the stops are taken until one has several.
    const auto threadsAtBreakpoint = [engine] {
        int count = 0;
        engine->threadsHandler()->forItemsAtLevel<1>([&count](ThreadItem *thread) {
            if (thread->isAtBreakpoint())
                ++count;
        });
        return count;
    };
    int atBreakpoint = 0;
    for (int stop = 0; stop < 50 && atBreakpoint < 2; ++stop) {
        const int before = reports;
        engine->handleExecContinue();
        const bool stopped = QTest::qWaitFor([engine, &reports, before] {
            return engine->state() == InferiorStopOk && reports > before;
        }, 30000);
        QVERIFY2(stopped, qPrintable(QString("stop %1 never arrived").arg(stop)));
        atBreakpoint = threadsAtBreakpoint();
    }
    if (atBreakpoint < 2)
        QSKIP("No two threads arrived at the breakpoint together in 50 stops.");

    const QString expected = Tr::tr("%n other threads stopped at a breakpoint as well.",
                                    nullptr, atBreakpoint - 1);
    const bool shown = QTest::qWaitFor([engine, &expected] {
        return engine->logWindow()->combinedContents().contains(expected);
    }, 30000);
    QVERIFY2(shown, qPrintable("\"" + expected + "\" never appeared. The end of the log:\n"
                               + engine->logWindow()->combinedContents().right(2000)));
}

// A thread that aborts, while the others wait for it.
static const char s_abortingThreadSource[] = R"CPP(
#include <cstdlib>
#include <thread>

void aborter()
{
    std::abort();
}

int main()
{
    int started = 1; // MARKER: start
    std::thread thread(aborter);
    thread.join();
    return started;
}
)CPP";

void DebuggerUnitTests::testNamesTheSignalAThreadStoppedBy()
{
    if (const QString reason = reasonTheThreadStopReasonsAreNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    // The box would wait for a click nobody makes.
    const bool boxWasOn = settings().useMessageBoxForSignals();
    settings().useMessageBoxForSignals.setValue(false);
    const QScopeGuard restoreBox([boxWasOn] {
        settings().useMessageBoxForSignals.setValue(boxWasOn);
    });

    const BackendUnderTest backend(true);
    SteppingSession session(s_abortingThreadSource, {"-std=c++17", "-pthread"});
    const QString problem = session.start("MARKER: start");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    DebuggerEngine *engine = session.engine();

    engine->handleExecContinue();
    ThreadItem *signalled = nullptr;
    const bool stopped = QTest::qWaitFor([engine, &signalled] {
        if (engine->state() != InferiorStopOk)
            return false;
        signalled = engine->threadsHandler()->findItemAtLevel<1>([](ThreadItem *thread) {
            return thread->threadData.stopReason == StopReason::Signal;
        });
        return signalled != nullptr;
    }, 30000);
    QVERIFY2(stopped, "no thread was reported as stopped by a signal");

    const QModelIndex index = engine->threadsHandler()->indexForItem(signalled);
    QCOMPARE(index.siblingAtColumn(ThreadData::StateColumn).data().toString(),
             Tr::tr("Stopped by signal %1").arg("SIGABRT"));
}

// Threads that each run into the breakpoint once, at about the same time, and
// then wait without coming back to it.
static const char s_onceEachSource[] = R"CPP(
#include <thread>
#include <vector>

volatile bool go = false;
volatile bool done = false;
volatile int sink = 0;

void hit(int value)
{
    sink = value; // MARKER: hit
}

int main()
{
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([t] {
            while (!go) {
            }
            hit(t);
            while (!done) {
            }
        });
    }
    go = true;
    for (std::thread &thread : threads)
        thread.join();
}
)CPP";

void DebuggerUnitTests::testMarksTheBreakpointHitsGdbHoldsBack_data()
{
    QTest::addColumn<bool>("generic");
    QTest::addColumn<QString>("condition");
    QTest::newRow("engine") << false << QString();
    QTest::newRow("generic") << true << QString();
    QTest::newRow("engine-conditional") << false << QString("value == 0");
    QTest::newRow("generic-conditional") << true << QString("value == 0");
}

void DebuggerUnitTests::testMarksTheBreakpointHitsGdbHoldsBack()
{
    QFETCH(bool, generic);
    QFETCH(QString, condition);
    Kit *kit = nullptr;
    if (const QString reason = preCheckStepTests(&kit); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (DebuggerKitAspect::engineType(kit) != GdbEngineType)
        QSKIP("Only gdb holds breakpoint hits back for later stops.");
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_onceEachSource, {"-std=c++17", "-pthread"});
    session.setBreakpointCondition(condition);
    const QString problem = session.start("MARKER: hit");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    DebuggerEngine *engine = session.engine();
    ThreadsHandler *handler = engine->threadsHandler();
    const int hitLine = session.markerLine("MARKER: hit");

    int reports = 0;
    QObject::connect(handler, &ThreadsHandler::threadsReported, engine, [&reports] { ++reports; });
    const auto atHit = [hitLine](ThreadItem *thread) {
        return thread->threadData.function.startsWith("hit")
               && thread->threadData.lineNumber == hitLine;
    };
    QVERIFY2(QTest::qWaitFor([handler, &atHit] {
                 return handler->currentThread() && atHit(handler->currentThread());
             }, 30000),
             "the threads of the first stop never arrived");

    if (!condition.isEmpty()) {
        // gdb drops a held-back hit whose condition is false when it gets to
        // it, so it is no hit to show. The threads asked for again are
        // reported after those of the stop and the note that comes with them.
        const int before = reports;
        engine->updateAll();
        QVERIFY2(QTest::qWaitFor([&reports, before] { return reports > before; }, 30000),
                 "the threads were never reported again");
        const Thread current = handler->currentThread();
        QVERIFY(current);
        int atBreakpoint = 0;
        QStringList marked;
        handler->forItemsAtLevel<1>([&](ThreadItem *thread) {
            if (thread == current)
                return;
            if (atHit(thread))
                ++atBreakpoint;
            if (thread->threadData.stopPending)
                marked.append(thread->id());
        });
        QVERIFY2(marked.isEmpty(),
                 qPrintable("marked as holding a hit back: " + marked.join(',')));
        QVERIFY2(!engine->logWindow()->combinedContents().contains("which continuing shows"),
                 "the stop says that continuing shows other hits");
        if (atBreakpoint == 0)
            QSKIP("No other thread arrived at the breakpoint together.");
        return;
    }

    // Every thread hits once, so one that sits at the breakpoint without
    // having been shown there has a hit held back, and one that was shown
    // there has none left.
    QSet<QString> shown;
    bool sawHeldBack = false;
    for (int stop = 0; stop < 8; ++stop) {
        const Thread current = handler->currentThread();
        QVERIFY(current);
        QVERIFY2(!current->threadData.stopPending, "the thread shown has its hit held back");
        QVERIFY2(!shown.contains(current->id()),
                 qPrintable("thread " + current->id() + " was shown at the breakpoint twice"));
        shown.insert(current->id());

        int heldBack = 0;
        QStringList wrong;
        handler->forItemsAtLevel<1>([&](ThreadItem *thread) {
            if (thread == current)
                return;
            const bool expected = atHit(thread) && !shown.contains(thread->id());
            if (expected)
                ++heldBack;
            if (thread->threadData.stopPending != expected) {
                wrong.append(QString("%1 (%2:%3, %4)")
                                 .arg(thread->id(), thread->threadData.function)
                                 .arg(thread->threadData.lineNumber)
                                 .arg(QLatin1String(thread->threadData.stopPending ? "marked"
                                                                                    : "unmarked")));
            }
        });
        QVERIFY2(wrong.isEmpty(), qPrintable(QString("at stop %1, shown so far %2: %3")
                                                 .arg(stop)
                                                 .arg(QStringList(shown.values()).join(','))
                                                 .arg(wrong.join("; "))));
        if (heldBack > 0 && !sawHeldBack) {
            sawHeldBack = true;
            const QString note = Tr::tr("%n other threads hit a breakpoint, which continuing "
                                        "shows.", nullptr, heldBack);
            QVERIFY2(QTest::qWaitFor([engine, &note] {
                         return engine->logWindow()->combinedContents().contains(note);
                     }, 30000),
                     qPrintable("\"" + note + "\" never appeared"));
        }
        if (shown.size() == 8)
            break;

        const int before = reports;
        engine->handleExecContinue();
        QVERIFY2(QTest::qWaitFor([engine, &reports, before] {
                     return engine->state() == InferiorStopOk && reports > before;
                 }, 30000),
                 qPrintable(QString("stop %1 never arrived").arg(stop + 1)));
    }
    if (!sawHeldBack)
        QSKIP("No two threads arrived at the breakpoint together.");
}

void DebuggerUnitTests::testMcpStepWaitsForTheNewStop_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpStepWaitsForTheNewStop()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> before = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(before, qPrintable(errorOf(before)));
    const int stopBefore = stopIdOf(*before);
    QVERIFY(stopBefore > 0);

    const Result<QJsonObject> step
        = callDebuggerTool("debugger_step_over", {{"wait_for_completion", true}});
    QVERIFY2(step, qPrintable(errorOf(step)));
    QCOMPARE(step->value("status").toString(), QString("completed"));
    QCOMPARE(stopIdOf(*step), stopBefore + 1);

    // Completed means the data is there: nothing more to wait for.
    const Result<QJsonObject> stack
        = callDebuggerTool("debugger_get_call_stack", {{"timeout_ms", 0}});
    QVERIFY2(stack, qPrintable(errorOf(stack)));
    QCOMPARE(stopIdOf(*stack), stopBefore + 1);
    const QJsonObject top = stack->value("frames").toArray().first().toObject();
    QCOMPARE(top.value("line").toInt(), session.markerLine("MARKER: after-call"));

    const Result<QJsonObject> variables
        = callDebuggerTool("debugger_get_variables", {{"timeout_ms", 0}});
    QVERIFY2(variables, qPrintable(errorOf(variables)));
    QCOMPARE(stopIdOf(*variables), stopBefore + 1);
    QCOMPARE(variableNamed(*variables, "second").value("value").toString(), QString("2"));
}

void DebuggerUnitTests::testMcpOperationIsNotCompleteBeforeTheStop_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpOperationIsNotCompleteBeforeTheStop()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    // These answer without returning to the event loop, so the step cannot
    // have finished in between. Should one not answer right away, its answer
    // comes after this function has returned.
    const auto step = std::make_shared<std::optional<Result<QJsonObject>>>();
    callMcpToolForTests("debugger_step_over", {},
                        [step](Result<QJsonObject> result) { *step = result; });
    QVERIFY(step->has_value() && **step);
    const QString status = (**step)->value("status").toString();
    QVERIFY2(status == "accepted" || status == "in_progress", qPrintable(status));

    const auto early = std::make_shared<std::optional<Result<QJsonObject>>>();
    callMcpToolForTests("debugger_get_call_stack", {{"timeout_ms", 0}},
                        [early](Result<QJsonObject> result) { *early = result; });
    QVERIFY(early->has_value());
    QVERIFY2(!**early, "the stack of the stop before the step was presented as current");

    const int id = (**step)->value("operation_id").toInt();
    const Result<QJsonObject> waited
        = callDebuggerTool("debugger_wait_for_operation", {{"operation_id", id}});
    QVERIFY2(waited, qPrintable(errorOf(waited)));
    QCOMPARE(waited->value("status").toString(), QString("completed"));
    QCOMPARE(waited->value("operation_id").toInt(), id);
}

void DebuggerUnitTests::testMcpResumeThatFailsKeepsTheStop_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpResumeThatFailsKeepsTheStop()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    // gdb has no frame above main to finish into, the others step out into
    // the runtime that called it.
    if (!session.engine()->debuggerName().startsWith("GDB"))
        QSKIP("Only gdb refuses to step out of main.");

    const Result<QJsonObject> before = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(before, qPrintable(errorOf(before)));

    const Result<QJsonObject> step
        = callDebuggerTool("debugger_step_out", {{"wait_for_completion", true}});
    QVERIFY2(step, qPrintable(errorOf(step)));
    QCOMPARE(step->value("status").toString(), QString("failed"));

    const Result<QJsonObject> after
        = callDebuggerTool("debugger_get_call_stack", {{"timeout_ms", 0}});
    QVERIFY2(after, qPrintable(errorOf(after)));
    QCOMPARE(stopIdOf(*after), stopIdOf(*before));
}

void DebuggerUnitTests::testMcpSelectFrameWaitsForItsLocals_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpSelectFrameWaitsForItsLocals()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> inCallee = callDebuggerTool("debugger_get_variables");
    QVERIFY2(inCallee, qPrintable(errorOf(inCallee)));
    QVERIFY(!variableNamed(*inCallee, "value").isEmpty());

    const Result<QJsonObject> select
        = callDebuggerTool("debugger_select_frame", {{"level", 1}, {"wait_for_completion", true}});
    QVERIFY2(select, qPrintable(errorOf(select)));
    QCOMPARE(select->value("status").toString(), QString("completed"));
    QCOMPARE(select->value("context").toObject().value("frame_level").toInt(), 1);

    const Result<QJsonObject> inCaller
        = callDebuggerTool("debugger_get_variables", {{"timeout_ms", 0}});
    QVERIFY2(inCaller, qPrintable(errorOf(inCaller)));
    QCOMPARE(inCaller->value("context").toObject().value("frame_level").toInt(), 1);
    QVERIFY(!variableNamed(*inCaller, "first").isEmpty());
    QVERIFY(variableNamed(*inCaller, "value").isEmpty());
}

void DebuggerUnitTests::testMcpSelectFrameBeforeTheStopsLocals_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpSelectFrameBeforeTheStopsLocals()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    // The locals of frame 0 can still be on their way, and when they arrive,
    // frame 1 is current. They must not pass for the locals of frame 1.
    McpSessionState *state = McpSessionState::forEngine(session.engine());
    WatchHandler *watch = session.engine()->watchHandler();
    QStringList passedForCurrent;
    QObject receiver;
    QObject::connect(watch->model(), &WatchModelBase::updateFinished, &receiver, [&] {
        if (state->isLocalsReady() && !watch->findItem("local.first"))
            passedForCurrent.append(state->context().value("frame_level").toVariant().toString());
    });

    const Result<QJsonObject> select
        = callDebuggerTool("debugger_select_frame", {{"level", 1}, {"wait_for_completion", true}});
    QVERIFY2(select, qPrintable(errorOf(select)));
    QCOMPARE(select->value("status").toString(), QString("completed"));
    QVERIFY2(passedForCurrent.isEmpty(),
             qPrintable("locals without \"first\" passed for frame "
                        + passedForCurrent.join(", ")));

    const Result<QJsonObject> inCaller
        = callDebuggerTool("debugger_get_variables", {{"timeout_ms", 0}});
    QVERIFY2(inCaller, qPrintable(errorOf(inCaller)));
    QCOMPARE(inCaller->value("context").toObject().value("frame_level").toInt(), 1);
    QVERIFY(!variableNamed(*inCaller, "first").isEmpty());
}

void DebuggerUnitTests::testLocalsOfAFrameSelectedEarlyKeepNothingOfTheOtherFrame_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testLocalsOfAFrameSelectedEarlyKeepNothingOfTheOtherFrame()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    WatchHandler *watch = session.engine()->watchHandler();
    int started = 0;
    int finished = 0;
    QObject receiver;
    QObject::connect(watch->model(), &WatchModelBase::updateStarted, &receiver, [&started] {
        ++started;
    });
    QObject::connect(watch->model(), &WatchModelBase::updateFinished, &receiver, [&finished] {
        ++finished;
    });

    // The locals of frame 0 can still be on their way, and arrive after
    // frame 1 has asked for its own.
    session.engine()->activateFrame(1);
    QVERIFY(QTest::qWaitFor([&] {
        return started > 0 && finished >= started && watch->findItem("local.first");
    }, 30000));
    QVERIFY2(!watch->findItem("local.value"), "a local of frame 0 is shown for frame 1");
}

void DebuggerUnitTests::testAChangedValueStopsLookingChangedOnceTheDebuggeeRuns_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testAChangedValueStopsLookingChangedOnceTheDebuggeeRuns()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    WatchHandler *watch = session.engine()->watchHandler();
    WatchItem *item = nullptr;
    QVERIFY(QTest::qWaitFor([&] {
        item = watch->findItem("local.value");
        return item && !item->value.isEmpty();
    }, 30000));

    // A value that differs from what was cached at the previous stop reads as
    // changed ...
    watch->resetValueCache();
    item->value = "not what was shown before";
    const QModelIndex index = watch->model()->indexForItem(item);
    QVERIFY(watch->model()->data(index, LocalsValueChangedRole).toBool());
    // ... but once the debuggee runs, the whole stop is stale, and marking
    // the value red would present it as freshly arrived.
    watch->scheduleResetLocation();
    QVERIFY(!watch->model()->data(index, LocalsValueChangedRole).toBool());
}

// Forces a known foreground color through the model so the painted colors
// can be told apart no matter what the theme says.
class FixedForegroundProxyModel : public QIdentityProxyModel
{
public:
    QVariant data(const QModelIndex &proxyIndex, int role) const override
    {
        if (role == Qt::ForegroundRole)
            return QColor(0, 0, 255);
        return QIdentityProxyModel::data(proxyIndex, role);
    }
};

void DebuggerUnitTests::testAPaintedHexValueKeepsItsLeadingZerosLighter_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testAPaintedHexValueKeepsItsLeadingZerosLighter()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    WatchHandler *watch = session.engine()->watchHandler();
    WatchItem *item = nullptr;
    QVERIFY(QTest::qWaitFor([&] {
        item = watch->findItem("local.value");
        return item && !item->value.isEmpty();
    }, 30000));
    QModelIndex index = watch->model()->indexForItem(item)
                            .siblingAtColumn(WatchModelBase::ValueColumn);
    QVERIFY(watch->model()->setData(index, int(HexadecimalIntegerFormat),
                                    LocalsIndividualFormatRole));

    // The re-read triggered by the format change delivers the padded value.
    // It also moves rows, so the index has to be found anew.
    QString shown;
    const bool padded = QTest::qWaitFor([&] {
        item = watch->findItem("local.value");
        index = watch->model()->indexForItem(item)
                    .siblingAtColumn(WatchModelBase::ValueColumn);
        shown = index.data(Qt::DisplayRole).toString();
        return shown.startsWith("(hex) 0000");
    }, 30000);
    QVERIFY2(padded, qPrintable("displayed as \"" + shown + '"'));
    QVERIFY(!index.data(LocalsValueChangedRole).toBool());

    auto delegate = qvariant_cast<QAbstractItemDelegate *>(
        index.model()->data(index, BaseTreeView::ItemDelegateRole));
    QVERIFY(delegate);

    FixedForegroundProxyModel foregroundProxy;
    foregroundProxy.setSourceModel(watch->model());
    const QModelIndex proxyIndex = foregroundProxy.mapFromSource(index);
    QVERIFY(proxyIndex.isValid());

    QImage image(300, 30, QImage::Format_ARGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    QStyleOptionViewItem option;
    option.rect = QRect(0, 0, 300, 30);
    option.palette = QApplication::palette();
    const QColor light(255, 0, 255);
    option.palette.setColor(QPalette::Disabled, QPalette::Text, light);
    delegate->paint(&painter, option, proxyIndex);
    painter.end();

    // The digits are drawn one per cell, so the ink of the leading zeros has
    // to end left of the ink of the significant digits: the zeros took the
    // view's disabled color (magenta), the digits the foreground (blue).
    // Only the glyph cores carry a pen color, subpixel rendering adds colored
    // fringes around them, and those are ignored.
    int lightRight = -1;
    int foreRight = -1;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = image.pixel(x, y);
            if (qRed(pixel) > 150 && qBlue(pixel) > 150 && qGreen(pixel) < 100)
                lightRight = qMax(lightRight, x);
            else if (qBlue(pixel) > 150 && qRed(pixel) < 100 && qGreen(pixel) < 100)
                foreRight = qMax(foreRight, x);
        }
    }
    QVERIFY2(lightRight >= 0, "no digit painted in the view's disabled color");
    QVERIFY(foreRight > lightRight);

    watch->model()->setData(index, int(AutomaticFormat), LocalsIndividualFormatRole);
}

void DebuggerUnitTests::testAStringOfZerosKeepsItsLastDigitInNormalColor_data()
{
    QTest::addColumn<QString>("str");
    // The digit string of a watch item and the display string of a register,
    // both of a value of zero, and the joined lanes of a register sub-item.
    QTest::newRow("watch digits") << QString("0000");
    QTest::newRow("register value") << QString("0x0");
    QTest::newRow("register lanes") << QString("00 00");
}

void DebuggerUnitTests::testAStringOfZerosKeepsItsLastDigitInNormalColor()
{
    QFETCH(QString, str);
    QImage image(60, 20, QImage::Format_ARGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::TextAntialiasing, false);
    const QColor normal(Qt::black);
    const QColor light(255, 0, 255);
    painter.setPen(normal);
    const QFontMetrics fm(painter.font());
    drawGreyLeadingZeros(&painter, fm, image.rect(), str, light, QColor());
    painter.end();

    // The last character has to end the light run, its ink must be normal
    // (black). Only the glyph cores carry a pen color, subpixel rendering
    // adds colored fringes around them, and those are ignored.
    int lightRight = -1;
    int normalRight = -1;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QRgb pixel = image.pixel(x, y);
            if (qRed(pixel) > 150 && qBlue(pixel) > 150 && qGreen(pixel) < 100)
                lightRight = qMax(lightRight, x);
            else if (qRed(pixel) < 100 && qGreen(pixel) < 100 && qBlue(pixel) < 100)
                normalRight = qMax(normalRight, x);
        }
    }
    QVERIFY2(normalRight >= 0, "a value of zero painted fully in the light color");
    QVERIFY(normalRight > lightRight);

    // The digit in front of a space is the last one of its lane. It has to
    // be normal as well, and it sits in the cell the drawing loop advanced
    // to for character index i.
    const int charWidth = qMax(fm.horizontalAdvance('x'), fm.horizontalAdvance('0'));
    for (int i = 0; i + 1 < str.size(); ++i) {
        if (str.at(i + 1) != QLatin1Char(' ') || str.at(i) == QLatin1Char(' '))
            continue;
        int lightPixels = 0;
        int normalPixels = 0;
        for (int x = i * charWidth; x < (i + 1) * charWidth; ++x) {
            for (int y = 0; y < image.height(); ++y) {
                const QRgb pixel = image.pixel(x, y);
                if (qRed(pixel) > 150 && qBlue(pixel) > 150 && qGreen(pixel) < 100)
                    ++lightPixels;
                else if (qRed(pixel) < 100 && qGreen(pixel) < 100 && qBlue(pixel) < 100)
                    ++normalPixels;
            }
        }
        QVERIFY2(lightPixels == 0, "a lane's last digit painted in the light color");
        QVERIFY2(normalPixels > 0, "a lane's last digit not painted in any color");
    }
}

void DebuggerUnitTests::testAChangedValueKeepsItsColorAcrossSpaces_data()
{
    QTest::addColumn<QString>("str");
    // A changed register value in decimal format is space padded, and a wide
    // register joins its lanes with spaces.
    QTest::newRow("space padded") << QString(" 12");
    QTest::newRow("register lanes") << QString("00 05");
}

void DebuggerUnitTests::testAChangedValueKeepsItsColorAcrossSpaces()
{
    QFETCH(QString, str);
    QImage image(60, 20, QImage::Format_ARGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::TextAntialiasing, false);
    const QColor normal(Qt::black);
    const QColor light(255, 0, 255);
    const QColor changed(255, 0, 0);
    painter.setPen(normal);
    const QFontMetrics fm(painter.font());
    drawGreyLeadingZeros(&painter, fm, image.rect(), str, light, changed);
    painter.end();

    // A changed value reads as changed as a whole: every digit cell has to
    // carry ink in the changed color, also the ones past a space.
    const int charWidth = qMax(fm.horizontalAdvance('x'), fm.horizontalAdvance('0'));
    for (int i = 0; i < str.size(); ++i) {
        if (str.at(i) == QLatin1Char(' '))
            continue;
        int changedPixels = 0;
        for (int x = i * charWidth; x < (i + 1) * charWidth; ++x) {
            for (int y = 0; y < image.height(); ++y) {
                const QRgb pixel = image.pixel(x, y);
                if (qRed(pixel) > 150 && qGreen(pixel) < 100 && qBlue(pixel) < 100)
                    ++changedPixels;
            }
        }
        QVERIFY2(changedPixels > 0, "a digit of a changed value not painted in the changed color");
    }
}

void DebuggerUnitTests::testMcpLocalsOutlastFramesAddedToTheStack_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpLocalsOutlastFramesAddedToTheStack()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> before = callDebuggerTool("debugger_get_variables");
    QVERIFY2(before, qPrintable(errorOf(before)));

    // As "Load QML Stack" does: the same stop and the same frame, in another row.
    StackFrame qmlFrame;
    qmlFrame.function = "onClicked";
    session.engine()->stackHandler()->prependFrames({qmlFrame});

    const Result<QJsonObject> after
        = callDebuggerTool("debugger_get_variables", {{"timeout_ms", 0}});
    QVERIFY2(after, qPrintable(errorOf(after)));
    QCOMPARE(stopIdOf(*after), stopIdOf(*before));
    QVERIFY(!variableNamed(*after, "value").isEmpty());
}

// A second thread that stops while the first one waits for it.
static const char s_threadSource[] = R"CPP(
#include <thread>

static int twice(int value)
{
    int doubled = value * 2; // MARKER: in-thread
    return doubled;
}

int main()
{
    int result = 0;
    int start = 1; // MARKER: before-thread
    std::thread worker([&result, start] { result = twice(start); });
    worker.join();
    return result - 2;
}
)CPP";

void DebuggerUnitTests::testMcpStackFollowsTheThreadThatStopped_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpStackFollowsTheThreadThatStopped()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_threadSource, {"-pthread"});
    const QString problem = session.start("MARKER: before-thread");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> inMain = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(inMain, qPrintable(errorOf(inMain)));
    const QString mainThread = threadIdOf(*inMain);
    QVERIFY(!mainThread.isEmpty());

    // The stop is in a thread other than the one of the stop before.
    const int workerLine = session.markerLine("MARKER: in-thread");
    const Result<QJsonObject> run
        = callDebuggerTool("debugger_run_to_line", {{"file", session.source().path()},
                                                    {"line", workerLine},
                                                    {"wait_for_completion", true}});
    QVERIFY2(run, qPrintable(errorOf(run)));
    QVERIFY2(run->value("status").toString() == "completed",
             QJsonDocument(*run).toJson(QJsonDocument::Compact).constData());
    const QString workerThread = threadIdOf(*run);
    QVERIFY(!workerThread.isEmpty());
    QVERIFY(workerThread != mainThread);

    const Result<QJsonObject> inWorker
        = callDebuggerTool("debugger_get_call_stack", {{"timeout_ms", 0}});
    QVERIFY2(inWorker, qPrintable(errorOf(inWorker)));
    QCOMPARE(threadIdOf(*inWorker), workerThread);
    const QJsonObject top = inWorker->value("frames").toArray().first().toObject();
    QCOMPARE(top.value("line").toInt(), workerLine);

    const Result<QJsonObject> select
        = callDebuggerTool("debugger_select_thread",
                           {{"id", mainThread}, {"wait_for_completion", true}});
    QVERIFY2(select, qPrintable(errorOf(select)));
    QCOMPARE(select->value("status").toString(), QString("completed"));
    QCOMPARE(threadIdOf(*select), mainThread);

    const Result<QJsonObject> backInMain
        = callDebuggerTool("debugger_get_call_stack", {{"timeout_ms", 0}});
    QVERIFY2(backInMain, qPrintable(errorOf(backInMain)));
    QCOMPARE(threadIdOf(*backInMain), mainThread);
    for (const QJsonValue &frame : backInMain->value("frames").toArray())
        QVERIFY(!frame.toObject().value("function").toString().startsWith("twice"));
}

// A local whose members are fetched only when asked for.
static const char s_structSource[] = R"CPP(
struct Pair { int first; int second; };

int main()
{
    Pair pair{1, 2};
    int sum = pair.first + pair.second; // MARKER: struct
    return sum;
}
)CPP";

void DebuggerUnitTests::testMcpVariableFetchesItsChildren_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpVariableFetchesItsChildren()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_structSource);
    const QString problem = session.start("MARKER: struct");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> locals = callDebuggerTool("debugger_get_variables");
    QVERIFY2(locals, qPrintable(errorOf(locals)));
    const QJsonObject pair = variableNamed(*locals, "pair");
    QVERIFY2(pair.value("has_children").toBool() && !pair.contains("children"),
             QJsonDocument(pair).toJson(QJsonDocument::Compact).constData());

    const Result<QJsonObject> fetched = callDebuggerTool(
        "debugger_get_variable", {{"iname", pair.value("iname")}});
    QVERIFY2(fetched, qPrintable(errorOf(fetched)));
    const QJsonArray children = fetched->value("variable").toObject().value("children").toArray();
    QCOMPARE(children.size(), 2);
    QCOMPARE(children.at(1).toObject().value("value").toString(), QString("2"));
}

// Two threads that wait in a function of their own name while main stops.
static const char s_threadsSource[] = R"CPP(
#include <atomic>
#include <chrono>
#include <thread>

std::atomic<int> started{0};

void parkedWorker()
{
    ++started;
    for (;;)
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // MARKER: parked
}

int main()
{
    std::thread first(parkedWorker);
    std::thread second(parkedWorker);
    while (started < 2)
        std::this_thread::yield();
    int both = started; // MARKER: all-started
    // Long enough for a worker to run into a breakpoint set at this stop.
    std::this_thread::sleep_for(std::chrono::seconds(30));
    first.detach();
    second.detach();
    return both - 2;
}
)CPP";

static bool hasFrameIn(const QJsonObject &thread, const QString &function)
{
    for (const QJsonValue &frame : thread.value("frames").toArray()) {
        if (frame.toObject().value("function").toString().startsWith(function))
            return true;
    }
    return false;
}

void DebuggerUnitTests::testMcpCollectsTheStacksOfAllThreads_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpCollectsTheStacksOfAllThreads()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_threadsSource, {"-std=c++17", "-pthread"});
    const QString problem = session.start("MARKER: all-started");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> before = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(before, qPrintable(errorOf(before)));
    const QString originalThread = before->value("context").toObject().value("thread_id").toString();
    QVERIFY(!originalThread.isEmpty());

    const Result<QJsonObject> stacks
        = callDebuggerTool("debugger_get_thread_stacks", {{"max_frames", 10}});
    QVERIFY2(stacks, qPrintable(errorOf(stacks)));
    QVERIFY(stacks->value("same_stop").toBool());
    QVERIFY(!stacks->value("target_resumed").toBool());
    QVERIFY(stacks->value("selection_restored").toBool());
    QCOMPARE(stacks->value("stop_id").toInt(), stopIdOf(*before));

    int workers = 0;
    int mains = 0;
    const QJsonArray threads = stacks->value("threads").toArray();
    for (const QJsonValue &value : threads) {
        const QJsonObject thread = value.toObject();
        QVERIFY2(!thread.contains("error"),
                 qPrintable(thread.value("id").toString() + ": "
                            + thread.value("error").toString()));
        if (hasFrameIn(thread, "parkedWorker"))
            ++workers;
        const QJsonObject top = thread.value("frames").toArray().first().toObject();
        if (top.value("function").toString().startsWith("main")) {
            ++mains;
            QCOMPARE(top.value("line").toInt(), session.line());
            QCOMPARE(thread.value("id").toString(), originalThread);
        }
    }
    QVERIFY2(threads.size() >= 3, qPrintable(QString::number(threads.size())));
    QCOMPARE(workers, 2);
    QCOMPARE(mains, 1);

    const Result<QJsonObject> after = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(after, qPrintable(errorOf(after)));
    QCOMPARE(after->value("context").toObject().value("thread_id").toString(), originalThread);
    QCOMPARE(stopIdOf(*after), stopIdOf(*before));
    QCOMPARE(after->value("frames").toArray().first().toObject().value("line").toInt(),
             session.line());
}

void DebuggerUnitTests::testMcpStackOfAStopInAnotherThread_data()
{
    addBackendRowsWithGdbDap();
}

void DebuggerUnitTests::testMcpStackOfAStopInAnotherThread()
{
    QFETCH(bool, generic);
    QFETCH(bool, gdbDap);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_threadsSource, {"-std=c++17", "-pthread"});
    if (gdbDap)
        session.useGdbDap();
    const QString problem = session.start("MARKER: all-started");
    if (!session.skipReason().isEmpty())
        QSKIP(qPrintable(session.skipReason()));
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    const Result<QJsonObject> inMain = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(inMain, qPrintable(errorOf(inMain)));
    const QString mainThread = inMain->value("context").toObject().value("thread_id").toString();

    // The next stop is in a worker, so the thread that stops is not the one
    // that was selected.
    BreakpointParameters params;
    params.type = BreakpointByFileAndLine;
    params.fileName = session.sourceFile();
    params.textPosition = {session.markerLine("MARKER: parked"), -1};
    params.enabled = true;
    const GlobalBreakpoint parked = BreakpointManager::createBreakpoint(params);
    QVERIFY(parked);
    const QScopeGuard remove([parked] {
        if (parked)
            parked->deleteBreakpoint();
    });

    const Result<QJsonObject> resumed
        = callDebuggerTool("debugger_continue", {{"wait_for_completion", true}});
    QVERIFY2(resumed, qPrintable(errorOf(resumed)));
    QVERIFY2(resumed->value("status").toString() == "completed",
             QJsonDocument(*resumed).toJson(QJsonDocument::Compact).constData());

    const Result<QJsonObject> inWorker = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(inWorker, qPrintable(errorOf(inWorker)));
    QVERIFY(inWorker->value("context").toObject().value("thread_id").toString() != mainThread);
    QVERIFY2(hasFrameIn(*inWorker, "parkedWorker"),
             QJsonDocument(*inWorker).toJson(QJsonDocument::Compact).constData());
}

// A worker that stays in this file, so that its innermost frame has a source.
static const char s_spinningThreadSource[] = R"CPP(
#include <atomic>
#include <thread>

std::atomic<bool> done{false};
std::atomic<int> started{0};

void spinningWorker()
{
    ++started;
    while (!done) {
    } // MARKER: spinning
}

int main()
{
    std::thread worker(spinningWorker);
    while (started < 1)
        std::this_thread::yield();
    int one = started; // MARKER: worker-started
    done = true;
    worker.join();
    return one - 1;
}
)CPP";

void DebuggerUnitTests::testMcpSelectThreadWaitsForItsStack_data()
{
    addBackendRowsWithGdbDap();
}

void DebuggerUnitTests::testMcpSelectThreadWaitsForItsStack()
{
    QFETCH(bool, generic);
    QFETCH(bool, gdbDap);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_spinningThreadSource, {"-std=c++17", "-pthread"});
    if (gdbDap)
        session.useGdbDap();
    const QString problem = session.start("MARKER: worker-started");
    if (!session.skipReason().isEmpty())
        QSKIP(qPrintable(session.skipReason()));
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> inMain = callDebuggerTool("debugger_get_call_stack");
    QVERIFY2(inMain, qPrintable(errorOf(inMain)));
    const QString current = inMain->value("context").toObject().value("thread_id").toString();
    QStringList others;
    session.engine()->threadsHandler()->forItemsAtLevel<1>([&](ThreadItem *thread) {
        if (thread->id() != current)
            others.append(thread->id());
    });
    QVERIFY(!others.isEmpty());

    // Windows starts threads of its own in every process, so the worker is
    // the one of the others that has spinningWorker() on its stack.
    QStringList workers;
    for (const QString &other : std::as_const(others)) {
        const Result<QJsonObject> selected = callDebuggerTool(
            "debugger_select_thread", {{"id", other}, {"wait_for_completion", true}});
        QVERIFY2(selected, qPrintable(errorOf(selected)));
        QCOMPARE(selected->value("status").toString(), QString("completed"));

        const Result<QJsonObject> stack
            = callDebuggerTool("debugger_get_call_stack", {{"timeout_ms", 0}});
        QVERIFY2(stack, qPrintable(errorOf(stack)));
        QCOMPARE(stack->value("context").toObject().value("thread_id").toString(), other);
        if (hasFrameIn(*stack, "spinningWorker"))
            workers.append(other);
    }
    QVERIFY2(workers.size() == 1,
             qPrintable("spinningWorker() is on the stack of " + workers.join(", ")
                        + " of " + others.join(", ")));
}

void DebuggerUnitTests::testMcpThreadStacksAreBounded_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpThreadStacksAreBounded()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session(s_threadsSource, {"-std=c++17", "-pthread"});
    const QString problem = session.start("MARKER: all-started");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> shallow = callDebuggerTool(
        "debugger_get_thread_stacks", {{"max_frames", 1}, {"fields", QJsonArray{"function"}}});
    QVERIFY2(shallow, qPrintable(errorOf(shallow)));
    for (const QJsonValue &value : shallow->value("threads").toArray()) {
        const QJsonObject thread = value.toObject();
        const QJsonArray frames = thread.value("frames").toArray();
        QCOMPARE(frames.size(), 1);
        const QJsonObject frame = frames.first().toObject();
        QVERIFY(frame.contains("function"));
        QVERIFY(!frame.contains("line"));
        QVERIFY(!frame.contains("address"));
        if (thread.value("frames_loaded").toInt() > 1)
            QVERIFY(thread.value("truncated").toBool());
    }

    const Result<QJsonObject> one
        = callDebuggerTool("debugger_get_thread_stacks", {{"max_threads", 1}});
    QVERIFY2(one, qPrintable(errorOf(one)));
    QCOMPARE(one->value("threads").toArray().size(), 1);
    QVERIFY(one->value("omitted_threads").toArray().size() >= 2);
}

static QString programCounterName()
{
    return Abi::hostAbi().architecture() == Abi::ArmArchitecture ? QString("pc") : QString("rip");
}

static QString stackPointerName()
{
    return Abi::hostAbi().architecture() == Abi::ArmArchitecture ? QString("sp") : QString("rsp");
}

static QJsonObject registerNamed(const QJsonObject &registers, const QString &name)
{
    for (const QJsonValue &r : registers.value("registers").toArray()) {
        if (r.toObject().value("name").toString() == name)
            return r.toObject();
    }
    return {};
}

static quint64 hexValue(const QJsonValue &value)
{
    return value.toString().toULongLong(nullptr, 16);
}

void DebuggerUnitTests::testMcpReadsTheRegistersOfTheCurrentStop_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpReadsTheRegistersOfTheCurrentStop()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const QString pc = programCounterName();
    for (int step = 0; step < 2; ++step) {
        if (step == 1) {
            const Result<QJsonObject> stepped
                = callDebuggerTool("debugger_step_over", {{"wait_for_completion", true}});
            QVERIFY2(stepped, qPrintable(errorOf(stepped)));
            QCOMPARE(stepped->value("status").toString(), QString("completed"));
        }
        const Result<QJsonObject> stack = callDebuggerTool("debugger_get_call_stack");
        QVERIFY2(stack, qPrintable(errorOf(stack)));
        const quint64 topAddress = hexValue(
            stack->value("frames").toArray().first().toObject().value("address"));
        QVERIFY(topAddress != 0);

        const Result<QJsonObject> registers = callDebuggerTool("debugger_get_registers");
        QVERIFY2(registers, qPrintable(errorOf(registers)));
        QCOMPARE(stopIdOf(*registers), stopIdOf(*stack));
        QVERIFY(registers->value("live_cpu_values").toBool());

        const QJsonObject programCounter = registerNamed(*registers, pc);
        QVERIFY2(programCounter.value("available").toBool(),
                 qPrintable(programCounter.value("reason").toString()));
        QCOMPARE(hexValue(programCounter.value("value")), topAddress);

        const QJsonObject stackPointer = registerNamed(*registers, stackPointerName());
        QVERIFY(stackPointer.value("available").toBool());
        QCOMPARE(stackPointer.value("bit_width").toInt(), 64);
        // All 64 bits, padded: "0x" and 16 digits.
        QCOMPARE(stackPointer.value("value").toString().size(), 18);
    }

    const Result<QJsonObject> selected = callDebuggerTool(
        "debugger_get_registers", {{"names", QJsonArray{pc, "no_such_register"}}});
    QVERIFY2(selected, qPrintable(errorOf(selected)));
    QCOMPARE(selected->value("registers").toArray().size(), 1);
    QCOMPARE(selected->value("unknown_names").toArray(), QJsonArray{"no_such_register"});
}

void DebuggerUnitTests::testMcpRegistersOfAnOuterFrame_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpRegistersOfAnOuterFrame()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: in-callee");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> inner = callDebuggerTool("debugger_get_registers");
    QVERIFY2(inner, qPrintable(errorOf(inner)));
    const quint64 innerPc = hexValue(registerNamed(*inner, programCounterName()).value("value"));

    const Result<QJsonObject> select
        = callDebuggerTool("debugger_select_frame", {{"level", 1}, {"wait_for_completion", true}});
    QVERIFY2(select, qPrintable(errorOf(select)));

    const Result<QJsonObject> outer = callDebuggerTool("debugger_get_registers");
    QVERIFY2(outer, qPrintable(errorOf(outer)));
    QCOMPARE(outer->value("frame_level").toInt(), 1);
    QVERIFY(outer->contains("note"));
    const quint64 outerPc = hexValue(registerNamed(*outer, programCounterName()).value("value"));
    QVERIFY(outerPc != 0);
    // Whichever frame the debugger reports the values for, it has to say so.
    QVERIFY2(outer->contains("values_for_frame_level"),
             "the debuggers under test are known to say which frame they report");
    if (outer->value("values_for_frame_level").toInt() == 1) {
        QVERIFY(!outer->value("live_cpu_values").toBool());
        QVERIFY(outerPc != innerPc);
    } else {
        QCOMPARE(outer->value("values_for_frame_level").toInt(), 0);
        QVERIFY(outer->value("live_cpu_values").toBool());
        QCOMPARE(outerPc, innerPc);
    }
}

void DebuggerUnitTests::testGdbRegisterValueAsHex_data()
{
    QTest::addColumn<QString>("value");
    QTest::addColumn<QString>("hex");

    QTest::newRow("integer") << "0x7fffffffe0b0" << "0x7fffffffe0b0";
    QTest::newRow("unreadable") << "<error reading variable>" << "";
    QTest::newRow("xmm")
        << "{v8_bfloat16 = {0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0}, "
           "v4_float = {0x1, 0x2, 0x3, 0x4}, v16_int8 = {0x0 <repeats 16 times>}, "
           "v4_int32 = {0x03020100, 0x07060504, 0x0b0a0908, 0x0f0e0d0c}, "
           "v2_int64 = {0x0706050403020100, 0x0f0e0d0c0b0a0908}, "
           "uint128 = 0x0f0e0d0c0b0a09080706050403020100}"
        << "0x0f0e0d0c0b0a09080706050403020100";
    QTest::newRow("ymm")
        << "{v16_bfloat16 = {0x0 <repeats 16 times>}, v8_float = {0x0, 0x0, 0x0, 0x0, "
           "0x0, 0x0, 0x0, 0x0}, v32_int8 = {0x0 <repeats 32 times>}, "
           "v8_int32 = {0x03020100, 0x07060504, 0x0b0a0908, 0x0f0e0d0c, 0x13121110, "
           "0x17161514, 0x1b1a1918, 0x1f1e1d1c}, v2_int128 = {0x0, 0x0}}"
        << "0x1f1e1d1c1b1a191817161514131211100f0e0d0c0b0a09080706050403020100";
    QTest::newRow("zmm-zero")
        << "{v32_bfloat16 = {0x0 <repeats 32 times>}, v16_float = {0x0 <repeats 16 times>}, "
           "v64_int8 = {0x0 <repeats 64 times>}, v16_int32 = {0x00000000 <repeats 16 times>}, "
           "v8_int64 = {0x0 <repeats 8 times>}, v4_int128 = {0x0, 0x0, 0x0, 0x0}}"
        << "0x" + QString(128, '0');
    QTest::newRow("zmm-run-in-low-lanes")
        << "{v16_float = {0x0 <repeats 16 times>}, "
           "v16_int32 = {0x00000000 <repeats 12 times>, 0x11111111, 0x22222222, 0x33333333, "
           "0x44444444}, v8_int64 = {0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x2222222211111111, "
           "0x4444444433333333}}"
        << "0x44444444333333332222222211111111" + QString(96, '0');
}

void DebuggerUnitTests::testGdbRegisterValueAsHex()
{
    QFETCH(QString, value);
    QFETCH(QString, hex);

    QCOMPARE(gdbRegisterValueAsHex(value), hex);
}

void DebuggerUnitTests::testMemoryRetryParts()
{
    // Within one page there is nothing to retry.
    QVERIFY(memoryRetryParts(0x1000, 0, 16).isEmpty());
    QVERIFY(memoryRetryParts(0x1ff0, 0, 16).isEmpty());
    // A read across pages is retried page by page.
    const QList<QPair<quint64, quint64>> parts = memoryRetryParts(0x1ff0, 0, 0x2020);
    const QList<QPair<quint64, quint64>> expected{{0, 0x10}, {0x10, 0x1000}, {0x1010, 0x1000},
                                                  {0x2010, 0x10}};
    QCOMPARE(parts, expected);
    // The offset is into the read, the pages are of the address space.
    QCOMPARE(memoryRetryParts(0x1000, 0xff8, 16),
             (QList<QPair<quint64, quint64>>{{0xff8, 8}, {0x1000, 8}}));

    QCOMPARE(memoryErrorWithoutAddress("Cannot access memory at address 0x5"),
             QString("Cannot access memory"));
    QCOMPARE(memoryErrorWithoutAddress("Cannot access memory at address 0x7ffe0a1b"),
             memoryErrorWithoutAddress("Cannot access memory at address 0x7ffe0a1c"));
}

// Puts a pattern into ymm0 whose bytes say which byte they are.
static const char s_vectorSource[] = R"CPP(
alignas(32) static const unsigned char pattern[32] = {
     0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};

int main()
{
    asm volatile("vmovdqu %0, %%ymm0" : : "m"(pattern) : "xmm0");
    int done = 1; // MARKER: loaded
    return done - 1;
}
)CPP";

void DebuggerUnitTests::testMcpReadsAVectorRegister_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpReadsAVectorRegister()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (Abi::hostAbi().architecture() != Abi::X86Architecture || Abi::hostAbi().wordWidth() != 64)
        QSKIP("ymm0 is a register of x86-64.");
    Toolchain *toolchain = nullptr;
    if (const QString reason = preCheckStepTests(nullptr, &toolchain); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (toolchain->typeId() == ProjectExplorer::Constants::MSVC_TOOLCHAIN_TYPEID)
        QSKIP("The program loads ymm0 with inline assembly, which MSVC has none of on x64.");

    SteppingSession session(s_vectorSource);
    const QString problem = session.start("MARKER: loaded");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> registers
        = callDebuggerTool("debugger_get_registers", {{"names", QJsonArray{"ymm0"}}});
    QVERIFY2(registers, qPrintable(errorOf(registers)));
    const QJsonObject ymm0 = registerNamed(*registers, "ymm0");
    QVERIFY2(ymm0.value("available").toBool(),
             QJsonDocument(ymm0).toJson(QJsonDocument::Compact).constData());
    QCOMPARE(ymm0.value("bit_width").toInt(), 256);
    // Byte 31 is the most significant one.
    QString expected = "0x";
    for (int i = 31; i >= 0; --i)
        expected += QString("%1").arg(i, 2, 16, QLatin1Char('0'));
    QCOMPARE(ymm0.value("value").toString(), expected);
}

void DebuggerUnitTests::testMcpMemoryAccessPolicy_data()
{
    QTest::addColumn<int>("access");
    QTest::addColumn<int>("startMode");
    QTest::addColumn<int>("os");
    QTest::addColumn<QString>("ranges");
    QTest::addColumn<quint64>("address");
    QTest::addColumn<quint64>("length");
    QTest::addColumn<QString>("grant"); // Empty: refused.

    const int processes = CommonSettings::McpMemoryOfProcesses;
    QTest::newRow("local process")
        << processes << int(StartExternal) << int(Abi::DarwinOS) << QString()
        << quint64(0x1000) << quint64(16) << QString("process_memory");
    QTest::newRow("gdbserver on linux")
        << processes << int(AttachToRemoteServer) << int(Abi::LinuxOS) << QString()
        << quint64(0x1000) << quint64(16) << QString("process_memory");
    QTest::newRow("bare metal without ranges")
        << processes << int(AttachToRemoteServer) << int(Abi::BareMetalOS) << QString()
        << quint64(0x20000000) << quint64(16) << QString();
    QTest::newRow("bare metal in a range")
        << processes << int(AttachToRemoteServer) << int(Abi::BareMetalOS)
        << QString("0x08000000-0x080fffff, 0x20000000-0x2001ffff")
        << quint64(0x20000000) << quint64(0x20000) << QString("allowed_range");
    QTest::newRow("bare metal past the end of a range")
        << processes << int(AttachToRemoteServer) << int(Abi::BareMetalOS)
        << QString("0x20000000-0x2001ffff")
        << quint64(0x2001fff0) << quint64(32) << QString();
    QTest::newRow("unknown target")
        << processes << int(AttachToRemoteServer) << int(Abi::UnknownOS) << QString()
        << quint64(0x1000) << quint64(16) << QString();
    QTest::newRow("bare metal even when launched")
        << processes << int(StartInternal) << int(Abi::BareMetalOS) << QString()
        << quint64(0x1000) << quint64(16) << QString();
    QTest::newRow("turned off")
        << int(CommonSettings::McpMemoryNever) << int(StartExternal) << int(Abi::DarwinOS)
        << QString() << quint64(0x1000) << quint64(16) << QString();
    QTest::newRow("anywhere")
        << int(CommonSettings::McpMemoryAnywhere) << int(AttachToRemoteServer)
        << int(Abi::BareMetalOS) << QString() << quint64(0x40000000) << quint64(4)
        << QString("any_memory");
}

void DebuggerUnitTests::testMcpMemoryAccessPolicy()
{
    QFETCH(int, access);
    QFETCH(int, startMode);
    QFETCH(int, os);
    QFETCH(QString, ranges);
    QFETCH(quint64, address);
    QFETCH(quint64, length);
    QFETCH(QString, grant);

    CommonSettings &s = commonSettings();
    const int oldAccess = s.mcpMemoryAccess();
    const QString oldRanges = s.mcpMemoryRanges();
    const QScopeGuard restore([&] {
        s.mcpMemoryAccess.setValue(oldAccess);
        s.mcpMemoryRanges.setValue(oldRanges);
    });
    s.mcpMemoryAccess.setValue(access);
    s.mcpMemoryRanges.setValue(ranges);

    DebuggerRunParameters rp;
    rp.setStartMode(DebuggerStartMode(startMode));
    rp.setToolChainAbi(Abi(Abi::ArmArchitecture, Abi::OS(os)));

    const Result<QString> result = mcpMemoryAccessGrant(rp, address, length);
    if (grant.isEmpty()) {
        QVERIFY2(!result, qPrintable(result ? *result : QString()));
        QVERIFY(!result.error().isEmpty());
    } else {
        QVERIFY2(result, qPrintable(result ? QString() : result.error()));
        QCOMPARE(*result, grant);
    }
}

// A buffer whose bytes say which offset they are at.
static const char s_memorySource[] = R"CPP(
int main()
{
    unsigned char pattern[64];
    for (int i = 0; i < 64; ++i)
        pattern[i] = (unsigned char)i;
    int first = pattern[0]; // MARKER: read
    return first;
}
)CPP";

void DebuggerUnitTests::testMcpReadsMemory_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpReadsMemory()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    CommonSettings &s = commonSettings();
    const int oldAccess = s.mcpMemoryAccess();
    const int oldLimit = s.mcpMemoryReadLimit();
    const QScopeGuard restore([&] {
        s.mcpMemoryAccess.setValue(oldAccess);
        s.mcpMemoryReadLimit.setValue(oldLimit);
    });
    s.mcpMemoryAccess.setValue(CommonSettings::McpMemoryOfProcesses);
    s.mcpMemoryReadLimit.setValue(4096);

    SteppingSession session(s_memorySource);
    const QString problem = session.start("MARKER: read");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> locals = callDebuggerTool("debugger_get_variables");
    QVERIFY2(locals, qPrintable(errorOf(locals)));
    const QString patternAddress = variableNamed(*locals, "pattern").value("address").toString();
    QVERIFY2(patternAddress.startsWith("0x"),
             QJsonDocument(*locals).toJson(QJsonDocument::Compact).constData());

    const Result<QJsonObject> read = callDebuggerTool(
        "debugger_read_memory", {{"address", patternAddress}, {"length", 16}});
    QVERIFY2(read, qPrintable(errorOf(read)));
    QCOMPARE(read->value("access").toString(), QString("process_memory"));
    QCOMPARE(read->value("bytes_read").toInt(), 16);
    QVERIFY(!read->value("truncated").toBool());
    const QJsonArray segments = read->value("segments").toArray();
    QCOMPARE(segments.size(), 1);
    QVERIFY(segments.first().toObject().value("readable").toBool());
    QCOMPARE(segments.first().toObject().value("data").toString(),
             QString("000102030405060708090a0b0c0d0e0f"));

    // Address zero is mapped in no process.
    const Result<QJsonObject> unmapped
        = callDebuggerTool("debugger_read_memory", {{"address", 0}, {"length", 16}});
    QVERIFY2(unmapped, qPrintable(errorOf(unmapped)));
    QCOMPARE(unmapped->value("bytes_read").toInt(), 0);
    int unreadable = 0;
    for (const QJsonValue &v : unmapped->value("segments").toArray()) {
        const QJsonObject segment = v.toObject();
        QVERIFY(!segment.value("readable").toBool());
        QVERIFY(!segment.contains("data"));
        QVERIFY(!segment.value("reason").toString().isEmpty());
        unreadable += segment.value("length").toInt();
    }
    QCOMPARE(unreadable, 16);

    // A whole page that cannot be read is one range, not one per byte.
    const Result<QJsonObject> unmappedPage
        = callDebuggerTool("debugger_read_memory", {{"address", 0}, {"length", 4096}});
    QVERIFY2(unmappedPage, qPrintable(errorOf(unmappedPage)));
    QCOMPARE(unmappedPage->value("bytes_read").toInt(), 0);
    QCOMPARE(unmappedPage->value("segments").toArray().size(), 1);

    // GDB does not say which address failed, so what shows the cost of
    // retrying is how many reads it is sent. Another read at an address the
    // retries never touch marks where those of the page end in the log.
    if (session.engine()->debuggerName().startsWith("GDB")) {
        const Result<QJsonObject> marker
            = callDebuggerTool("debugger_read_memory", {{"address", 0x2000}, {"length", 8}});
        QVERIFY2(marker, qPrintable(errorOf(marker)));
        const QString first = "-data-read-memory 0x0 x 1 1 4096";
        const QString last = "-data-read-memory 0x2000 x 1 1 8";
        QTRY_VERIFY(session.engine()->logContents().contains(last));
        const QString log = session.engine()->logContents();
        const qsizetype start = log.indexOf(first);
        QVERIFY(start >= 0);
        const QString between = log.mid(start + first.size(), log.indexOf(last) - start);
        QVERIFY2(between.count("-data-read-memory") <= 2,
                 qPrintable(QString("%1 more reads for one unreadable page")
                                .arg(between.count("-data-read-memory"))));
    }

    s.mcpMemoryReadLimit.setValue(8);
    const Result<QJsonObject> limited = callDebuggerTool(
        "debugger_read_memory", {{"address", patternAddress}, {"length", 16},
                                 {"encoding", "base64"}});
    QVERIFY2(limited, qPrintable(errorOf(limited)));
    QVERIFY(limited->value("truncated").toBool());
    QCOMPARE(limited->value("length").toInt(), 8);
    QCOMPARE(limited->value("requested_length").toInt(), 16);
    QCOMPARE(limited->value("next_address").toString().toULongLong(nullptr, 16),
             patternAddress.toULongLong(nullptr, 16) + 8);
    QCOMPARE(QByteArray::fromBase64(limited->value("segments").toArray().first().toObject()
                                        .value("data").toString().toLatin1()),
             QByteArray::fromHex("0001020304050607"));

    s.mcpMemoryAccess.setValue(CommonSettings::McpMemoryNever);
    const Result<QJsonObject> refused = callDebuggerTool(
        "debugger_read_memory", {{"address", patternAddress}, {"length", 4}});
    QVERIFY(!refused);
}

// The last 8 bytes of a page, followed by one that is not mapped.
static const char s_pageEdgeSource[] = R"CPP(
#include <sys/mman.h>
#include <unistd.h>

int main()
{
    const long page = sysconf(_SC_PAGESIZE);
    unsigned char *pages = (unsigned char *)mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (long i = 0; i < page; ++i)
        pages[i] = (unsigned char)i;
    munmap(pages + page, page);
    unsigned long long edge = (unsigned long long)(pages + page - 8);
    int first = pages[0]; // MARKER: edge
    return first + int(edge & 0);
}
)CPP";

void DebuggerUnitTests::testMcpReadsMemoryUpToAnUnmappedPage_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpReadsMemoryUpToAnUnmappedPage()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    Toolchain *toolchain = nullptr;
    if (const QString reason = preCheckStepTests(nullptr, &toolchain); !reason.isEmpty())
        QSKIP(qPrintable(reason));
    if (toolchain->typeId() == ProjectExplorer::Constants::MSVC_TOOLCHAIN_TYPEID)
        QSKIP("The program maps its pages with mmap, which MSVC has none of.");

    CommonSettings &s = commonSettings();
    const int oldAccess = s.mcpMemoryAccess();
    const QScopeGuard restore([&] { s.mcpMemoryAccess.setValue(oldAccess); });
    s.mcpMemoryAccess.setValue(CommonSettings::McpMemoryOfProcesses);

    SteppingSession session(s_pageEdgeSource);
    const QString problem = session.start("MARKER: edge");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> locals = callDebuggerTool("debugger_get_variables");
    QVERIFY2(locals, qPrintable(errorOf(locals)));
    bool ok = false;
    const quint64 edge = variableNamed(*locals, "edge").value("value").toString()
                             .toULongLong(&ok, 0);
    QVERIFY2(ok && edge != 0, QJsonDocument(*locals).toJson(QJsonDocument::Compact).constData());

    const Result<QJsonObject> read = callDebuggerTool(
        "debugger_read_memory", {{"address", QString("0x%1").arg(edge, 0, 16)}, {"length", 16}});
    QVERIFY2(read, qPrintable(errorOf(read)));
    const QByteArray json = QJsonDocument(*read).toJson(QJsonDocument::Compact);
    QCOMPARE(read->value("bytes_read").toInt(), 8);
    const QJsonArray segments = read->value("segments").toArray();
    QVERIFY2(segments.size() >= 2, json.constData());
    const QJsonObject readable = segments.first().toObject();
    QVERIFY2(readable.value("readable").toBool(), json.constData());
    QCOMPARE(readable.value("length").toInt(), 8);
    QCOMPARE(readable.value("data").toString(), QString("f8f9fafbfcfdfeff"));
    int unreadable = 0;
    for (qsizetype i = 1; i < segments.size(); ++i) {
        const QJsonObject segment = segments.at(i).toObject();
        QVERIFY2(!segment.value("readable").toBool(), json.constData());
        unreadable += segment.value("length").toInt();
    }
    QCOMPARE(unreadable, 8);
}

void DebuggerUnitTests::testMcpEvaluatesAnExpressionOfTheCurrentStop_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpEvaluatesAnExpressionOfTheCurrentStop()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: after-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const auto evaluate = [](const QString &expression) {
        return callDebuggerTool("debugger_evaluate_expression", {{"expression", expression}});
    };

    const Result<QJsonObject> second = evaluate("second");
    QVERIFY2(second, qPrintable(errorOf(second)));
    QCOMPARE(second->value("value").toString(), QString("2"));
    QCOMPARE(second->value("type").toString(), QString("int"));
    QVERIFY(stopIdOf(*second) > 0);

    const Result<QJsonObject> sum = evaluate("first + second");
    QVERIFY2(sum, qPrintable(errorOf(sum)));
    QCOMPARE(sum->value("value").toString(), QString("3"));

    // An expression the user watches already is answered, and stays watched.
    const Result<QJsonObject> watched
        = callDebuggerTool("debugger_add_watch_expression", {{"expression", "first"}});
    QVERIFY2(watched, qPrintable(errorOf(watched)));
    const QString watchIname = watched->value("iname").toString();
    const QScopeGuard unwatch([watchIname] {
        callDebuggerTool("debugger_remove_watch_expression", {{"iname", watchIname}});
    });
    const Result<QJsonObject> first = evaluate("first");
    QVERIFY2(first, qPrintable(errorOf(first)));
    QCOMPARE(first->value("value").toString(), QString("1"));
    const Result<QJsonObject> variables
        = callDebuggerTool("debugger_get_variables", {{"include_watchers", true}});
    QVERIFY2(variables, qPrintable(errorOf(variables)));
    bool stillWatched = false;
    for (const QJsonValue &v : variables->value("variables").toArray())
        stillWatched |= v.toObject().value("iname").toString() == watchIname;
    QVERIFY(stillWatched);
}

void DebuggerUnitTests::testMcpEvaluationKeepsTheUsersWatch_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpEvaluationKeepsTheUsersWatch()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    const QString expression = "second";
    QVERIFY2(!WatchHandler::isWatched(expression),
             "a watch of \"second\" is left from an earlier run; remove it in the session");
    {
        SteppingSession session;
        const QString problem = session.start("MARKER: after-call");
        QVERIFY2(problem.isEmpty(), qPrintable(problem));

        // Evaluating adds and removes a watcher of its own.
        const Result<QJsonObject> evaluated
            = callDebuggerTool("debugger_evaluate_expression", {{"expression", expression}});
        QVERIFY2(evaluated, qPrintable(errorOf(evaluated)));

        const Result<QJsonObject> watched
            = callDebuggerTool("debugger_add_watch_expression", {{"expression", expression}});
        QVERIFY2(watched, qPrintable(errorOf(watched)));
    }

    // The session has ended; the user's watch outlives it.
    QVERIFY(WatchHandler::watchedExpressions().contains(expression));

    // It is there in the next session, which is also where it can be removed.
    SteppingSession next;
    const QString problem = next.start("MARKER: after-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
    const Result<QJsonObject> variables
        = callDebuggerTool("debugger_get_variables", {{"include_watchers", true}});
    QVERIFY2(variables, qPrintable(errorOf(variables)));
    QString iname;
    for (const QJsonValue &v : variables->value("variables").toArray()) {
        const QJsonObject variable = v.toObject();
        if (variable.value("iname").toString().startsWith("watch.")
            && variable.value("name").toString() == expression) {
            iname = variable.value("iname").toString();
        }
    }
    QVERIFY2(!iname.isEmpty(), "the watch is not there in the next session");
    const Result<QJsonObject> removed
        = callDebuggerTool("debugger_remove_watch_expression", {{"iname", iname}});
    QVERIFY2(removed, qPrintable(errorOf(removed)));
    QVERIFY(!WatchHandler::isWatched(expression));
}

void DebuggerUnitTests::testMcpEvaluationsShareATemporaryWatch_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpEvaluationsShareATemporaryWatch()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    const QString problem = session.start("MARKER: after-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    // Two evaluations of the same expression at once wait on one watcher, and
    // the first to answer must not take it from the other.
    const QString shared = "second + 1";
    QVERIFY(!WatchHandler::isWatched(shared));
    std::optional<Result<QJsonObject>> first;
    std::optional<Result<QJsonObject>> other;
    callMcpToolForTests("debugger_evaluate_expression", {{"expression", shared}},
                        [&first](Result<QJsonObject> result) { first = result; });
    callMcpToolForTests("debugger_evaluate_expression", {{"expression", shared}},
                        [&other](Result<QJsonObject> result) { other = result; });
    QVERIFY(QTest::qWaitFor([&] { return first && other; }, 60000));
    QVERIFY2(*first, qPrintable(errorOf(*first)));
    QVERIFY2(*other, qPrintable(errorOf(*other)));
    QCOMPARE((*other)->value("value").toString(), (*first)->value("value").toString());
    QVERIFY(!WatchHandler::isWatched(shared));

    // A watch the user adds while an evaluation waits is the user's.
    const QString kept = "second + 2";
    QVERIFY(!WatchHandler::isWatched(kept));
    std::optional<Result<QJsonObject>> evaluated;
    std::optional<Result<QJsonObject>> watched;
    callMcpToolForTests("debugger_evaluate_expression", {{"expression", kept}},
                        [&evaluated](Result<QJsonObject> result) { evaluated = result; });
    callMcpToolForTests("debugger_add_watch_expression", {{"expression", kept}},
                        [&watched](Result<QJsonObject> result) { watched = result; });
    QVERIFY(QTest::qWaitFor([&] { return evaluated && watched; }, 60000));
    QVERIFY2(*evaluated, qPrintable(errorOf(*evaluated)));
    QVERIFY2(*watched, qPrintable(errorOf(*watched)));
    QVERIFY(WatchHandler::isWatched(kept));
    const QString iname = session.engine()->watchHandler()->watcherName(kept);
    QVERIFY(session.engine()->watchHandler()->findItem(iname));
    const Result<QJsonObject> removed
        = callDebuggerTool("debugger_remove_watch_expression", {{"iname", iname}});
    QVERIFY2(removed, qPrintable(errorOf(removed)));
    QVERIFY(!WatchHandler::isWatched(kept));
}

static QJsonObject capabilityNamed(const QJsonObject &answer, const QString &name)
{
    for (const QJsonValue &c : answer.value("capabilities").toArray()) {
        if (c.toObject().value("name").toString() == name)
            return c.toObject();
    }
    return {};
}

void DebuggerUnitTests::testMcpReportsCapabilities_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testMcpReportsCapabilities()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    CommonSettings &s = commonSettings();
    const int oldAccess = s.mcpMemoryAccess();
    const QScopeGuard restore([&] { s.mcpMemoryAccess.setValue(oldAccess); });
    s.mcpMemoryAccess.setValue(CommonSettings::McpMemoryOfProcesses);

    SteppingSession session;
    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));

    const Result<QJsonObject> paused = callDebuggerTool("debugger_get_capabilities");
    QVERIFY2(paused, qPrintable(errorOf(paused)));
    QVERIFY(paused->value("has_session").toBool());

    const QJsonObject env = paused->value("environment").toObject();
    QVERIFY2(env.value("debugger").toString().contains("LLDB", Qt::CaseInsensitive)
                 || !HostOsInfo::isMacHost(),
             qPrintable(env.value("debugger").toString()));
    QCOMPARE(env.value("target_architecture").toString(),
             Abi::toString(Abi::hostAbi().architecture()));
    QCOMPARE(env.value("target_os").toString(), Abi::toString(Abi::hostAbi().os()));
    QCOMPARE(env.value("connection_type").toString(), QString("local"));
    QCOMPARE(env.value("session_type").toString(), QString("launch"));

    const QStringList availableWhilePaused{"execution_control", "call_stack", "variables",
                                           "registers", "memory_read", "threads"};
    for (const QString &name : availableWhilePaused) {
        const QJsonObject c = capabilityNamed(*paused, name);
        QCOMPARE(c.value("status").toString() + ' ' + name, "available " + name);
        QVERIFY(c.value("exposed").toBool());
    }
    QCOMPARE(capabilityNamed(*paused, "memory_read").value("permission").toString(),
             QString("granted"));
    QCOMPARE(capabilityNamed(*paused, "reverse_stepping").value("status").toString(),
             QString("not_exposed"));

    s.mcpMemoryAccess.setValue(CommonSettings::McpMemoryNever);
    const Result<QJsonObject> denied = callDebuggerTool("debugger_get_capabilities");
    QVERIFY2(denied, qPrintable(errorOf(denied)));
    const QJsonObject memory = capabilityNamed(*denied, "memory_read");
    QCOMPARE(memory.value("status").toString(), QString("permission_denied"));
    QCOMPARE(memory.value("backend_support").toString(), QString("supported"));
    QVERIFY(!memory.value("reason").toString().isEmpty());

    // Once the program has run to its end, nothing that needs a stop is available.
    const Result<QJsonObject> ran
        = callDebuggerTool("debugger_continue", {{"wait_for_completion", true}});
    QVERIFY2(ran, qPrintable(errorOf(ran)));
    QCOMPARE(ran->value("status").toString(), QString("failed"));
    const Result<QJsonObject> ended = callDebuggerTool("debugger_get_capabilities");
    QVERIFY2(ended, qPrintable(errorOf(ended)));
    QCOMPARE(capabilityNamed(*ended, "call_stack").value("status").toString(),
             QString("invalid_state"));
}

void DebuggerUnitTests::testDisabledBreakpointDoesNotStop_data()
{
    addBackendRows();
}

void DebuggerUnitTests::testDisabledBreakpointDoesNotStop()
{
    QFETCH(bool, generic);
    const BackendUnderTest backend(generic);
    if (const QString reason = backend.reasonItIsNotUnderTest(); !reason.isEmpty())
        QSKIP(qPrintable(reason));

    SteppingSession session;
    // A disabled breakpoint on a line that runs before the marker: if it
    // stops the program, the session never gets to the marker.
    BreakpointParameters params;
    params.type = BreakpointByFileAndLine;
    params.fileName = session.sourceFile();
    params.textPosition = {session.markerLine("MARKER: at-call") - 1, -1};
    params.enabled = false;
    const GlobalBreakpoint disabled = BreakpointManager::createBreakpoint(params);
    QVERIFY(disabled);
    session.keepBreakpoint(disabled);
    // cdb takes a breakpoint on a file of the same name in another directory
    // for one on this file, and the two end up on the same address. Disabling
    // that one must not disable the session's own.
    QTemporaryDir otherDir;
    QVERIFY(otherDir.isValid());
    params.fileName = FilePath::fromString(otherDir.path()) / "stepping.cpp";
    params.textPosition = {session.markerLine("MARKER: at-call"), -1};
    const GlobalBreakpoint elsewhere = BreakpointManager::createBreakpoint(params);
    QVERIFY(elsewhere);
    session.keepBreakpoint(elsewhere);
    const QScopeGuard remove([disabled, elsewhere] {
        if (disabled)
            disabled->deleteBreakpoint();
        if (elsewhere)
            elsewhere->deleteBreakpoint();
    });

    const QString problem = session.start("MARKER: at-call");
    QVERIFY2(problem.isEmpty(), qPrintable(problem));
}

static QStringList s_capturedMessages;

static void captureMessages(QtMsgType, const QMessageLogContext &, const QString &message)
{
    s_capturedMessages.append(message);
}

// The address a disassembly was asked for is not always in the answer: the
// location can have moved on, and a block does not cover every address it was
// reached from. There is no line to mark then, and line zero is not one.
void DebuggerUnitTests::testDisassemblyThatMissesTheAddressMarksNoLine()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] {
        delete engine;
        EditorManager::closeAllEditors(false);
    });
    engine->setRunParameters({});

    Location location(quint64(0x1000));
    location.setNeedsMarker(true);

    DisassemblerLines lines;
    DisassemblerLine line;
    line.address = 0x2000;
    line.data = "nop";
    lines.appendLine(line);

    s_capturedMessages.clear();
    QtMessageHandler previous = qInstallMessageHandler(captureMessages);
    const QScopeGuard restoreHandler([previous] { qInstallMessageHandler(previous); });

    DisassemblerAgent agent(engine);
    agent.setLocation(location);
    agent.setContents(lines);

    const QString complaint = Utils::findOrDefault(s_capturedMessages, [](const QString &m) {
        return m.contains("SOFT ASSERT");
    });
    QVERIFY2(complaint.isEmpty(), qPrintable("marking a line the disassembly has "
                                             "not got - " + complaint));
}

// Operating by instruction sends every location to the disassembler, so the
// question of whether one has machine code behind it is the only thing
// standing between a QML frame and a disassembly of nothing.
void DebuggerUnitTests::testOnlyMachineCodeIsOfferedADisassembly()
{
    QVERIFY2(!Location().canBeDisassembled(),
             "a location naming neither an address nor a function offered one");

    StackFrame native;
    native.function = "main";
    native.address = 0x1000;
    QVERIFY(Location(native).canBeDisassembled());

    StackFrame interpreted;
    interpreted.language = QmlLanguage;
    interpreted.function = "expression for onClicked";
    interpreted.file = FilePath::fromUserInput("Main.qml");
    interpreted.line = 26;
    QVERIFY2(!Location(interpreted).canBeDisassembled(),
             "a QML frame offered a disassembly of code it does not have");

    StackFrame java;
    java.language = JavaLanguage;
    java.function = "org.qtproject.jdwptest.NativeCall.main";
    java.file = FilePath::fromUserInput("NativeCall.java");
    java.line = 12;
    QVERIFY2(!Location(java).canBeDisassembled(),
             "a Java frame offered a disassembly of code it does not have");
}

// gdb selects only native frames, so a frame of QML compiled to C++ must not
// pass for an interpreter frame because of its file name.
void DebuggerUnitTests::testCompiledQmlFramesAreNative()
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi frameMi;
    frameMi.fromString(R"({level="0",function="onTriggered",file="Main.qml",line="30"})",
                       decoder);

    DebuggerRunParameters rp;
    QCOMPARE(StackFrame::parseFrame(frameMi, rp).language, QmlLanguage);

    rp.setQmlCompiledToNative(true);
    QCOMPARE(StackFrame::parseFrame(frameMi, rp).language, CppLanguage);
}

// The engine gdb kits get by default, not the GdbImpl the backend tests drive.
void DebuggerUnitTests::testGdbEngineTakesCompiledQmlBreakpoints()
{
    BreakpointParameters fileAndLine(BreakpointByFileAndLine);
    fileAndLine.fileName = FilePath::fromUserInput("Main.qml");
    fileAndLine.textPosition.line = 30;
    const BreakpointParameters signalEmit(BreakpointOnQmlSignalEmit);

    GdbEngine engine;
    const DebuggerEngine &asEngine = engine;
    DebuggerRunParameters rp;
    engine.setRunParameters(rp);
    QVERIFY(!asEngine.acceptsBreakpoint(fileAndLine));

    rp.setQmlCompiledToNative(true);
    engine.setRunParameters(rp);
    QVERIFY(asEngine.acceptsBreakpoint(fileAndLine));
    QVERIFY2(!asEngine.acceptsBreakpoint(signalEmit),
             "gdb took a breakpoint only the QML engine can handle");
}

void DebuggerUnitTests::testABreakpointDropsThePlacesItNoLongerStandsIn()
{
    BreakpointItem bp({});
    for (const QString &responseId : QStringList{"3.1", "3.2", "3.3"}) {
        auto sub = new SubBreakpointItem;
        sub->responseId = responseId;
        bp.appendChild(sub);
    }
    QCOMPARE(bp.childCount(), 3);

    bp.keepOnlySubBreakpoints({"3.1", "3.3"});
    QCOMPARE(bp.childCount(), 2);
    QCOMPARE(bp.childAt(0)->responseId, QString("3.1"));
    QCOMPARE(bp.childAt(1)->responseId, QString("3.3"));

    bp.keepOnlySubBreakpoints({});
    QCOMPARE(bp.childCount(), 0);

    auto engine = new GenericDebuggerEngine("test", new RecordingBackend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});

    GdbMi locations;
    locations.m_type = GdbMi::List;
    locations.m_name = "locations";
    for (const QString &responseId : QStringList{"3.1", "3.2", "3.3"}) {
        GdbMi location;
        location.m_type = GdbMi::Tuple;
        location.addConst("number", responseId);
        locations.addChild(location);
    }
    GdbMi several;
    several.m_type = GdbMi::Tuple;
    several.addConst("number", "3");
    several.addChild(locations);

    BreakpointItem reported({});
    engine->applyBkptData(several, Breakpoint(&reported));
    QCOMPARE(reported.childCount(), 3);

    GdbMi single;
    single.m_type = GdbMi::Tuple;
    single.addConst("number", "4");
    engine->applyBkptData(single, Breakpoint(&reported));
    QVERIFY2(reported.childCount() == 0,
             "the rows of the places the breakpoint stood in before are still there, and each "
             "of them offers to switch off a place it no longer has");
}

void DebuggerUnitTests::testClaimedQmlBreakpointsGetNoQmlHint()
{
    BreakpointParameters fileAndLine(BreakpointByFileAndLine);
    fileAndLine.fileName = FilePath::fromUserInput("Main.qml");
    fileAndLine.textPosition.line = 30;
    const GlobalBreakpoint qml = BreakpointManager::createBreakpoint(fileAndLine);
    const GlobalBreakpoint signalEmit = BreakpointManager::createBreakpoint(
        BreakpointParameters(BreakpointOnQmlSignalEmit));
    const QScopeGuard remove([qml, signalEmit] {
        if (qml)
            qml->deleteBreakpoint();
        if (signalEmit)
            signalEmit->deleteBreakpoint();
    });
    QVERIFY(qml);
    QVERIFY(signalEmit);

    GdbEngine engine;
    DebuggerRunParameters rp;
    rp.setQmlCompiledToNative(true);
    engine.setRunParameters(rp);

    const Result<> res = checkBreakpoints({&engine});
    QVERIFY2(!res, "the signal emit breakpoint was not reported as unhandled");
    QVERIFY2(!res.error().contains("cannot stop in it"), qPrintable(res.error()));
    QVERIFY2(!res.error().contains("QML debugging needs"), qPrintable(res.error()));
}

void DebuggerUnitTests::testUnhandledQmlBreakpointsGetAHint()
{
    BreakpointParameters fileAndLine(BreakpointByFileAndLine);
    fileAndLine.fileName = FilePath::fromUserInput("Main.qml");
    fileAndLine.textPosition.line = 30;
    const GlobalBreakpoint qml = BreakpointManager::createBreakpoint(fileAndLine);
    const QScopeGuard remove([qml] {
        if (qml)
            qml->deleteBreakpoint();
    });
    QVERIFY(qml);

    // A core file engine accepts no breakpoint at all.
    GdbEngine engine;
    DebuggerRunParameters rp;
    rp.setStartMode(AttachToCore);
    rp.setQmlCompiledToNative(true);
    engine.setRunParameters(rp);

    Result<> res = checkBreakpoints({&engine});
    QVERIFY2(!res, "the QML breakpoint was not reported as unhandled");
    QVERIFY2(res.error().contains("cannot stop in it"), qPrintable(res.error()));
    QVERIFY2(!res.error().contains("QML debugging needs"), qPrintable(res.error()));

    rp.setQmlCompiledToNative(false);
    engine.setRunParameters(rp);
    res = checkBreakpoints({&engine});
    QVERIFY2(!res, "the QML breakpoint was not reported as unhandled");
    QVERIFY2(res.error().contains("QML debugging needs"), qPrintable(res.error()));
    QVERIFY2(!res.error().contains("cannot stop in it"), qPrintable(res.error()));
}

// An engine that cannot tell reads from writes would set a watchpoint asked to
// stop on reads as one that stops on writes only.
void DebuggerUnitTests::testReadWatchpointsNeedAccessCapability()
{
    BreakpointParameters params(WatchpointAtAddress);
    params.address = 0x1000;
    params.access = WatchpointRead;
    const GlobalBreakpoint gbp = BreakpointManager::createBreakpoint(params);
    const QScopeGuard remove([gbp] {
        if (gbp)
            gbp->deleteBreakpoint();
    });
    QVERIFY(gbp);

    GdbEngine gdbEngine;
    gdbEngine.setRunParameters({});
    QVERIFY2(checkBreakpoints({&gdbEngine}), "gdb did not take the read watchpoint");

    auto engine = new GenericDebuggerEngine("test", new RecordingBackend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});
    const Result<> res = checkBreakpoints({engine});
    QVERIFY2(!res, "the read watchpoint was not reported as unhandled");
    QVERIFY2(res.error().contains("only stop where data is written"), qPrintable(res.error()));
    QVERIFY(!engine->breakHandler()->tryClaimBreakpoint(gbp));
}

// An engine that cannot set hardware breakpoints would write a trap into the
// code, which fails where the code is in flash.
void DebuggerUnitTests::testHardwareBreakpointsNeedHardwareCapability()
{
    BreakpointParameters params(BreakpointByFunction);
    params.functionName = "main";
    params.hardware = true;
    const GlobalBreakpoint gbp = BreakpointManager::createBreakpoint(params);
    const QScopeGuard remove([gbp] {
        if (gbp)
            gbp->deleteBreakpoint();
    });
    QVERIFY(gbp);

    GdbEngine gdbEngine;
    gdbEngine.setRunParameters({});
    QVERIFY2(checkBreakpoints({&gdbEngine}), "gdb did not take the hardware breakpoint");

    auto engine = new GenericDebuggerEngine("test", new RecordingBackend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});
    const Result<> res = checkBreakpoints({engine});
    QVERIFY2(!res, "the hardware breakpoint was not reported as unhandled");
    QVERIFY2(res.error().contains("cannot set hardware breakpoints"), qPrintable(res.error()));
    QVERIFY(!engine->breakHandler()->tryClaimBreakpoint(gbp));
}

// gdb has no software fallback for rwatch and awatch, so refusing them is
// common. Without a gdb process every command fails like that.
void DebuggerUnitTests::testGdbEngineReportsRefusedWatchpoints()
{
    BreakpointParameters params(WatchpointAtExpression);
    params.expression = "s";
    params.access = WatchpointRead;
    const GlobalBreakpoint gbp = BreakpointManager::createBreakpoint(params);
    const QScopeGuard remove([gbp] {
        if (gbp)
            gbp->deleteBreakpoint();
    });
    QVERIFY(gbp);

    GdbEngine engine;
    engine.setRunParameters({});
    QVERIFY(engine.breakHandler()->tryClaimBreakpoint(gbp));
    const Breakpoints bps = engine.breakHandler()->breakpoints();
    QVERIFY2(bps.isEmpty(), "the refused watchpoint is still pending");
}

void DebuggerUnitTests::testKitWithCompiledQmlDisablesQmlDebugging()
{
    Kit *kit = KitManager::defaultKit();
    QVERIFY(kit);

    auto &check = qmlCompiledToNativeCheck();
    const auto saved = check;
    const QScopeGuard restore([&check, saved] { check = saved; });
    check = [kit](const Kit *k) { return k == kit; };

    const std::unique_ptr<RunControl> runControl(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    runControl->setKit(kit);
    AspectContainerData data;
    data.append(DebuggerRunConfigurationAspect::Data::createCppAndQmlTestData());
    runControl->setAspectDataForTest(data);

    const DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl.get());
    QVERIFY(rp.isQmlCompiledToNative());
    QVERIFY(!rp.isQmlDebugging());

    // Only QML was asked for, so the kit's debugger has to take over what it can.
    AspectContainerData qmlOnly;
    qmlOnly.append(DebuggerRunConfigurationAspect::Data::createQmlTestData());
    runControl->setAspectDataForTest(qmlOnly);
    const DebuggerRunParameters native = DebuggerRunParameters::fromRunControl(runControl.get());
    QVERIFY(native.isQmlCompiledToNative());
    QVERIFY(!native.isQmlDebugging());
    if (DebuggerKitAspect::debugger(kit))
        QVERIFY(native.isCppDebugging());
    else
        QVERIFY(!native.m_validationErrors.isEmpty());

    // The kit's debugger is validated once when C++ debugging was requested already.
    Kit noDebugger;
    DebuggerKitAspect::setDebugger(&noDebugger, {});
    check = [&noDebugger](const Kit *k) { return k == &noDebugger; };
    const std::unique_ptr<RunControl> noDebuggerRun(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    noDebuggerRun->setKit(&noDebugger);
    noDebuggerRun->setAspectDataForTest(data);
    const DebuggerRunParameters once = DebuggerRunParameters::fromRunControl(noDebuggerRun.get());
    QCOMPARE(once.m_validationErrors.size(), 1);

    // Without a debugger in the kit a plugin can still bring a backend of its own.
    noDebuggerRun->setAspectDataForTest(qmlOnly);
    DebuggerRunParameters brought = DebuggerRunParameters::fromRunControl(noDebuggerRun.get());
    QVERIFY(!brought.isCppDebugging());
    QCOMPARE(brought.m_validationErrors.size(), 1);
    brought.setEngineInterface("Plugin", [](const DebuggerRunParameters &) {
        return std::unique_ptr<DebuggerEngineInterface>();
    });
    QVERIFY(brought.isCppDebugging());
    QVERIFY(brought.m_validationErrors.isEmpty());

    check = {};
    runControl->setAspectDataForTest(data);
    const DebuggerRunParameters plain = DebuggerRunParameters::fromRunControl(runControl.get());
    QVERIFY(plain.isQmlDebugging());
}

void DebuggerUnitTests::testAnEmptyDisassemblyLeavesTheViewAlone()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] {
        delete engine;
        EditorManager::closeAllEditors(false);
    });
    engine->setRunParameters({});

    Location location(quint64(0x1000));
    location.setNeedsMarker(true);

    DisassemblerAgent agent(engine);
    agent.setLocation(location);

    const int before = DocumentModel::entryCount();
    agent.setContents({});
    QCOMPARE(DocumentModel::entryCount(), before);
}

static QList<int> linkedLines(const DisassemblerAgent &agent, IEditor *editor)
{
    QList<int> lines;
    const auto widget = TextEditor::TextEditorWidget::fromEditor(editor);
    for (const QTextEdit::ExtraSelection &selection :
         widget->extraSelections(agent.linkedLinesSelection())) {
        lines.append(selection.cursor.document()->findBlock(selection.cursor.selectionStart())
                         .blockNumber());
    }
    return lines;
}

void DebuggerUnitTests::testDisassemblyLinksToItsSource()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const FilePath sourceFile = FilePath::fromString(tmp.path()) / "main.cpp";
    QVERIFY(sourceFile.writeFileContents("int main()\n{\n    int x = 1;\n    return x;\n}\n"));

    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] {
        delete engine;
        EditorManager::closeAllEditors(false);
    });
    engine->setRunParameters({});

    BoolAspect &besideSource = settings().showSourceBesideDisassembly;
    const bool wasBesideSource = besideSource();
    besideSource.setValue(true);
    const QScopeGuard restoreSetting([&besideSource, wasBesideSource] {
        besideSource.setValue(wasBesideSource);
    });

    IEditor *source = EditorManager::openEditor(sourceFile);
    QVERIFY(source);

    StackFrame frame;
    frame.function = "main";
    frame.address = 0x1000;
    frame.file = sourceFile;
    frame.line = 3;
    frame.usable = true;

    DisassemblerLines lines;
    DisassemblerLine line;
    line.lineNumber = 3;
    line.data = "    int x = 1;";
    lines.appendLine(line);
    line = {};
    line.address = 0x1000;
    line.data = "movl   $0x1,-0x4(%rbp)";
    lines.appendLine(line);
    line = {};
    line.lineNumber = 4;
    line.data = "    return x;";
    lines.appendLine(line);
    line = {};
    line.address = 0x1007;
    line.data = "mov    -0x4(%rbp),%eax";
    lines.appendLine(line);
    line = {};
    line.address = 0x100a;
    line.data = "pop    %rbp";
    lines.appendLine(line);

    DisassemblerAgent agent(engine);
    agent.setLocation(Location(frame));
    agent.setContents(lines);

    IEditor *disassembly = EditorManager::currentEditor();
    QVERIFY(disassembly && disassembly != source);
    QVERIFY2(EditorManager::visibleEditors().contains(source),
             "the disassembly took the place of the source");
    QVERIFY(EditorManager::viewIdForEditor(disassembly) != EditorManager::viewIdForEditor(source));
    QVERIFY2(DocumentModel::editorsForDocument(source->document()).size() == 1,
             "the split made for the disassembly holds a copy of the source");

    // The cursor is on the instruction at the address, which is from line 3.
    QCOMPARE(linkedLines(agent, source), QList<int>{2});
    QCOMPARE(linkedLines(agent, disassembly), (QList<int>{0, 1}));

    EditorManager::activateEditor(source);
    TextEditor::TextEditorWidget::fromEditor(source)->gotoLine(4);
    QCOMPARE(linkedLines(agent, disassembly), (QList<int>{2, 3, 4}));
    QCOMPARE(linkedLines(agent, source), QList<int>{3});

    TextEditor::TextEditorWidget::fromEditor(source)->gotoLine(1);
    QVERIFY2(linkedLines(agent, disassembly).isEmpty(), "a line without instructions linked some");
    QVERIFY(linkedLines(agent, source).isEmpty());

    // A step within the function brings the same disassembly again.
    const QTextDocument *disassemblyText
        = TextEditor::TextEditorWidget::fromEditor(disassembly)->document();
    const int revision = disassemblyText->revision();
    agent.setContents(lines);
    QCOMPARE(disassemblyText->revision(), revision);
    QCOMPARE(EditorManager::currentEditor(), disassembly);
    QCOMPARE(linkedLines(agent, source), QList<int>{2});
    QCOMPARE(linkedLines(agent, disassembly), (QList<int>{0, 1}));

    // The line under the mouse takes over from the one the cursor is on, on
    // either side, until the mouse leaves.
    const auto hover = [](IEditor *editor, int line) {
        const auto widget = TextEditor::TextEditorWidget::fromEditor(editor);
        const QTextBlock block = widget->document()->findBlockByNumber(line);
        const QPoint pos = widget->cursorRect(QTextCursor(block)).center();
        QMouseEvent move(QEvent::MouseMove, pos, widget->viewport()->mapToGlobal(pos),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(widget->viewport(), &move);
    };
    const auto leave = [](IEditor *editor) {
        QEvent event(QEvent::Leave);
        QCoreApplication::sendEvent(
            TextEditor::TextEditorWidget::fromEditor(editor)->viewport(), &event);
    };
    hover(disassembly, 3);
    QCOMPARE(linkedLines(agent, source), QList<int>{3});
    QCOMPARE(linkedLines(agent, disassembly), (QList<int>{2, 3, 4}));
    leave(disassembly);
    QCOMPARE(linkedLines(agent, source), QList<int>{2});

    hover(source, 3);
    QCOMPARE(linkedLines(agent, disassembly), (QList<int>{2, 3, 4}));
    hover(source, 0);
    QVERIFY2(linkedLines(agent, disassembly).isEmpty(), "a line without instructions linked some");
    leave(source);
    QCOMPARE(linkedLines(agent, disassembly), (QList<int>{0, 1}));

    // Another session showing the same source leaves these links alone.
    auto otherEngine = new GenericDebuggerEngine("other", new RecordingBackend);
    const QScopeGuard otherCleanup([otherEngine] { delete otherEngine; });
    otherEngine->setRunParameters({});
    DisassemblerAgent otherAgent(otherEngine);
    otherAgent.setLocation(Location(frame));
    otherAgent.setContents(lines);
    QCOMPARE(linkedLines(otherAgent, source), QList<int>{2});
    EditorManager::activateEditor(disassembly);
    QVERIFY(linkedLines(otherAgent, source).isEmpty());
    QCOMPARE(linkedLines(agent, source), QList<int>{2});

    // A source editor opened again gets the links it shows.
    QVERIFY(EditorManager::closeDocuments({source->document()}, false));
    QVERIFY(!DocumentModel::documentForFilePath(sourceFile));
    source = EditorManager::openEditor(sourceFile, {}, EditorManager::DoNotChangeCurrentEditor);
    QVERIFY(source);
    QCOMPARE(EditorManager::currentEditor(), disassembly);
    QCOMPARE(linkedLines(agent, source), QList<int>{2});

    // With the source's split gone, the split made for it again holds no
    // copy of the disassembly.
    Command *removeAllSplits = ActionManager::command(Core::Constants::REMOVE_ALL_SPLITS);
    QVERIFY(removeAllSplits && removeAllSplits->action()->isEnabled());
    removeAllSplits->action()->trigger();
    QVERIFY(!EditorManager::hasSplitter());
    EditorManager::activateEditor(disassembly);
    QCOMPARE(EditorManager::visibleEditors(), QList<IEditor *>{disassembly});
    const int sourceViewId = agent.sourceViewId(sourceFile);
    QVERIFY(sourceViewId != 0);
    QVERIFY(sourceViewId != EditorManager::viewIdForEditor(disassembly));
    QVERIFY2(DocumentModel::editorsForDocument(disassembly->document()).size() == 1,
             "the split made for the source holds a copy of the disassembly");
    removeAllSplits->action()->trigger();

    // The file named by the debug information goes through the source path mapping.
    auto mappedEngine = new GenericDebuggerEngine("mapped", new RecordingBackend);
    const QScopeGuard mappedCleanup([mappedEngine] { delete mappedEngine; });
    DebuggerRunParameters rp;
    rp.insertSourcePath("/home/qt/work", tmp.path());
    mappedEngine->setRunParameters(rp);
    DisassemblerLines mappedLines;
    for (int i = 0; i < lines.size(); ++i) {
        DisassemblerLine mappedLine = lines.at(i);
        if (mappedLine.isCode())
            mappedLine.fileName = "/home/qt/work/main.cpp";
        mappedLines.appendLine(mappedLine);
    }
    DisassemblerAgent mappedAgent(mappedEngine);
    mappedAgent.setLocation(Location(frame));
    mappedAgent.setContents(mappedLines);
    QCOMPARE(linkedLines(mappedAgent, source), QList<int>{2});
}

void DebuggerUnitTests::testMissingSourceMessage()
{
    const FilePath file = FilePath::fromUserInput("/src/foo.cpp");
    QVERIFY(msgMissingSource(file, "main").contains(file.toUserOutput()));
    QVERIFY(msgMissingSource({}, "main").contains("main"));

    // A location with neither must not be reported as an empty name.
    QVERIFY(!msgMissingSource({}, {}).contains("\"\""));
}

// A stack the way a backend reports one, with usability stated rather than
// looked up on disk.
static GdbMi stackReply(const QStringList &frames)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi data;
    data.fromString('[' + frames.join(',') + ']', decoder);
    return data;
}

void DebuggerUnitTests::testASkippedTopFrameNamesItsMissingSource()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});

    const QStringList frames
        = {R"({level="0",function="abort",file="/usr/src/abort.c",usable="0"})",
           R"({level="1",function="main",file="/src/main.cpp",usable="1"})"};
    // As the message shows it: with backslashes on Windows.
    const QString skippedFile = FilePath::fromUserInput("/usr/src/abort.c").toUserOutput();
    const auto mentions = [engine, skippedFile] {
        return engine->logWindow()->inputContents().count(skippedFile);
    };

    engine->stackHandler()->setFramesAndCurrentIndex(stackReply(frames), true);
    QCOMPARE(engine->stackHandler()->currentIndex(), 1);
    QVERIFY2(mentions() > 0, qPrintable("nothing said about the frame that was skipped:\n"
                                        + engine->logWindow()->inputContents()));

    // The same stop refreshing its stack does not say it again.
    const int said = mentions();
    engine->stackHandler()->setFramesAndCurrentIndex(stackReply(frames), true);
    QCOMPARE(mentions(), said);
}

void DebuggerUnitTests::testAStackWithoutSourcesIsFetchedInFull()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setState(InferiorStopOk, true);

    QStringList frames;
    for (int i = 0; i < settings().maximalStackDepth(); ++i)
        frames.append(QString(R"({level="%1",function="f%1",usable="0"})").arg(i));

    // The whole stack has no frame with source either: nothing more to look for.
    engine->stackHandler()->setFramesAndCurrentIndex(stackReply(frames), true);
    QVERIFY(!backend->refreshes.contains(RefreshKind::FullStack));

    // The caller with source can be below the frames that were fetched.
    engine->stackHandler()->setFramesAndCurrentIndex(stackReply(frames), false);
    QVERIFY(backend->refreshes.contains(RefreshKind::FullStack));
    QVERIFY(backend->lastStackRequest.stackDepthLimit > settings().maximalStackDepth());
}

void DebuggerUnitTests::testCompanionFramesSurviveAStackReport()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});

    const auto makeFrame = [](const QString &function, bool ofCompanion) {
        StackFrame frame;
        frame.function = function;
        frame.usable = true;
        frame.ofCompanion = ofCompanion;
        return frame;
    };
    StackHandler *stack = engine->stackHandler();
    stack->setFrames({makeFrame("Java_native", false)});
    stack->setCompanionFrames({makeFrame("callerA", true), makeFrame("callerB", true)},
                              "Java_native");
    QCOMPARE(stack->stackSize(), 3);
    QCOMPARE(stack->frameAt(0).function, QString("Java_native"));

    // The row to show is a native one, even when only the callers are usable.
    StackFrame unreadable = makeFrame("Java_native", false);
    unreadable.usable = false;
    stack->setFrames({unreadable});
    QCOMPARE(stack->stackSize(), 3);
    QVERIFY(stack->frameAt(1).isUsable());
    QCOMPARE(stack->firstUsableIndex(), 0);

    // The callers stand right below the entry point, not below the runtime
    // that called it, and the row for the rest of the stack stays last.
    stack->setFrames({makeFrame("Java_native", false), makeFrame("main", false),
                      makeFrame("start_thread", false)}, true);
    QCOMPARE(stack->stackSize(), 5);
    QCOMPARE(stack->frameAt(1).function, QString("callerA"));
    QCOMPARE(stack->frameAt(2).function, QString("callerB"));
    QCOMPARE(stack->frameAt(3).function, QString("main"));
    QCOMPARE(stack->frameAt(4).function, QString("start_thread"));
    QVERIFY(stack->isSpecialFrame(stack->stackSize()));

    // A stack cut short above the entry point keeps its row, so that the
    // frames in between can be loaded. The callers wait for them.
    stack->setFrames({makeFrame("elsewhere", false), makeFrame("main", false)}, true);
    QCOMPARE(stack->stackSize(), 2);
    QVERIFY(stack->isSpecialFrame(stack->stackSize()));

    // A complete stack without the entry point has no place for them but the
    // end, and nothing for the row to stand at the end of.
    stack->setFrames({makeFrame("elsewhere", false), makeFrame("main", false)}, false);
    QCOMPARE(stack->stackSize(), 4);
    QVERIFY(stack->frameAt(3).ofCompanion);
    QVERIFY(!stack->isSpecialFrame(stack->stackSize()));

    // Frames that are no longer current stay that way when the companion goes.
    stack->scheduleResetLocation();
    stack->setCompanionFrames({});
    QVERIFY(!stack->isContentsValid());
}

// The two engines of a session that debugs Java and C++, and the handoff
// between them, with nothing behind either but a recording backend.
class HandoffRig
{
public:
    HandoffRig()
    {
        machine->setRunParameters({});
        machine->setEngineLanguage(JavaLanguage);
        native->setRunParameters({});
    }

    void start()
    {
        handoff = std::make_unique<LanguageHandoff>(
            QList<QPointer<DebuggerEngine>>{machine.get(), native.get()});
    }

    static NativeMethodEntry entry()
    {
        NativeMethodEntry result;
        result.className = "com.example.Main";
        result.methodName = "greet";
        result.signature = "(I)V";
        result.frames = stackReply({R"({level="0",function="com.example.Main.greet"})",
                                    R"({level="1",function="Main.run",usable="1"})",
                                    R"({level="2",function="Main.main",usable="1"})"});
        return result;
    }

    static StackFrame nativeFrame(const QString &function)
    {
        StackFrame frame;
        frame.function = function;
        frame.usable = true;
        return frame;
    }

    // Reports the breakpoint the handoff asked the native engine for as in.
    bool reportInserted(quint64 address)
    {
        for (const BreakpointChangeRequest &request : std::as_const(nativeBackend->requests)) {
            if (request.op != BreakpointOp::Insert)
                continue;
            GdbMi bkpt;
            bkpt.m_type = GdbMi::Tuple;
            bkpt.addConst("number", "1");
            bkpt.addConst("enabled", "y");
            bkpt.addConst("addr", QString("0x%1").arg(address, 0, 16));
            GdbMi list;
            list.m_type = GdbMi::List;
            list.addChild(bkpt);
            emit nativeBackend->breakpointEvent(request.requestId, BreakpointOp::Insert, true,
                                                list);
            return true;
        }
        return false;
    }

    RecordingBackend *machineBackend = new RecordingBackend;
    RecordingBackend *nativeBackend = new RecordingBackend;
    std::unique_ptr<GenericDebuggerEngine> machine
        = std::make_unique<GenericDebuggerEngine>("test", machineBackend);
    std::unique_ptr<GenericDebuggerEngine> native
        = std::make_unique<GenericDebuggerEngine>("test", nativeBackend);
    std::unique_ptr<LanguageHandoff> handoff;
};

// The breakpoint at the entry point is what the machine is held for. With no
// native debugger that is running, there is nothing to ask for one.
void DebuggerUnitTests::testHandoffNeedsARunningNativeEngine()
{
    HandoffRig rig;
    rig.start();
    QCOMPARE(rig.machineBackend->handoffPossible, QList<bool>({true}));

    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QCOMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::NotArmed}));
    QVERIFY(rig.nativeBackend->requests.isEmpty());
    QCOMPARE(rig.native->stackHandler()->stackSize(), 0);
}

void DebuggerUnitTests::testHandoffHoldsTheMachineUntilTheBreakpointIsIn()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);

    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(!rig.nativeBackend->requests.isEmpty());
    QVERIFY(rig.machineBackend->handoffAnswers.isEmpty());

    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    // The program reaches the native code: the frames of the machine go below.
    StackHandler *stack = rig.native->stackHandler();
    rig.native->setState(InferiorStopOk, true);
    stack->setFrames({HandoffRig::nativeFrame("Java_com_example_Main_greet(JNIEnv*, jobject)"),
                      HandoffRig::nativeFrame("main")});
    QCOMPARE(stack->stackSize(), 4);
    QVERIFY(stack->frameAt(1).ofCompanion);
    QCOMPARE(stack->frameAt(1).language, JavaLanguage);
    QCOMPARE(stack->frameAt(1).function, QString("Main.run"));
    QVERIFY(stack->frameAt(1).level.isEmpty());
    QVERIFY(stack->frameAt(2).ofCompanion);
    QVERIFY(!stack->frameAt(3).ofCompanion);
    QCOMPARE(stack->frameAt(3).function, QString("main"));

    // The locals shown are those of the native frame. A frame of the machine has none
    // that this engine could show.
    WatchHandler *watches = rig.native->watchHandler();
    auto item = new WatchItem;
    item->iname = "local.x";
    item->name = "x";
    watches->appendNewItem(item);
    QVERIFY(watches->findItem("local.x"));
    rig.native->activateFrame(1);
    QCOMPARE(stack->currentIndex(), 1);
    QVERIFY(!watches->findItem("local.x"));

    // The reply for the native frame can still be on its way.
    GdbMi locals;
    QStringDecoder decoder(QStringDecoder::Utf8);
    locals.fromString(R"({data=[{iname="local.x",name="x",type="int",value="1"}]})", decoder);
    emit rig.nativeBackend->refreshDataReceived(0, RefreshKind::Locals, locals);
    QVERIFY(!watches->findItem("local.x"));

    // The machine stands again, which ends the step that was handed over.
    rig.machine->setState(InferiorStopOk, true);
    QCOMPARE(stack->stackSize(), 2);
}

// The frames of the machine go in on the report of the stack that arrives at the
// native code. A frame further down that has source is still the one to land on.
void DebuggerUnitTests::testHandoffLandsBelowAnEntryPointWithoutSource()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);

    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    StackHandler *stack = rig.native->stackHandler();
    rig.native->setState(InferiorStopOk, true);
    stack->setFramesAndCurrentIndex(
        stackReply({R"x({level="0",function="Java_com_example_Main_greet(JNIEnv*, jobject)",)x"
                    R"(usable="0"})",
                    R"({level="1",function="main",file="/src/main.cpp",usable="1"})"}),
        true);
    QCOMPARE(stack->stackSize(), 4);
    QVERIFY(stack->frameAt(1).ofCompanion);
    QCOMPARE(stack->frameAt(3).function, QString("main"));
    QCOMPARE(stack->currentIndex(), 3);
}

// A breakpoint in, but at no place the debugger knows, stops nothing.
void DebuggerUnitTests::testHandoffGivesUpWithoutAResolvedBreakpoint()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);

    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(rig.reportInserted(0));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::NotArmed}));
}

void DebuggerUnitTests::testHandoffStepOutLetsTheNativeCodeRunOut()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);
    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    rig.native->setState(InferiorStopOk, true);
    rig.native->stackHandler()->setFrames(
        {HandoffRig::nativeFrame("Java_com_example_Main_greet(JNIEnv*, jobject)")});
    rig.native->stackHandler()->setCurrentIndex(0);

    // The machine has its step out armed, so the native code only has to run.
    rig.native->handleExecStepOut();
    QCOMPARE(rig.nativeBackend->lastExecuted.command, ExecutionCommand::Continue);

    // Looking at a caller of the machine does not change where the step out ends.
    rig.nativeBackend->lastExecuted = {};
    rig.native->stackHandler()->setFrames(
        {HandoffRig::nativeFrame("Java_com_example_Main_greet(JNIEnv*, jobject)")});
    QVERIFY(rig.native->stackHandler()->frameAt(1).ofCompanion);
    rig.native->stackHandler()->setCurrentIndex(1);
    rig.native->handleExecStepOut();
    QCOMPARE(rig.nativeBackend->lastExecuted.command, ExecutionCommand::Continue);
}

// The engine reports the threads of a stop after its stack, so the thread that
// is current when the stack comes is the one of the stop before.
void DebuggerUnitTests::testHandoffBelongsToTheThreadThatArrived()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);

    ThreadsHandler *threads = rig.native->threadsHandler();
    const auto reportThreads = [threads](const QString &current) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString(R"({threads=[{id="1",state="stopped"},{id="2",state="stopped"}],)"
                        R"(current-thread-id=")" + current + R"("})", decoder);
        threads->setThreads(data);
    };
    reportThreads("2");

    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    const QString jniFunction = "Java_com_example_Main_greet(JNIEnv*, jobject)";
    StackHandler *stack = rig.native->stackHandler();
    rig.native->setState(InferiorStopOk, true);
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 3);
    reportThreads("1");

    // Another thread has no Java callers below its frames.
    reportThreads("2");
    stack->setFrames({HandoffRig::nativeFrame("main")});
    QCOMPARE(stack->stackSize(), 1);

    // The one that arrived gets them back, and its step out is the armed one.
    reportThreads("1");
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 3);
    stack->setCurrentIndex(0);
    rig.native->handleExecStepOut();
    QCOMPARE(rig.nativeBackend->lastExecuted.command, ExecutionCommand::Continue);

    // A later stop in another thread, with its stack before its threads: the
    // current thread is still the one that arrived, which must not end it.
    rig.native->setState(InferiorRunOk, true);
    rig.native->setState(InferiorStopOk, true);
    stack->setFrames({HandoffRig::nativeFrame("main")});
    reportThreads("2");
    QCOMPARE(stack->stackSize(), 1);
    reportThreads("1");
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 3);
    stack->setCurrentIndex(0);
    rig.nativeBackend->lastExecuted = {};
    rig.native->handleExecStepOut();
    QCOMPARE(rig.nativeBackend->lastExecuted.command, ExecutionCommand::Continue);

    // The threads before the stack, with the rows of another thread still in
    // the stack handler: nothing was left undecided, so this must not end it.
    rig.native->setState(InferiorRunOk, true);
    rig.native->setState(InferiorStopOk, true);
    reportThreads("2");
    stack->setFrames({HandoffRig::nativeFrame("main")});
    QCOMPARE(stack->stackSize(), 1);
    rig.native->setState(InferiorRunOk, true);
    rig.native->setState(InferiorStopOk, true);
    reportThreads("1");
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 3);
    stack->setCurrentIndex(0);
    rig.nativeBackend->lastExecuted = {};
    rig.native->handleExecStepOut();
    QCOMPARE(rig.nativeBackend->lastExecuted.command, ExecutionCommand::Continue);

    // The same function in another thread is a step out of its own.
    rig.nativeBackend->lastExecuted = {};
    reportThreads("2");
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 1);
    stack->setCurrentIndex(0);
    rig.native->handleExecStepOut();
    QVERIFY(rig.nativeBackend->lastExecuted.command != ExecutionCommand::Continue);
}

// Another thread can call the same native method first.
void DebuggerUnitTests::testHandoffWaitsForTheThreadThatStepped()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);

    ThreadsHandler *threads = rig.native->threadsHandler();
    const auto reportThreads = [threads](const QString &current) {
        QStringDecoder decoder(QStringDecoder::Utf8);
        GdbMi data;
        data.fromString(R"({threads=[{id="1",name="stepper-thread-",state="stopped"},)"
                        R"({id="2",name="other",state="stopped"}],)"
                        R"(current-thread-id=")" + current + R"("})", decoder);
        threads->setThreads(data);
    };

    NativeMethodEntry entry = HandoffRig::entry();
    entry.threadName = "stepper-thread-long";
    emit rig.machine->nativeMethodEntered(entry);
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    const QString jniFunction = "Java_com_example_Main_greet(JNIEnv*, jobject)";
    StackHandler *stack = rig.native->stackHandler();
    rig.native->setState(InferiorStopOk, true);
    reportThreads("2");
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 1);

    // The thread that stepped gets there later, and the names are cut short.
    rig.native->setState(InferiorRunOk, true);
    rig.native->setState(InferiorStopOk, true);
    reportThreads("1");
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 3);
}

// Only a name of 15 characters can have been cut short.
void DebuggerUnitTests::testHandoffDoesNotTakeAShortNameForACutOne()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);

    NativeMethodEntry entry = HandoffRig::entry();
    entry.threadName = "Thread-12";
    emit rig.machine->nativeMethodEntered(entry);
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    rig.native->setState(InferiorStopOk, true);
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi data;
    data.fromString(R"({threads=[{id="1",name="Thread-1",state="stopped"},)"
                    R"({id="2",name="Thread-12",state="stopped"}],)"
                    R"(current-thread-id="1"})", decoder);
    rig.native->threadsHandler()->setThreads(data);
    StackHandler *stack = rig.native->stackHandler();
    stack->setFrames({HandoffRig::nativeFrame("Java_com_example_Main_greet(JNIEnv*, jobject)")});
    QCOMPARE(stack->stackSize(), 1);
}

// The main thread is "main" in the virtual machine and the name of the
// process in the native debugger, and no other thread is called "main".
void DebuggerUnitTests::testHandoffAcceptsAThreadKnownByAnotherName()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);

    NativeMethodEntry entry = HandoffRig::entry();
    entry.threadName = "main";
    emit rig.machine->nativeMethodEntered(entry);
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    rig.native->setState(InferiorStopOk, true);
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi data;
    data.fromString(R"({threads=[{id="1",name="java",state="stopped"},)"
                    R"({id="2",name="worker",state="stopped"}],)"
                    R"(current-thread-id="1"})", decoder);
    rig.native->threadsHandler()->setThreads(data);
    StackHandler *stack = rig.native->stackHandler();
    stack->setFrames({HandoffRig::nativeFrame("Java_com_example_Main_greet(JNIEnv*, jobject)")});
    QCOMPARE(stack->stackSize(), 3);
}

// A stop deeper than the fetched part of the stack does not show whether the
// native method was left, so the frames of the machine stay.
void DebuggerUnitTests::testHandoffSurvivesAStackCutAboveTheEntryPoint()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    rig.machine->setState(InferiorRunOk, true);
    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(rig.reportInserted(0x1000));
    QTRY_COMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::Armed}));

    const QString jniFunction = "Java_com_example_Main_greet(JNIEnv*, jobject)";
    StackHandler *stack = rig.native->stackHandler();
    rig.native->setState(InferiorStopOk, true);
    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    QCOMPARE(stack->stackSize(), 3);

    StackFrames deep;
    for (int i = 0; i != 20; ++i)
        deep.append(HandoffRig::nativeFrame(QString("deep%1").arg(i)));
    stack->setFrames(deep, true);
    QVERIFY(stack->canExpand());
    QCOMPARE(stack->stackSize(), 20);

    stack->setFrames({HandoffRig::nativeFrame(jniFunction)});
    stack->setCurrentIndex(0);
    rig.native->handleExecStepOut();
    QCOMPARE(rig.nativeBackend->lastExecuted.command, ExecutionCommand::Continue);
    QCOMPARE(stack->stackSize(), 3);
}

void DebuggerUnitTests::testHandoffLetsGoOfAHeldMachineWhenItEnds()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(rig.machineBackend->handoffAnswers.isEmpty());

    rig.handoff.reset();
    QCOMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::NotArmed}));
    QCOMPARE(rig.machineBackend->handoffPossible, QList<bool>({true, false}));
}

// Inserting the breakpoint can stop the native program for a moment, and the
// states of that detour are no reason to give the machine up.
void DebuggerUnitTests::testHandoffWaitsThroughTheStopsOfTheInsertion()
{
    HandoffRig rig;
    rig.start();
    rig.native->setState(InferiorRunOk, true);
    emit rig.machine->nativeMethodEntered(HandoffRig::entry());
    QVERIFY(!rig.nativeBackend->requests.isEmpty());

    rig.native->setState(InferiorStopRequested, true);
    rig.native->setState(InferiorStopOk, true);
    rig.native->setState(InferiorRunRequested, true);
    rig.native->setState(InferiorRunOk, true);
    QVERIFY(rig.machineBackend->handoffAnswers.isEmpty());

    rig.native->setState(EngineShutdownRequested, true);
    QCOMPARE(rig.machineBackend->handoffAnswers, HandoffAnswers({HandoffOutcome::NotArmed}));
}

void DebuggerUnitTests::testSkippedMachineryFramesStaySilent()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});

    const QStringList frames
        = {R"({level="0",function="qt_message_fatal",machinery="1",usable="0"})",
           R"({level="1",function="main",file="/src/main.cpp",usable="1"})"};

    const bool wasCollapsing = settings().collapseMachineryFrames();
    const QScopeGuard restore([wasCollapsing] {
        settings().collapseMachineryFrames.setValue(wasCollapsing);
    });

    // Collapsed, the run is a placeholder for frames nobody asked to see;
    // expanded, it is the machinery frames themselves. Skipping either is
    // deliberate, so there is nothing to explain.
    for (const bool collapsing : {true, false}) {
        settings().collapseMachineryFrames.setValue(collapsing);
        const QString before = engine->logWindow()->inputContents();
        engine->stackHandler()->setFramesAndCurrentIndex(stackReply(frames), true);
        QVERIFY2(engine->logWindow()->inputContents() == before,
                 qPrintable(QString("a machinery frame was explained away (collapsing %1): %2")
                                .arg(collapsing)
                                       .arg(engine->logWindow()->inputContents()
                                                .mid(before.size()))));
    }
}

// What a session leaves behind when it ends without reporting an empty stack
// first. Whatever still asks for the current frame then must not be sent to
// one that is gone.
void DebuggerUnitTests::testAnEmptiedStackHasNoCurrentFrame()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});

    StackHandler *stack = engine->stackHandler();
    stack->setFramesAndCurrentIndex(
        stackReply({R"({level="0",function="main",file="/src/main.cpp",usable="1"})"}), true);
    QCOMPARE(stack->currentIndex(), 0);

    stack->removeAll();
    QCOMPARE(stack->currentIndex(), -1);

    s_capturedMessages.clear();
    QtMessageHandler previous = qInstallMessageHandler(captureMessages);
    const QScopeGuard restoreHandler([previous] { qInstallMessageHandler(previous); });
    QVERIFY(!stack->currentFrame().isUsable());
    const QString complaint = Utils::findOrDefault(s_capturedMessages, [](const QString &m) {
        return m.contains("SOFT ASSERT");
    });
    QVERIFY2(complaint.isEmpty(), qPrintable(complaint));
}

void DebuggerUnitTests::testAFailedRunRestoresOnlyAPendingReset()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] { delete engine; });
    engine->setRunParameters({});
    StackHandler *stack = engine->stackHandler();

    // The frames of the stop the run reached complete the reset.
    stack->scheduleResetLocation();
    stack->setFramesAndCurrentIndex(
        stackReply({R"({level="0",function="main",file="/src/main.cpp",usable="1"})"}), true);
    QVERIFY(stack->isContentsValid());

    // A run that did not reset anything has nothing to restore.
    stack->cancelResetLocation();
    QVERIFY(stack->isContentsValid());

    stack->scheduleResetLocation();
    QVERIFY(!stack->isContentsValid());
    stack->cancelResetLocation();
    QVERIFY(stack->isContentsValid());

    // Once the target ran, a later failed run does not bring back the stack
    // of the stop before.
    stack->scheduleResetLocation();
    stack->commitResetLocation();
    stack->cancelResetLocation();
    QVERIFY(!stack->isContentsValid());
}

// Attaching stops the inferior wherever it happens to be, and a backend whose
// run asks for it to go on resumes that stop by itself. Where every one of
// these tests starts: such a stop, reported as what it is.
static void reportAnAttachStopThatIsResumed(RecordingBackend *backend)
{
    emit backend->inferiorEvent(InferiorEvent::EngineSetupOk);
    emit backend->inferiorEvent(InferiorEvent::RunAndInferiorStopOkAndResuming);
}

// On Android that stop is every thread parked in libc's syscall(). With no
// source for the frame, reading it puts disassembly in the editor and asks for
// more of it, all before the run has reached main().
void DebuggerUnitTests::testAResumedAttachStopLeavesTheViewsAlone()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    engine->start();
    reportAnAttachStopThatIsResumed(backend);

    QCOMPARE(engine->state(), InferiorStopOk);
    QVERIFY2(!backend->refreshes.contains(RefreshKind::FullStack),
             "the stack was read from an attach stop the backend resumes at once");
    QVERIFY2(!backend->refreshes.contains(RefreshKind::Threads),
             "the threads were read from an attach stop the backend resumes at once");
}

void DebuggerUnitTests::testTogglingDebuggingHelpersRereadsTheLocals()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    DebuggerSettings &s = settings();
    const QList<BoolAspect *> aspects = {&s.useDebuggingHelpers, &s.autoDerefPointers,
                                         &s.useDynamicType, &s.allowInferiorCalls};
    const QList<bool> wereOn = Utils::transform(aspects, [](BoolAspect *a) { return (*a)(); });
    const QScopeGuard cleanup([engine, aspects, wereOn] {
        delete engine;
        for (int i = 0; i < aspects.size(); ++i)
            aspects.at(i)->setValue(wereOn.at(i));
    });
    engine->setRunParameters({});
    engine->setDevice({});

    engine->start();
    reportAnAttachStopThatIsResumed(backend);
    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunOk);

    // A running inferior has no locals to show.
    for (BoolAspect *aspect : aspects) {
        backend->refreshes.clear();
        aspect->setValue(!(*aspect)());
        QVERIFY2(!backend->refreshes.contains(RefreshKind::Locals),
                 qPrintable("the locals were read from a running inferior after toggling "
                            + Utils::stringFromKey(aspect->settingsKey())));
    }

    emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
    QCOMPARE(engine->state(), InferiorStopOk);
    for (BoolAspect *aspect : aspects) {
        backend->refreshes.clear();
        aspect->setValue(!(*aspect)());
        QVERIFY2(backend->refreshes.contains(RefreshKind::Locals),
                 qPrintable("the locals ignored the toggle of "
                            + Utils::stringFromKey(aspect->settingsKey())));
    }
}

static GdbMi localsRefreshData(const QString &items)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi data;
    data.fromString("{data=[" + items + "]}", decoder);
    return data;
}

// An engine that only shows the locals it is given.
class StaticLocalsEngine final : public DebuggerEngine
{
public:
    void stopInferior() { setState(InferiorStopOk, true); }
    void showLocals(const GdbMi &data) { updateLocalsView(data); }
    int localsRequests = 0;

private:
    void doUpdateLocals(const UpdateParameters &) final { ++localsRequests; }
    bool hasCapability(unsigned) const final { return false; }
    bool acceptsBreakpoint(const BreakpointParameters &) const final { return false; }
    void insertBreakpoint(const Breakpoint &) final {}
    void removeBreakpoint(const Breakpoint &) final {}
    void updateBreakpoint(const Breakpoint &) final {}
    void selectThread(const Thread &) final {}
    void setupEngine() final {}
    void shutdownInferior() final {}
    void shutdownEngine() final {}
};

// The rows are copied with the children that are loaded, and the debugger is
// not asked for more.
void DebuggerUnitTests::testCopiedRowsTakeTheirLoadedChildren()
{
    auto engine = new StaticLocalsEngine;
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->stopInferior();
    engine->showLocals(localsRefreshData(
        R"({iname="local.i",name="i",value="1",type="int",numchild="0"},)"
        R"({iname="local.p",name="p",value="",type="Point",numchild="2",children=[)"
        R"({iname="local.p.x",name="x",value="3",type="int",numchild="0"},)"
        R"({iname="local.p.y",name="y",value="4",type="int",numchild="0"}]},)"
        R"({iname="local.q",name="q",value="",type="Point",numchild="2"})"));
    WatchHandler *handler = engine->watchHandler();
    QVERIFY(handler->findItem("local.p.x"));
    QVERIFY(!handler->isExpandedIName("local.p"));
    const int requests = engine->localsRequests;

    QApplication::clipboard()->clear();
    handler->copyRowsToClipboard({"local.p", "local.i"});
    QCOMPARE(QApplication::clipboard()->text(),
             "i\t1\tint\np\t\tPoint\n\tx\t3\tint\n\ty\t4\tint\n");

    handler->copyRowsToClipboard({"local.p.y"});
    QCOMPARE(QApplication::clipboard()->text(), "y\t4\tint\n");

    handler->copyRowsToClipboard({"local.q"});
    QCOMPARE(QApplication::clipboard()->text(), "q\t\tPoint\n");

    handler->copyRowsToClipboard({"local.p.y", "local.i"});
    QCOMPARE(QApplication::clipboard()->text(), "i\t1\tint\ny\t4\tint\n");

    handler->copyRowsToClipboard({"local.p.y", "local.q"});
    QCOMPARE(QApplication::clipboard()->text(), "y\t4\tint\nq\t\tPoint\n");

    QCOMPARE(engine->localsRequests, requests);
}

static QList<int> refreshKinds(const QList<RefreshKind> &kinds)
{
    return Utils::transform(kinds, [](RefreshKind kind) { return int(kind); });
}

static QList<int> takeRefreshes(RecordingBackend *backend)
{
    return refreshKinds(std::exchange(backend->refreshes, {}));
}

// The backends leave the refreshes after a reload to the engine, which asks
// for them after the reload and only for the views a stop shows.
void DebuggerUnitTests::testReloadsAreFollowedByWhatTheStopShows()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});

    engine->start();
    reportAnAttachStopThatIsResumed(backend);
    takeRefreshes(backend);

    engine->loadAllSymbols();
    QCOMPARE(takeRefreshes(backend), refreshKinds({RefreshKind::AllSymbols, RefreshKind::Modules}));
    engine->reloadDebuggingHelpers();
    QCOMPARE(takeRefreshes(backend), refreshKinds({RefreshKind::DebuggingHelpers}));

    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunOk);
    takeRefreshes(backend);

    engine->loadAllSymbols();
    QCOMPARE(takeRefreshes(backend), refreshKinds({RefreshKind::AllSymbols, RefreshKind::Modules}));
    engine->reloadDebuggingHelpers();
    QCOMPARE(takeRefreshes(backend), refreshKinds({RefreshKind::DebuggingHelpers}));

    emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
    QCOMPARE(engine->state(), InferiorStopOk);
    takeRefreshes(backend);

    engine->loadAllSymbols();
    QCOMPARE(takeRefreshes(backend),
             refreshKinds({RefreshKind::AllSymbols, RefreshKind::Modules, RefreshKind::FullStack}));
    engine->reloadDebuggingHelpers();
    QCOMPARE(takeRefreshes(backend),
             refreshKinds({RefreshKind::DebuggingHelpers, RefreshKind::Locals}));
}

// The flavor goes with each request, so a changed setting reaches the session
// that is running.
void DebuggerUnitTests::testDisassemblyFollowsTheFlavorSetting()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    BoolAspect &intel = settings().intelFlavor;
    const bool wasIntel = intel();
    const QScopeGuard cleanup([engine, &intel, wasIntel] {
        delete engine;
        intel.setValue(wasIntel);
    });
    engine->setRunParameters({});

    DisassemblerAgent agent(engine);
    for (const bool on : {true, false, true}) {
        intel.setValue(on);
        engine->fetchDisassembler(&agent);
        QVERIFY(!backend->disassemblyFlavors.isEmpty());
        QVERIFY(backend->disassemblyFlavors.last()
                == (on ? DisassemblyFlavor::Intel : DisassemblyFlavor::Att));
    }
}

// A core file is never stopped, its state is InferiorUnrunnable.
void DebuggerUnitTests::testACoreSessionReadsModulesAndSources()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    engine->start();
    emit backend->inferiorEvent(InferiorEvent::EngineSetupOk);
    emit backend->inferiorEvent(InferiorEvent::RunOkAndInferiorUnrunnable);
    QCOMPARE(engine->state(), InferiorUnrunnable);
    QVERIFY2(backend->refreshes.contains(RefreshKind::Modules), "the core's modules stayed unread");

    backend->refreshes.clear();
    engine->reloadSourceFiles();
    QVERIFY2(backend->refreshes.contains(RefreshKind::SourceFiles),
             "the core's source files stayed unread");
}

void DebuggerUnitTests::testModulesPointToTheDebuggersDevice()
{
    const FilePath remoteApp = FilePath::fromParts(u"ssh", u"somehost", u"/opt/app/bin/app");
    const FilePath remoteGdb = FilePath::fromParts(u"ssh", u"somehost", u"/usr/bin/gdb");
    const FilePath localGdb = FilePath::fromParts({}, {}, u"/usr/bin/gdb");
    for (const FilePath &debugger : {remoteGdb, localGdb}) {
        auto backend = new RecordingBackend;
        auto engine = new GenericDebuggerEngine("test", backend);
        const QScopeGuard deleteEngine([engine] { delete engine; });
        DebuggerRunParameters rp;
        rp.setInferiorExecutable(remoteApp);
        rp.setDebugger({CommandLine(debugger)});
        engine->setRunParameters(rp);

        engine->start();
        emit backend->inferiorEvent(InferiorEvent::EngineSetupOk);
        emit backend->inferiorEvent(InferiorEvent::RunOkAndInferiorUnrunnable);

        GdbMi data;
        QStringDecoder decoder(QStringDecoder::Utf8);
        data.fromString(R"([{modulepath="/usr/lib/libfoo.so"},)"
                        R"({modulepath="docker://other/usr/lib/libbar.so"}])",
                        decoder);
        emit backend->refreshDataReceived(0, RefreshKind::Modules, data);

        const Modules modules = engine->modulesHandler()->modules();
        QCOMPARE(modules.size(), 2);
        QCOMPARE(modules.at(0).modulePath, debugger.withNewPath("/usr/lib/libfoo.so"));
        QCOMPARE(modules.at(1).modulePath,
                 FilePath::fromParts(u"docker", u"other", u"/usr/lib/libbar.so"));
    }
}

static GdbMi stackRefreshData(int frameCount, const QString &hasMore = {}, bool machinery = false)
{
    QStringList frames;
    for (int i = 0; i < frameCount; ++i) {
        frames.append(QString(R"({level="%1",function="f%1",file="/src/main.cpp",usable="0",)"
                              R"(machinery="%2"})")
                          .arg(i)
                          .arg(int(machinery)));
    }
    QString text = "{stack={frames=[" + frames.join(',') + ']';
    if (!hasMore.isEmpty())
        text += ",hasmore=\"" + hasMore + '"';
    text += "}}";
    QStringDecoder decoder(QStringDecoder::Utf8);
    GdbMi data;
    data.fromString(text, decoder);
    return data;
}

void DebuggerUnitTests::testMoreFetchesTheStackAStepAtATime()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    IntegerAspect &depth = settings().maximalStackDepth;
    const int oldDepth = depth();
    const QScopeGuard cleanup([engine, &depth, oldDepth] {
        delete engine;
        depth.setValue(oldDepth);
    });
    depth.setValue(2);
    engine->setRunParameters({});
    engine->setDevice({});

    engine->start();
    reportAnAttachStopThatIsResumed(backend);
    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunOk);
    emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
    QCOMPARE(engine->state(), InferiorStopOk);
    QCOMPARE(backend->lastStackRequest.stackDepthLimit, 2);

    StackHandler *stack = engine->stackHandler();
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(2));
    QVERIFY2(stack->canExpand(), "a stack cut at the limit offers no <More>");
    const QModelIndex more = stack->index(stack->stackSize(), StackFunctionNameColumn,
                                          stack->index(0, 0));
    QCOMPARE(more.data().toString(), QString("<More>"));
    QVERIFY2(more.flags().testFlag(Qt::ItemIsEnabled), "<More> cannot be clicked");

    engine->activateFrame(stack->stackSize());
    QCOMPARE(backend->lastStackRequest.stackDepthLimit, 2 * 10 + 3);
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(5));
    QVERIFY2(!stack->canExpand(), "a stack shorter than its limit still offers <More>");
    engine->loadAllSymbols();
    QCOMPARE(backend->lastStackRequest.stackDepthLimit, 2 * 10 + 3);
    engine->reloadFullStack();
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(5));
    engine->loadAllSymbols();
    QCOMPARE(backend->lastStackRequest.stackDepthLimit, -1);

    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunOk);
    emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(2, "0"));
    QVERIFY2(!stack->canExpand(), "a stack the backend reports complete still offers <More>");
    engine->loadAdditionalQmlStack();
    emit backend->refreshDataReceived(99999, RefreshKind::FullStack, stackRefreshData(1));
    engine->loadAllSymbols();
    QCOMPARE(backend->lastStackRequest.stackDepthLimit, 2);

    BoolAspect &collapse = settings().collapseMachineryFrames;
    const bool wasCollapsing = collapse();
    const QScopeGuard restoreCollapse([&collapse, wasCollapsing] {
        collapse.setValue(wasCollapsing);
    });
    collapse.setValue(true);
    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunOk);
    emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(2, {}, true));
    engine->activateFrame(stack->stackSize());
    const int firstLimit = backend->lastStackRequest.stackDepthLimit;
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack,
                                      stackRefreshData(firstLimit, {}, true));
    QVERIFY2(stack->canExpand(), "a collapsed stack cut at the limit offers no <More>");
    engine->activateFrame(stack->stackSize());
    QVERIFY2(backend->lastStackRequest.stackDepthLimit > firstLimit,
             "<More> on a collapsed stack does not fetch more frames");
}

void DebuggerUnitTests::testStackMoreRowIsEnabled()
{
    auto engine = new GenericDebuggerEngine("test", new RecordingBackend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    engine->setDevice({});

    StackFrame frame;
    frame.level = "0";
    frame.function = "main";
    frame.usable = true;
    StackHandler *handler = engine->stackHandler();
    handler->setFrames({frame}, true);

    const QModelIndex thread = handler->index(0, 0);
    const QModelIndex more = handler->index(1, StackFunctionNameColumn, thread);
    QCOMPARE(more.data().toString(), QString("<More>"));
    QVERIFY(more.flags() & Qt::ItemIsEnabled);
}

// Creating a QML stack while the QML engine of the same session is stopped
// freezes the inferior. A stopped QML engine of another session does not.
void DebuggerUnitTests::testAQmlStackWaitsOnlyForTheQmlEngineOfItsOwnSession()
{
    const auto stopped = [](RecordingBackend *backend, GenericDebuggerEngine *engine) {
        engine->setRunParameters({});
        engine->setDevice({});
        engine->start();
        reportAnAttachStopThatIsResumed(backend);
        emit backend->inferiorEvent(InferiorEvent::RunRequested);
        emit backend->inferiorEvent(InferiorEvent::RunOk);
        emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
        return engine->state() == InferiorStopOk;
    };

    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    auto otherBackend = new RecordingBackend;
    auto other = new GenericDebuggerEngine("test", otherBackend);
    const QScopeGuard deleteOther([other] { delete other; });
    other->setObjectName("QmlEngine");
    auto companionBackend = new RecordingBackend;
    auto companion = new GenericDebuggerEngine("test", companionBackend);
    const QScopeGuard deleteCompanion([companion] { delete companion; });
    companion->setObjectName("QmlEngine");

    QVERIFY(stopped(backend, engine));
    QVERIFY(stopped(otherBackend, other));
    QVERIFY(stopped(companionBackend, companion));

    engine->loadAdditionalQmlStack();
    QVERIFY2(backend->refreshes.contains(RefreshKind::QmlStack),
             "a QML engine of another session blocked the QML stack");

    backend->refreshes.clear();
    engine->addCompanionEngine(companion);
    engine->loadAdditionalQmlStack();
    QVERIFY2(!backend->refreshes.contains(RefreshKind::QmlStack),
             "a QML stack was requested while the QML engine of the session is stopped");
}

// The model shows a toggle before the backend answers it, and a failure restores
// the state from before that toggle, unless a later one has changed it since.
void DebuggerUnitTests::testAFailedSubBreakpointToggleRestoresItsState()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    BreakpointItem bp({});
    auto sub = new SubBreakpointItem;
    sub->responseId = "3.1";
    sub->params.enabled = false;
    bp.appendChild(sub);
    const SubBreakpoint sbp(sub);

    const auto toggle = [&](bool enabled) {
        sbp->params.enabled = enabled;
        engine->enableSubBreakpoint(sbp, enabled);
        return backend->requests.last().requestId;
    };
    const auto answer = [&](quint64 requestId, bool ok) {
        emit backend->breakpointEvent(requestId, BreakpointOp::EnableSub, ok, {});
    };

    answer(toggle(true), false);
    QVERIFY2(!sbp->params.enabled, "a failed toggle kept showing the state asked for");

    const quint64 enable = toggle(true);
    const quint64 disable = toggle(false);
    answer(enable, false);
    QVERIFY2(!sbp->params.enabled, "a failed toggle undid the later one");
    answer(disable, true);
    QVERIFY(!sbp->params.enabled);

    const quint64 enableAgain = toggle(true);
    const quint64 disableAgain = toggle(false);
    answer(enableAgain, false);
    answer(disableAgain, false);
    QVERIFY2(!sbp->params.enabled, "two failed toggles left the state the backend refused");

    toggle(true);
    answer(toggle(true), false);
    QVERIFY2(!sbp->params.enabled, "a toggle that never got its answer blocked the restore");
}

// That stop is the only one an attach has, so a resume the debugger refuses
// leaves the session on it with nothing in the views, unless the engine goes
// back for the stop it skipped.
void DebuggerUnitTests::testARefusedResumeReadsTheAttachStopAfterAll()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    engine->start();
    reportAnAttachStopThatIsResumed(backend);

    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunFailed);

    QCOMPARE(engine->state(), InferiorStopOk);
    QVERIFY2(backend->refreshes.contains(RefreshKind::FullStack),
             "the resume was refused and the stack of the stop it skipped stayed unread");
    QVERIFY2(backend->refreshes.contains(RefreshKind::Threads),
             "the threads of that stop stayed unread as well");
}

// What is owed is that one stop. Once the inferior has run, the views belong
// to wherever it went, and a run that fails later must not reach back for the
// attach.
void DebuggerUnitTests::testASuccessfulRunDropsTheUnreadAttachStop()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});
    // A stop the inferior ran into selects the perspective, which only an
    // engine that was given its views has.
    engine->setDevice({});

    engine->start();
    reportAnAttachStopThatIsResumed(backend);

    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunOk);
    emit backend->inferiorEvent(InferiorEvent::SpontaneousStop);
    QCOMPARE(engine->state(), InferiorStopOk);

    // The stop the inferior ran into filled the views itself.
    backend->refreshes.clear();
    emit backend->inferiorEvent(InferiorEvent::RunRequested);
    emit backend->inferiorEvent(InferiorEvent::RunFailed);
    QVERIFY2(!backend->refreshes.contains(RefreshKind::FullStack),
             "a run that failed after the inferior had run read the attach stop again");
}

// A command can change memory, registers and variables. The inferior stays
// where it is, so there is no stop to fill the views again.
void DebuggerUnitTests::testADebuggerCommandRereadsTheViews()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    engine->start();
    emit backend->inferiorEvent(InferiorEvent::EngineSetupOk);
    emit backend->inferiorEvent(InferiorEvent::RunAndInferiorStopOk);
    QCOMPARE(engine->state(), InferiorStopOk);

    StackHandler *stack = engine->stackHandler();
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(3));
    engine->activateFrame(1);

    backend->refreshes.clear();
    static_cast<DebuggerEngine *>(engine)->executeDebuggerCommand("x = 1");
    // Until the command is through, it may still let the inferior go on.
    QVERIFY2(!backend->refreshes.contains(RefreshKind::FullStack),
             "the views were read before the command was through");
    emit backend->debuggerCommandDone();
    QVERIFY2(backend->refreshes.contains(RefreshKind::FullStack),
             "the views kept what they showed before the command");
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(3));
    QCOMPARE(stack->currentIndex(), 1);
}

// The debugger followed the command to another frame, so the frame the view
// showed is no longer the one to go back to.
void DebuggerUnitTests::testASelectionMovingCommandIsNotUndoneByTheReread()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard deleteEngine([engine] { delete engine; });
    engine->setRunParameters({});

    engine->start();
    emit backend->inferiorEvent(InferiorEvent::EngineSetupOk);
    emit backend->inferiorEvent(InferiorEvent::RunAndInferiorStopOk);
    QCOMPARE(engine->state(), InferiorStopOk);
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(3));

    backend->refreshes.clear();
    static_cast<DebuggerEngine *>(engine)->executeDebuggerCommand("up");
    GdbMi selected;
    selected.m_type = GdbMi::Tuple;
    selected.addConst("id", "7");
    GdbMi frame;
    frame.m_type = GdbMi::Tuple;
    frame.m_name = "frame";
    frame.addConst("level", "2");
    selected.addChild(frame);
    emit backend->threadEvent(ThreadEvent::Selected, selected);
    QVERIFY2(backend->selectedThreads.contains("7"),
             "the reread would read the stack of the thread the command left");
    emit backend->debuggerCommandDone();
    QVERIFY2(backend->refreshes.contains(RefreshKind::FullStack),
             "the views kept what they showed before the command");
    backend->activatedFrames.clear();
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(3));
    QCOMPARE(engine->stackHandler()->currentIndex(), 2);
    QVERIFY2(!backend->activatedFrames.contains(0),
             "the reread put the debugger back on the frame it had left");

    // The next command does not move the selection, so the frame stays.
    backend->refreshes.clear();
    static_cast<DebuggerEngine *>(engine)->executeDebuggerCommand("print x");
    emit backend->debuggerCommandDone();
    backend->activatedFrames.clear();
    emit backend->refreshDataReceived(backend->lastStackRequest.requestId,
                                      RefreshKind::FullStack, stackRefreshData(3));
    QCOMPARE(engine->stackHandler()->currentIndex(), 2);
    QVERIFY2(!backend->activatedFrames.contains(0),
             "a later command put the debugger back on the first frame");
}

void DebuggerUnitTests::testTheDisassemblyMessageIsSaidOncePerStop()
{
    auto backend = new RecordingBackend;
    auto engine = new GenericDebuggerEngine("test", backend);
    const QScopeGuard cleanup([engine] {
        delete engine;
        EditorManager::closeAllEditors(false);
    });
    engine->setRunParameters({});

    StackFrame frame;
    frame.function = "ntdll!RtlAllocateHeap";
    frame.address = 0x1000;
    const Location loc(frame);
    QVERIFY(loc.canBeDisassembled());
    QVERIFY(!loc.hasDebugInfo());

    const auto mentions = [engine, &frame] {
        return engine->logWindow()->inputContents().count(frame.function);
    };

    engine->gotoLocation(loc);
    const int said = mentions();
    QVERIFY2(said > 0, qPrintable("nothing said before showing disassembly:\n"
                                  + engine->logWindow()->inputContents()));

    // An action that merely re-shows the current location does not repeat it.
    engine->gotoLocation(loc);
    QCOMPARE(mentions(), said);
}

void DebuggerUnitTests::testScratchEditorAdoptsSavedName()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // Declared after the directory so the editor is gone before the file it
    // was saved to.
    const QScopeGuard cleanup([] { EditorManager::closeAllEditors(false); });

    openTextEditor("Backtrace$", "line1\nline2\n");
    IEditor *editor = EditorManager::currentEditor();
    QVERIFY(editor);
    IDocument *doc = editor->document();
    QVERIFY(doc);
    QVERIFY(!doc->preferredDisplayName().isEmpty());
    QVERIFY(doc->isTemporary());

    QVERIFY(DocumentManager::saveDocument(doc, FilePath::fromString(tmp.path()) / "bt.txt"));
    QVERIFY(doc->preferredDisplayName().isEmpty());
    QVERIFY(!doc->isTemporary());
}

void DebuggerUnitTests::testNamespaceFromQObjectRtti_data()
{
    QTest::addColumn<QByteArray>("symbol");
    QTest::addColumn<QString>("expected");

    QTest::newRow("typeinfo") << QByteArray("_ZTIN4MyNs7QObjectE") << QString("MyNs");
    QTest::newRow("typename") << QByteArray("_ZTSN4MyNs7QObjectE") << QString("MyNs");
    QTest::newRow("vtable") << QByteArray("_ZTVN4MyNs7QObjectE") << QString("MyNs");
    QTest::newRow("nested") << QByteArray("_ZTIN1A1B7QObjectE") << QString("A::B");
    QTest::newRow("two-digit-length") << QByteArray("_ZTIN10MyLongerNs7QObjectE")
                                      << QString("MyLongerNs");
    QTest::newRow("other-class") << QByteArray("_ZTIN4MyNs14QObjectPrivateE") << QString();
    QTest::newRow("no-components") << QByteArray("_ZTIN0E") << QString();
    QTest::newRow("empty-nesting") << QByteArray("_ZTINE") << QString();
    QTest::newRow("not-nested") << QByteArray("_ZTI7QObject") << QString();
    QTest::newRow("length-past-end") << QByteArray("_ZTIN18MyNS7QObjectE") << QString();
    QTest::newRow("length-misaligned") << QByteArray("_ZTIN9Short7QObjectE") << QString();
    QTest::newRow("length-overflow") << QByteArray("_ZTIN99999999999999999997QObjectE")
                                     << QString();
    QTest::newRow("length-wrapping") << QByteArray("_ZTIN18446744073709551617A7QObjectE")
                                     << QString();
}

void DebuggerUnitTests::testNamespaceFromQObjectRtti()
{
    QFETCH(QByteArray, symbol);
    QFETCH(QString, expected);

    QCOMPARE(namespaceFromQObjectRtti(symbol), expected);
}

void DebuggerUnitTests::testTerminateMessage()
{
    // All three ways the C++ runtime announces a std::terminate, not just the
    // uncaught exception that causes most of them.
    QVERIFY(isTerminateMessage(u"terminate called after throwing an instance of 'int'"));
    QVERIFY(isTerminateMessage(u"terminate called without an active exception"));
    QVERIFY(isTerminateMessage(u"terminate called recursively"));

    // The message arrives mixed into the inferior's own output, and on the
    // collector path still wrapped in gdb's stream record.
    QVERIFY(isTerminateMessage(u"computing...\nterminate called recursively\n"));
    QVERIFY(isTerminateMessage(u"&\"terminate called recursively\\n\""));

    QVERIFY(!isTerminateMessage(u"Application exited with exit code 1"));
    QVERIFY(!isTerminateMessage(u""));
}

void DebuggerUnitTests::testWinShortPathName()
{
    QVERIFY(isAscii("C:/build/app.exe"));
    QVERIFY(!isAscii(QString::fromUtf8("C:/J\xc3\xbcrgen/app.exe")));

    // ASCII entries, empty entries and missing paths come back unchanged.
    QCOMPARE(winShortPathList("C:\\a;;C:\\b"), QString("C:\\a;;C:\\b"));
    const QString missing = QString::fromUtf8("C:/does/not/exist/\xc3\xbc");
    QCOMPARE(winShortPathName(missing), missing);
    QCOMPARE(winShortExecutablePath("C:\\a\\b.exe"), QString("C:\\a\\b.exe"));

    // Only the non-ASCII prefix goes, so that a/plugin.cpp stays apart from b/plugin.cpp.
    QCOMPARE(asciiPathTail("C:/proj/a/plugin.cpp"), QString("C:/proj/a/plugin.cpp"));
    QCOMPARE(asciiPathTail(QString::fromUtf8("C:/J\xc3\xbcrgen/proj/a/plugin.cpp")),
             QString("proj/a/plugin.cpp"));
    QCOMPARE(asciiPathTail(QString::fromUtf8("C:/proj/\xc3\xbc/a/plugin.cpp")),
             QString("a/plugin.cpp"));
    QCOMPARE(asciiPathTail(QString::fromUtf8("C:/proj/J\xc3\xbcrgen.cpp")),
             QString::fromUtf8("J\xc3\xbcrgen.cpp"));

    if (!HostOsInfo::isWindowsHost())
        return;
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString longDir = tmp.path() + QString::fromUtf8("/J\xc3\xbcrgen");
    QVERIFY(QDir().mkpath(longDir));
    const QString shortDir = winShortPathName(longDir);
    if (shortDir == longDir)
        QSKIP("No 8.3 names on this volume");
    QVERIFY(isAscii(shortDir));
    QVERIFY(!shortDir.contains('\\'));
    QCOMPARE(QFileInfo(shortDir).canonicalFilePath(), QFileInfo(longDir).canonicalFilePath());

    const QString exe = longDir + "/LongExecutableName.exe";
    QFile file(exe);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    const QString shortExe = winShortExecutablePath(exe);
    QVERIFY(isAscii(shortExe));
    QVERIFY(shortExe.endsWith("/LongExecutableName.exe"));
}

void DebuggerUnitTests::testUnresolvedLegacyLanguagesSurviveASave()
{
    const FilePath proFile = m_tmpDir->absolutePath("simple/simple.pro");
    Kit * const kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to set up its project with.");
    CppEditor::Tests::ProjectOpenerAndCloser projectManager;
    QVERIFY(projectManager.open(proFile, kit));
    QCOMPARE(projectManager.projects().size(), 1);
    BuildConfiguration * const bc = projectManager.projects().first()->activeBuildConfiguration();
    QVERIFY(bc);

    // "C++: Automatic, QML: Enabled", as Qt Creator 18 and earlier wrote it.
    Store legacy;
    legacy.insert("RunConfiguration.UseQmlDebugger", TriState::Enabled.toVariant());
    legacy.insert("RunConfiguration.UseCppDebuggerAuto", true);

    DebuggerRunConfigurationAspect aspect(bc);
    aspect.fromMap(legacy);

    Store saved;
    aspect.toMap(saved);

    // Nothing has picked a combo box item yet, so saving must leave the settings alone. Writing
    // out what they currently amount to would turn the automatic C++ choice into an explicit
    // one, and there is no way back from that on the next load.
    QCOMPARE(TriState::fromVariant(saved.value("RunConfiguration.UseCppDebugger")),
             TriState::Default);
    QCOMPARE(saved.value("RunConfiguration.UseCppDebuggerAuto").toBool(), true);
    QCOMPARE(TriState::fromVariant(saved.value("RunConfiguration.UseQmlDebugger")),
             TriState::Enabled);
    QVERIFY(!saved.contains("RunConfiguration.DebuggerLanguages"));
}

void DebuggerUnitTests::testLegacyQmlAndPythonKeepsBothLanguages()
{
    const FilePath proFile = m_tmpDir->absolutePath("simple/simple.pro");
    Kit * const kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to set up its project with.");
    CppEditor::Tests::ProjectOpenerAndCloser projectManager;
    QVERIFY(projectManager.open(proFile, kit));
    QCOMPARE(projectManager.projects().size(), 1);
    BuildConfiguration * const bc = projectManager.projects().first()->activeBuildConfiguration();
    QVERIFY(bc);

    Store legacy;
    legacy.insert("RunConfiguration.UseQmlDebugger", TriState::Enabled.toVariant());
    legacy.insert("RunConfiguration.UsePythonDebugger", TriState::Enabled.toVariant());

    DebuggerRunConfigurationAspect aspect(bc);
    aspect.fromMap(legacy);

    QVERIFY(aspect.useQmlDebugger());
    QVERIFY(aspect.usePythonDebugger());
}

void DebuggerUnitTests::testProjectSourcePathMap()
{
    Store stored;
    stored.insert("RunConfiguration.SourcePathMap",
                  QVariantMap{{"/build/lib", "/src/lib"}, {"/build/shared", "/src/project"}});
    DebuggerRunConfigurationAspect aspect(nullptr);
    aspect.fromMap(stored);
    const SourcePathMap projectMap = aspect.sourcePathMap();
    QCOMPARE(projectMap.value("/build/lib"), "/src/lib");

    Store saved;
    aspect.toMap(saved);
    QCOMPARE(saved.value("RunConfiguration.SourcePathMap"),
             stored.value("RunConfiguration.SourcePathMap"));

    // The project settings reader hands nested maps back as stores.
    DebuggerRunConfigurationAspect reloaded(nullptr);
    reloaded.fromMap(storeFromMap(mapFromStore(saved)));
    QCOMPARE(reloaded.sourcePathMap(), projectMap);

    TypedAspect<SourcePathMap> &globalAspect = settings().sourcePathMap;
    const SourcePathMap globalBefore = globalAspect();
    const QScopeGuard restore([&globalAspect, globalBefore] {
        globalAspect.setValue(globalBefore);
    });
    globalAspect.setValue({{"/build/shared", "/src/global"}, {"/build/other", "/src/other"}});

    DebuggerRunParameters rp;
    rp.m_projectSourcePathMap = projectMap;
    const SourcePathMap merged = userSourcePathMap(rp);
    QCOMPARE(merged.value("/build/lib"), "/src/lib");
    QCOMPARE(merged.value("/build/shared"), "/src/project");
    QCOMPARE(merged.value("/build/other"), "/src/other");
}

void DebuggerUnitTests::testJavaOnlyEnablesNoOtherDebugger()
{
    const FilePath proFile = m_tmpDir->absolutePath("simple/simple.pro");
    Kit * const kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to set up its project with.");
    CppEditor::Tests::ProjectOpenerAndCloser projectManager;
    QVERIFY(projectManager.open(proFile, kit));
    QCOMPARE(projectManager.projects().size(), 1);
    BuildConfiguration * const bc = projectManager.projects().first()->activeBuildConfiguration();
    QVERIFY(bc);

    Store stored;
    stored.insert("RunConfiguration.DebuggerLanguages", "Java");
    DebuggerRunConfigurationAspect aspect(bc);
    aspect.fromMap(stored);

    QVERIFY(aspect.useJavaDebugger());
    QVERIFY(!aspect.isAutomatic());
    // A C++ project, which "Automatic" would debug with the C++ debugger.
    QVERIFY(!aspect.useCppDebugger());
    QVERIFY(!aspect.useQmlDebugger());
    QVERIFY(!aspect.usePythonDebugger());

    Store saved;
    aspect.toMap(saved);
    QCOMPARE(saved.value("RunConfiguration.DebuggerLanguages").toString(), QString("Java"));
}

void DebuggerUnitTests::testAutomaticDebugsAJavaLaunchAsJava()
{
    const auto fixedUp = [](const QString &executable, DebuggerStartMode startMode) {
        DebuggerRunParameters rp;
        rp.setCppEngineType(GdbEngineType);
        rp.setUseTerminal(true);
        rp.setStartMode(startMode);
        rp.setInferiorExecutable(FilePath::fromString(executable));
        RunControl runControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        QTC_CHECK(rp.fixupParameters(&runControl));
        return rp;
    };

    const DebuggerRunParameters java = fixedUp("/nonexistent/java", NoStartMode);
    QVERIFY(java.isJavaDebugging());
    QVERIFY(!java.isCppDebugging());
    QVERIFY(!java.useTerminal());
    QVERIFY(fixedUp("/nonexistent/javaw", StartExternal).isJavaDebugging());
    // Attaching to the process of the virtual machine stays native debugging.
    QVERIFY(!fixedUp("/nonexistent/java", AttachToLocalProcess).isJavaDebugging());
    QVERIFY(!fixedUp("/nonexistent/javac", NoStartMode).isJavaDebugging());
}

void DebuggerUnitTests::testPdbOwnsTheTerminalOnlyForALocalPythonRun()
{
    const auto owns = [](bool useTerminal, bool cpp, const FilePath &interpreter) {
        DebuggerRunParameters rp;
        rp.m_isPythonDebugging = true;
        rp.setUseTerminal(useTerminal);
        rp.setCppEngineType(cpp ? GdbEngineType : NoEngineType);
        rp.setInterpreter(interpreter);
        return rp.pdbOwnsTerminal();
    };
    const FilePath local = FilePath::fromString("/usr/bin/python3");
    const FilePath remote = FilePath::fromParts(u"device", u"remote", u"/usr/bin/python3");

    QVERIFY(owns(true, false, local));
    QVERIFY(!owns(false, false, local));
    QVERIFY(!owns(true, true, local));
    QVERIFY(!owns(true, false, remote));
}

void DebuggerUnitTests::testOverrideKitDebugger()
{
    const auto setOverride = [](const QString &value, EnvironmentItem::Operation operation) {
        Environment::modifySystemEnvironment(
            {EnvironmentItem("QTC_DEBUGGER_PATH", value, operation)});
    };

    const bool wasSet = qtcEnvironmentVariableIsSet("QTC_DEBUGGER_PATH");
    const QString oldValue = qtcEnvironmentVariable("QTC_DEBUGGER_PATH");
    const QScopeGuard restore([&] {
        setOverride(oldValue, wasSet ? EnvironmentItem::SetEnabled : EnvironmentItem::Unset);
    });
    setOverride({}, EnvironmentItem::Unset);

    // What fromRunControl() leaves for a kit without a debugger.
    const auto kitWithoutDebugger = [] {
        DebuggerRunParameters rp;
        rp.m_validationErrors.append("The kit does not have a debugger set.");
        rp.m_version = "kit's version";
        return rp;
    };

    DebuggerRunParameters rp = kitWithoutDebugger();
    rp.overrideKitDebugger("/sdk/gdb", GdbEngineType);
    QCOMPARE(rp.debugger().command.executable(), FilePath("/sdk/gdb"));
    QCOMPARE(rp.debugger().environment.value("LC_NUMERIC"), QString("C"));
    QCOMPARE(rp.cppEngineType(), GdbEngineType);
    QVERIFY(rp.version().isEmpty());
    QVERIFY(rp.m_validationErrors.isEmpty());

    // The run configuration does not debug C++.
    rp = kitWithoutDebugger();
    rp.m_cppDebuggingRequested = false;
    rp.overrideKitDebugger("/sdk/gdb", GdbEngineType);
    QCOMPARE(rp.cppEngineType(), NoEngineType);

    setOverride("/usr/bin/my-gdb", EnvironmentItem::SetEnabled);
    rp = kitWithoutDebugger();
    rp.overrideKitDebugger("/sdk/gdb", GdbEngineType);
    QCOMPARE(rp.debugger().command.executable(), FilePath("/usr/bin/my-gdb"));
}

// A backend that gets through a session as soon as it is asked to.
class SessionBackend final : public RecordingBackend
{
public:
    void start() override
    {
        report(InferiorEvent::EngineSetupOk, InferiorEvent::RunAndInferiorRunOk);
    }
    void execute(const ExecutionRequest &request) override
    {
        if (request.command == ExecutionCommand::Interrupt)
            report(InferiorEvent::StopOk);
    }
    void shutdownInferior(ShutdownMode) override { report(InferiorEvent::ShutdownFinished); }
    void shutdownEngine() override { report(InferiorEvent::EngineShutdownFinished); }

private:
    // Not from within the call: the engine changes its state after making it.
    void report(InferiorEvent first, std::optional<InferiorEvent> second = {})
    {
        QMetaObject::invokeMethod(this, [this, first, second] {
            emit inferiorEvent(first);
            if (second)
                emit inferiorEvent(*second);
        }, Qt::QueuedConnection);
    }
};

// A plugin with a debugger of its own brings the backend. Neither the type of
// the kit's debugger nor what is wrong with it matters then.
void DebuggerUnitTests::testPluginBringsTheBackend()
{
    Kit *kit = KitManager::defaultKit();
    QVERIFY(kit);

    const std::unique_ptr<RunControl> runControl(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    runControl->setKit(kit);
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl.get());
    rp.setInferiorExecutable(FilePath::fromUserInput("/nonexistent/program"));
    // A Windows binary, a debugger that does not fit it, and does not work either.
    rp.setToolChainAbi(Abi(Abi::X86Architecture, Abi::WindowsOS, Abi::WindowsMsvc2022Flavor,
                           Abi::PEFormat, 64));
    rp.setCppEngineType(GdbEngineType);
    rp.m_validationErrors.append("The debugger of the kit is broken.");

    QPointer<SessionBackend> backend;
    DebuggerStartMode startMode = NoStartMode;
    rp.setEngineInterface("Plugin", [&backend, &startMode](const DebuggerRunParameters &params) {
        startMode = params.startMode();
        auto created = std::make_unique<SessionBackend>();
        backend = created.get();
        return created;
    });
    QVERIFY(rp.isCppDebugging());
    QCOMPARE(rp.cppEngineType(), NoEngineType);

    const QList<QPointer<DebuggerEngine>> before = EngineManager::engines();
    connect(runControl.get(), &RunControl::stopped,
            &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);
    runControl->setRunRecipe(debuggerRecipe(runControl.get(), rp));
    runControl->start();

    // EngineManager holds the engines other tests left behind, too.
    const auto newEngine = [&before] {
        for (const QPointer<DebuggerEngine> &candidate : EngineManager::engines()) {
            if (candidate && !before.contains(candidate))
                return candidate;
        }
        return QPointer<DebuggerEngine>();
    };
    QTRY_VERIFY(newEngine() && newEngine()->state() == InferiorRunOk);
    QVERIFY(backend);
    QCOMPARE(startMode, StartInternal);
    QCOMPARE(newEngine()->runParameters().engineInterfaceName(), QString("Plugin"));

    runControl->initiateStop();
    QTestEventLoop::instance().enterLoop(30);
    QVERIFY(!QTestEventLoop::instance().timeout());
}

// The plugin could not build its backend, for instance because a binary of
// its debugger is missing. That ends the run with a message.
void DebuggerUnitTests::testPluginFailsToBringTheBackend()
{
    Kit *kit = KitManager::defaultKit();
    QVERIFY(kit);

    const std::unique_ptr<RunControl> runControl(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    runControl->setKit(kit);
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl.get());
    rp.setInferiorExecutable(FilePath::fromUserInput("/nonexistent/program"));
    rp.setStartMode(StartInternal);
    rp.setEngineInterface("Plugin", [](const DebuggerRunParameters &) {
        return std::unique_ptr<DebuggerEngineInterface>();
    });

    QStringList errors;
    connect(runControl.get(), &RunControl::appendMessage, runControl.get(),
            [&errors](const QString &message, OutputFormat format) {
        if (format == ErrorMessageFormat)
            errors.append(message);
    });
    const QList<QPointer<DebuggerEngine>> before = EngineManager::engines();
    bool stopped = false;
    connect(runControl.get(), &RunControl::stopped, runControl.get(),
            [&stopped] { stopped = true; });
    runControl->setRunRecipe(debuggerRecipe(runControl.get(), rp));
    runControl->start();
    QTRY_VERIFY(stopped);

    QVERIFY2(Utils::anyOf(errors, [](const QString &message) {
                 return message.contains("\"Plugin\" could not be created");
             }),
             qPrintable(errors.join('\n')));
    QCOMPARE(EngineManager::engines(), before);
}

// The backend cannot set up the session, for instance because it does not
// reach the target. That ends the run, and the backend with it.
void DebuggerUnitTests::testPluginBackendFailsToSetUp()
{
    class FailingBackend final : public RecordingBackend
    {
    public:
        // Before start() returns, as a backend does that fails at once.
        void start() override { emit inferiorEvent(InferiorEvent::EngineSetupFailed); }
    };

    Kit *kit = KitManager::defaultKit();
    QVERIFY(kit);

    const std::unique_ptr<RunControl> runControl(
        new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE));
    runControl->setKit(kit);
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl.get());
    rp.setInferiorExecutable(FilePath::fromUserInput("/nonexistent/program"));
    rp.setStartMode(StartInternal);
    QPointer<FailingBackend> backend;
    rp.setEngineInterface("Plugin", [&backend](const DebuggerRunParameters &) {
        auto created = std::make_unique<FailingBackend>();
        backend = created.get();
        return created;
    });

    bool stopped = false;
    connect(runControl.get(), &RunControl::stopped, runControl.get(),
            [&stopped] { stopped = true; });
    runControl->setRunRecipe(debuggerRecipe(runControl.get(), rp));
    runControl->start();
    QTRY_VERIFY(stopped);
    QTRY_VERIFY(!backend);
}

// The backend a plugin brings debugs C++, so it is not used where C++ is not
// debugged.
void DebuggerUnitTests::testPluginBackendNeedsCppDebugging()
{
    const auto create = [](const DebuggerRunParameters &) {
        return std::make_unique<SessionBackend>();
    };

    DebuggerRunParameters rp;
    rp.m_cppDebuggingRequested = false;
    rp.setEngineInterface("Plugin", create);
    QVERIFY(!rp.isCppDebugging());

    rp = {};
    rp.setEngineInterface("Plugin", create);
    rp.setStartMode(AttachToQmlServer);
    QVERIFY(!rp.isCppDebugging());

    rp = {};
    rp.setStartMode(AttachToQmlServer);
    rp.setEngineInterface("Plugin", create);
    QVERIFY(!rp.isCppDebugging());

    rp = {};
    rp.setEngineInterface("Plugin", create);
    rp.setCppEngineType(NoEngineType);
    QVERIFY(!rp.isCppDebugging());
    QVERIFY(rp.engineInterfaceName().isEmpty());

    rp = {};
    rp.setEngineInterface("Plugin", create);
    rp.setInferiorExecutable(FilePath::fromString("/nonexistent/java"));
    RunControl runControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    QVERIFY(rp.fixupParameters(&runControl));
    QVERIFY(rp.isJavaDebugging());
    QVERIFY(!rp.isCppDebugging());
}

void DebuggerUnitTests::testNativeMixedEnvironmentVariableWins()
{
    const auto setOverride = [](const QString &value, EnvironmentItem::Operation operation) {
        Environment::modifySystemEnvironment(
            {EnvironmentItem("QTC_DEBUGGER_NATIVE_MIXED", value, operation)});
    };

    const bool wasSet = qtcEnvironmentVariableIsSet("QTC_DEBUGGER_NATIVE_MIXED");
    const QString oldValue = qtcEnvironmentVariable("QTC_DEBUGGER_NATIVE_MIXED");
    const QScopeGuard restore([&] {
        setOverride(oldValue, wasSet ? EnvironmentItem::SetEnabled : EnvironmentItem::Unset);
    });
    setOverride({}, EnvironmentItem::Unset);

    DebuggerRunParameters rp;
    rp.setCppEngineType(GdbEngineType);
    rp.setQmlDebugging(true);

    rp.setNativeMixedEnabled(true);
    QVERIFY(rp.isNativeMixedDebugging());
    rp.setNativeMixedEnabled(false);
    QVERIFY(!rp.isNativeMixedDebugging());

    setOverride("1", EnvironmentItem::SetEnabled);
    rp.setNativeMixedEnabled(false);
    QVERIFY(rp.isNativeMixedDebugging());

    setOverride("0", EnvironmentItem::SetEnabled);
    rp.setNativeMixedEnabled(true);
    QVERIFY(!rp.isNativeMixedDebugging());

    setOverride({}, EnvironmentItem::Unset);
    rp.setNativeMixedEnabled(true);
    QVERIFY(rp.isNativeMixedDebugging());
}

void DebuggerUnitTests::testCombinedEngineNeedsNoQmlChannel()
{
    const auto usesQmlChannel = [](bool nativeMixed) {
        DebuggerRunParameters rp;
        rp.setCppEngineType(GdbEngineType);
        rp.setQmlDebugging(true);
        rp.setNativeMixedEnabled(nativeMixed);
        RunControl runControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        rp.setupPortsGatherer(&runControl);
        QTC_CHECK(runControl.usesDebugChannel());
        return runControl.usesQmlChannel();
    };

    QVERIFY(usesQmlChannel(false));
    QVERIFY(!usesQmlChannel(true));
}

// The qml runtime opens a window, and there may be no display to open it on.
static Environment headlessEnvironment()
{
    Environment env = Environment::systemEnvironment();
    env.set("QT_QPA_PLATFORM", "offscreen");
    return env;
}

// Objects without a parent are fetched only once their item gets expanded.
static void expandParentlessObjects(DebuggerEngine *engine)
{
    WatchHandler *handler = engine->watchHandler();
    const WatchItem *root = handler->findItem("inspect");
    if (!root)
        return;
    for (const WatchItem *engineItem : *root) {
        const QString iname = engineItem->iname + ".[parentless]";
        if (handler->findItem(iname) && !handler->isExpandedIName(iname))
            handler->fetchMore(iname);
    }
}

static const char s_parentlessObjectSource[] = R"(import QtQuick

Item {
    id: root
    property QtObject host: null
    property Component hostComponent: Component {
        QtObject {
            id: host
            property QtObject orphan: null
            property Component orphanComponent: Component {
                QtObject {
                    id: orphanObject
                    property int orphanValue: 7
                }
            }
            Component.onCompleted: host.orphan = orphanComponent.createObject(null)
        }
    }
    Component.onCompleted: root.host = hostComponent.createObject(null)
}
)";

// Parentless objects are fetched again whenever the object tree is rebuilt,
// which happens after each burst of object creations. Their properties must
// wait for the expansion, or the application keeps dumping them.
void DebuggerUnitTests::testQmlInspectorLeavesParentlessObjectsCollapsed()
{
    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to run qml from.");
    const FilePath qml = (QtSupport::QtKitAspect::qtVersion(kit)->binPath() / "qml")
                             .withExecutableSuffix();
    if (!qml.isExecutableFile())
        QSKIP("The Qt of this kit has no qml tool.");
    if (!settings().showQmlObjectTree())
        QSKIP("The QML object tree is switched off.");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath source = FilePath::fromString(dir.path()) / "main.qml";
    QVERIFY(source.writeFileContents(QByteArray(s_parentlessObjectSource)));

    quint16 port = 0;
    {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost));
        port = probe.serverPort();
    }
    Process inferior;
    inferior.setCommand({qml, {QString("-qmljsdebugger=port:%1,block").arg(port),
                               source.nativePath()}});
    inferior.setEnvironment(headlessEnvironment());
    inferior.start();
    QVERIFY(inferior.waitForStarted());

    const QList<QPointer<DebuggerEngine>> before = EngineManager::engines();
    auto runControl = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl->setKit(kit);
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    QUrl server;
    server.setScheme(Utils::urlTcpScheme());
    server.setHost("127.0.0.1");
    server.setPort(port);
    rp.setQmlServer(server);
    rp.setStartMode(AttachToQmlServer);
    connect(runControl, &RunControl::stopped,
            &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);
    runControl->setRunRecipe(debuggerRecipe(runControl, rp));
    runControl->start();

    const QScopeGuard stop([runControl, &inferior] {
        runControl->initiateStop();
        QTestEventLoop::instance().enterLoop(30);
        inferior.kill();
        inferior.waitForFinished();
    });

    QPointer<DebuggerEngine> engine;
    const auto findOrphan = [&engine, &before]() -> WatchItem * {
        for (const QPointer<DebuggerEngine> &candidate : EngineManager::engines()) {
            if (candidate && !before.contains(candidate))
                engine = candidate;
        }
        if (!engine)
            return nullptr;
        WatchItem *inspect = engine->watchHandler()->findItem("inspect");
        if (!inspect)
            return nullptr;
        expandParentlessObjects(engine);
        return inspect->findAnyChild([](TreeItem *item) {
            return static_cast<WatchItem *>(item)->name == "orphanObject";
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(findOrphan(), 30000);
    const QString orphanIName = findOrphan()->iname;
    const QString propertiesIName = orphanIName + ".[properties]";

    WatchHandler *watchHandler = engine->watchHandler();
    QVERIFY2(!watchHandler->findItem(propertiesIName),
             "a collapsed parentless object reported its properties anyway");

    watchHandler->fetchMore(orphanIName);
    QTRY_VERIFY_WITH_TIMEOUT(watchHandler->findItem(propertiesIName + ".orphanValue"), 30000);
}

// Objects made with createObject(null) have no parent, so the inspector hangs
// them directly below their engine. The test starts the churning only after
// the ticks: a new object makes the inspector fetch the tree again, which
// brings every value along whether or not its change came through.
static const char s_parentlessObjectsQml[] = R"QML(
import QtQuick
import QtQuick.Window

Window {
    id: root
    property int ticks: 0
    property int churns: 0
    property bool churning: false
    property bool spawning: false
    property var ticking
    property var churned
    property QtObject box: QtObject {
        id: holder
        property QtObject inner: QtObject { id: nested; property int tick: root.ticks }
    }

    Component {
        id: tickingComponent
        QtObject { id: tickingOrphan; property int tick: root.ticks }
    }
    Component {
        id: churnedComponent
        QtObject { id: churnedOrphan; property QtObject child: QtObject { id: orphanChild } }
    }
    Component {
        id: lateComponent
        QtObject { id: lateChild }
    }
    Timer {
        interval: 100
        repeat: true
        running: true
        onTriggered: ++root.ticks
    }
    Timer {
        interval: 50
        running: root.spawning
        onTriggered: {
            root.spawning = false
            lateComponent.createObject(holder)
        }
    }
    Timer {
        interval: 400
        repeat: true
        running: root.churning
        onTriggered: {
            if (root.churned)
                root.churned.destroy()
            root.churned = churnedComponent.createObject(null)
            ++root.churns
        }
    }
    Component.onCompleted: ticking = tickingComponent.createObject(null)
}
)QML";

// The item Locals shows for a property of the inspected object with the given
// QML id. Asks for the properties when they are not there yet.
static WatchItem *inspectedItem(DebuggerEngine *engine, const QString &id,
                                const QString &property)
{
    WatchHandler *handler = engine->watchHandler();
    const WatchItem *root = handler->findItem("inspect");
    if (!root)
        return nullptr;
    const WatchItem *object = root->findAnyChild([&id](TreeItem *item) {
        return static_cast<WatchItem *>(item)->name == id;
    });
    if (!object) {
        expandParentlessObjects(engine);
        return nullptr;
    }
    if (WatchItem *item = handler->findItem(object->iname + ".[properties]." + property))
        return item;
    handler->fetchMore(object->iname);
    return nullptr;
}

static std::optional<int> inspectedProperty(DebuggerEngine *engine, const QString &id,
                                            const QString &property)
{
    if (const WatchItem *item = inspectedItem(engine, id, property)) {
        bool ok = false;
        const int value = item->value.toInt(&ok);
        if (ok)
            return value;
    }
    return {};
}

void DebuggerUnitTests::testInspectorFollowsParentlessObjects()
{
    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to run qml from.");
    const FilePath qml = QtSupport::QtKitAspect::qtVersion(kit)->qmlRuntimeFilePath();
    if (!qml.isExecutableFile())
        QSKIP("The Qt of the kit has no qml runtime.");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath mainQml = FilePath::fromString(dir.path()) / "Main.qml";
    QVERIFY(mainQml.writeFileContents(s_parentlessObjectsQml));

    // Nothing here can answer the dialog about breakpoints that do not apply.
    const bool warnedAboutBreakpoints = settings().showUnsupportedBreakpointWarning();
    settings().showUnsupportedBreakpointWarning.setValue(false);
    const QScopeGuard restore([warnedAboutBreakpoints] {
        settings().showUnsupportedBreakpointWarning.setValue(warnedAboutBreakpoints);
    });

    const QList<QPointer<DebuggerEngine>> before = EngineManager::engines();
    QPointer<RunControl> runControl = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl->setKit(kit);
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setCppEngineType(NoEngineType);
    rp.setQmlDebugging(true);
    rp.setInferior(ProcessRunData{CommandLine{qml, {mainQml.nativePath()}}, mainQml.parentDir()});
    rp.setInferiorEnvironment(headlessEnvironment());
    rp.setStartMode(StartExternal);
    connect(runControl, &RunControl::stopped,
            &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);
    runControl->setRunRecipe(debuggerRecipe(runControl, rp));
    runControl->start();
    const QScopeGuard stop([runControl] {
        if (runControl && runControl->isRunning()) {
            runControl->initiateStop();
            QTestEventLoop::instance().enterLoop(30);
        }
    });

    QPointer<DebuggerEngine> engine;
    const bool running = QTest::qWaitFor([&engine, &before] {
        for (const QPointer<DebuggerEngine> &candidate : EngineManager::engines()) {
            if (candidate && !before.contains(candidate)
                && candidate->objectName() == "QmlEngine") {
                engine = candidate;
            }
        }
        return engine && engine->state() == InferiorRunOk;
    }, 60000);
    QVERIFY2(running, "the QML session never came up");
    const QmlImpl &impl = *static_cast<QmlImpl *>(
        static_cast<GenericDebuggerEngine *>(engine.data())->m_backend.get());
    const auto settled = [&impl] {
        return !impl.m_objectCreatedTimer->isActive()
               && impl.m_inspectorCallbackForQueryId.isEmpty();
    };

    std::optional<int> firstTick;
    QVERIFY2(QTest::qWaitFor([&] {
        return bool(firstTick = inspectedProperty(engine, "tickingOrphan", "tick"));
    }, 30000), "the parentless object never showed its properties");
    // Changes come in batches, the root's and the orphan's of one tick together.
    std::optional<int> ticks;
    QVERIFY2(QTest::qWaitFor([&] {
        ticks = inspectedProperty(engine, "root", "ticks");
        return ticks && *ticks >= *firstTick + 3;
    }, 10000), "the ticks of the root object never moved in Locals");
    const std::optional<int> tick = inspectedProperty(engine, "tickingOrphan", "tick");
    QVERIFY2(tick && *tick != *firstTick,
             "a change of the parentless object never reached Locals");

    // An object two levels down an expanded subtree must keep its watch while
    // the churning rebuilds the tree.
    QVERIFY2(QTest::qWaitFor([&] {
        return inspectedItem(engine, "holder", "inner")
               && inspectedProperty(engine, "nested", "tick");
    }, 30000), "the nested object never showed its properties");
    const int nestedId = inspectedItem(engine, "nested", "tick")->id;
    const quint32 nestedWatch = impl.m_objectWatches.value(nestedId);
    QVERIFY(nestedWatch);

    // Parentless objects live in an item of their own below their engine, not
    // at the top level.
    const WatchItem *inspectRoot = engine->watchHandler()->findItem("inspect");
    QVERIFY(inspectRoot);
    const auto named = [](const QString &name) {
        return [name](TreeItem *item) { return static_cast<WatchItem *>(item)->name == name; };
    };
    const WatchItem *orphan = inspectRoot->findAnyChild(named("tickingOrphan"));
    QVERIFY(orphan);
    QVERIFY(orphan->parent()->iname.endsWith(".[parentless]"));
    QVERIFY(orphan->parent()->parent()->parent() == inspectRoot);

    // A new child of an expanded object shows up with the next rebuild.
    QVERIFY2(QTest::qWaitFor(settled, 30000), "the rebuild never finished");
    WatchItem *spawning = inspectedItem(engine, "root", "spawning");
    QVERIFY(spawning);
    engine->assignValueInDebugger(spawning, "spawning", "true");
    QVERIFY2(QTest::qWaitFor([&] {
        const WatchItem *holder = inspectRoot->findAnyChild(named("holder"));
        return holder && holder->findAnyChild(named("lateChild"));
    }, 30000), "the child of the expanded object never showed up");

    // Each churn destroys an object whose child is watched as well. The watches
    // of the destroyed ones must go away. How many watches the live objects
    // need depends on how often the tree gets rebuilt, so follow the watches
    // of one churned object rather than the count.
    WatchItem *churning = nullptr;
    QVERIFY2(QTest::qWaitFor([&] {
        return bool(churning = inspectedItem(engine, "root", "churning"));
    }, 30000), "the root object never showed its properties again");
    engine->assignValueInDebugger(churning, "churning", "true");
    QSet<int> churnedWatches;
    QVERIFY2(QTest::qWaitFor([&] {
        const WatchItem *root = engine->watchHandler()->findItem("inspect");
        const WatchItem *churned = root ? root->findAnyChild([](TreeItem *item) {
            return static_cast<WatchItem *>(item)->name == "churnedOrphan";
        }) : nullptr;
        if (!churned || !impl.m_objectWatches.contains(churned->id))
            return false;
        churnedWatches.insert(churned->id);
        churned->forAllChildren([&](WatchItem *item) {
            if (impl.m_objectWatches.contains(item->id))
                churnedWatches.insert(item->id);
        });
        return true;
    }, 30000), "the churned object was never watched");
    std::optional<int> firstChurn;
    QVERIFY2(QTest::qWaitFor([&] {
        firstChurn = inspectedProperty(engine, "root", "churns");
        return firstChurn && *firstChurn > 0;
    }, 30000), "the churning never started");
    QVERIFY2(QTest::qWaitFor([&] {
        const std::optional<int> churn = inspectedProperty(engine, "root", "churns");
        return churn && *churn >= *firstChurn + 16;
    }, 30000), "the churn count stopped moving in Locals");
    for (const int id : std::as_const(churnedWatches)) {
        if (impl.m_objectWatches.contains(id))
            QFAIL(qPrintable(QString("the destroyed object %1 kept its watch").arg(id)));
    }
    QCOMPARE(impl.m_objectWatches.value(nestedId), nestedWatch);

    // The churning goes on, and the collapsed item of the parentless objects
    // must stay collapsed and empty while the new objects come.
    const WatchItem *ticking = inspectRoot->findAnyChild(named("tickingOrphan"));
    QVERIFY(ticking);
    const QString parentlessIName = ticking->parent()->iname;
    WatchModelBase *model = engine->watchHandler()->model();
    model->setData(model->indexForItem(ticking->parent()), false, LocalsExpandedRole);
    QVERIFY(!engine->watchHandler()->isExpandedIName(parentlessIName));
    // Changed values come unasked, without a request id.
    int rebuilds = 0;
    QObject guard;
    connect(&impl, &DebuggerEngineInterface::refreshDataReceived, &guard,
            [&rebuilds](quint64 requestId, RefreshKind kind) {
                if (kind == RefreshKind::InspectorTree && requestId != 0)
                    ++rebuilds;
            });
    QVERIFY2(QTest::qWaitFor([&rebuilds] { return rebuilds >= 2; }, 30000),
             "the tree was not rebuilt while the objects kept coming");
    QVERIFY2(!engine->watchHandler()->isExpandedIName(parentlessIName),
             "the collapsed item was expanded again");
    const WatchItem *parentless = engine->watchHandler()->findItem(parentlessIName);
    QVERIFY(parentless);
    QCOMPARE(parentless->childCount(), 0);
    engine->watchHandler()->fetchMore(parentlessIName);
    QVERIFY2(QTest::qWaitFor([&] {
        const WatchItem *parentless = engine->watchHandler()->findItem(parentlessIName);
        return parentless && parentless->findAnyChild(named("churnedOrphan"));
    }, 30000), "the new objects did not show up on expansion");
}

static const char s_manyDelegatesQml[] = R"QML(
import QtQuick
import QtQuick.Window

Window {
    id: root
    property bool ready: false
    Repeater {
        id: repeater
        model: %1
        Item { objectName: "delegate" }
    }
    Component.onCompleted: ready = true
}
)QML";

void DebuggerUnitTests::testInspectorDefersManyDelegates()
{
    Kit *kit = kitWithAQt();
    if (!kit)
        QSKIP("This test needs a kit with a Qt to run qml from.");
    const FilePath qml = QtSupport::QtKitAspect::qtVersion(kit)->qmlRuntimeFilePath();
    if (!qml.isExecutableFile())
        QSKIP("The Qt of the kit has no qml runtime.");
    if (!settings().showQmlObjectTree())
        QSKIP("The QML object tree is switched off.");

    const int delegateCount = 2000;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath mainQml = FilePath::fromString(dir.path()) / "Main.qml";
    QVERIFY(mainQml.writeFileContents(
        QString::fromLatin1(s_manyDelegatesQml).arg(delegateCount).toUtf8()));

    const bool warnedAboutBreakpoints = settings().showUnsupportedBreakpointWarning();
    settings().showUnsupportedBreakpointWarning.setValue(false);
    const QScopeGuard restore([warnedAboutBreakpoints] {
        settings().showUnsupportedBreakpointWarning.setValue(warnedAboutBreakpoints);
    });

    const QList<QPointer<DebuggerEngine>> before = EngineManager::engines();
    QPointer<RunControl> runControl = new RunControl(ProjectExplorer::Constants::DEBUG_RUN_MODE);
    runControl->setKit(kit);
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setCppEngineType(NoEngineType);
    rp.setQmlDebugging(true);
    rp.setInferior(ProcessRunData{CommandLine{qml, {mainQml.nativePath()}}, mainQml.parentDir()});
    rp.setInferiorEnvironment(headlessEnvironment());
    rp.setStartMode(StartExternal);
    connect(runControl, &RunControl::stopped,
            &QTestEventLoop::instance(), &QTestEventLoop::exitLoop);
    runControl->setRunRecipe(debuggerRecipe(runControl, rp));
    runControl->start();
    const QScopeGuard stop([runControl] {
        if (runControl && runControl->isRunning()) {
            runControl->initiateStop();
            QTestEventLoop::instance().enterLoop(30);
        }
    });

    QPointer<DebuggerEngine> engine;
    QVERIFY2(QTest::qWaitFor([&engine, &before] {
        for (const QPointer<DebuggerEngine> &candidate : EngineManager::engines()) {
            if (candidate && !before.contains(candidate)
                && candidate->objectName() == "QmlEngine") {
                engine = candidate;
            }
        }
        return engine && engine->state() == InferiorRunOk;
    }, 60000), "the QML session never came up");
    const QmlImpl &impl = *static_cast<QmlImpl *>(
        static_cast<GenericDebuggerEngine *>(engine.data())->m_backend.get());

    // The scene is complete once its root says so, and the inspector has
    // caught up once it neither rebuilds nor waits for any answers.
    QVERIFY2(QTest::qWaitFor([&] {
        const WatchItem *ready = inspectedItem(engine, "root", "ready");
        return ready && ready->value == "true";
    }, 120000), "the scene never got ready");
    const auto settled = [&impl] {
        return !impl.m_objectCreatedTimer->isActive()
               && impl.m_inspectorCallbackForQueryId.isEmpty();
    };
    QVERIFY2(QTest::qWaitFor(settled, 120000), "the inspector never settled");

    const WatchItem *inspectRoot = engine->watchHandler()->findItem("inspect");
    QVERIFY(inspectRoot);
    int shownDelegates = 0;
    inspectRoot->forAllChildren([&](WatchItem *item) {
        if (impl.m_knownDelegateIds.contains(item->id))
            ++shownDelegates;
    });
    QVERIFY2(shownDelegates < delegateCount / 10,
             qPrintable(QString("%1 delegates were fetched without being asked for")
                            .arg(shownDelegates)));
    QVERIFY2(impl.m_objectWatches.size() < delegateCount / 10,
             qPrintable(QString("%1 objects are watched").arg(impl.m_objectWatches.size())));

    // Collapsing while the answers are still on their way drops them, and the
    // next expansion has to fetch what is missing.
    WatchHandler *handler = engine->watchHandler();
    const QString otherIname = inspectRoot->childAt(0)->iname + ".[parentless]";
    expandParentlessObjects(engine);
    QVERIFY(handler->findItem(otherIname));
    WatchModelBase *model = handler->model();
    model->setData(model->indexForItem(handler->findItem(otherIname)), false, LocalsExpandedRole);
    QVERIFY2(QTest::qWaitFor(settled, 120000), "the answers never arrived");
    expandParentlessObjects(engine);
    int count = 0;
    const bool expanded = QTest::qWaitFor([&] {
        count = 0;
        if (const WatchItem *root = engine->watchHandler()->findItem("inspect")) {
            root->forAllChildren([&count](WatchItem *item) {
                if (item->parent()->iname.endsWith(".[parentless]"))
                    ++count;
            });
        }
        return count == delegateCount;
    }, 120000);
    QVERIFY2(expanded, qPrintable(QString("only %1 delegates showed up on expansion").arg(count)));
}

void DebuggerUnitTests::testCdbDisassemblyKeepsDecoratedNames()
{
    const QString instruction =
        "jmp     qword ptr "
        "[QtCore4!_imp_?fromUtf8_helper@QString@@CA?AV1@PEBDH@Z (000007f6`25444360)]";
    const QString output =
        QString("QtCore4!QTextStreamPrivate::putString+0x34:\n"
                "   10 00000000`6e5e7f64 48ff2534560000  %1\n").arg(instruction);

    const DisassemblerLines lines = parseCdbDisassembler(output);
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines.at(1).address, quint64(0x6e5e7f64));
    QCOMPARE(lines.at(1).rawData, QByteArray::fromHex("48ff2534560000"));
    QCOMPARE(lines.at(1).data, instruction);
}

QObject *createDebuggerTest()
{
    return new DebuggerUnitTests;
}

} // Debugger::Internal

#include "debuggertest.moc"

#endif // WITH_TESTS
