// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "ctfvisualizertool.h"
#include "mcpsupport.h"
#include "profilermode.h"
#include "profilersamplerruncontrol.h"
#include "profilerstarteditor.h"
#include "profilertraceeditor.h"
#include "profilerusage.h"
#include "qmlprofilerrunconfigurationaspect.h"
#include "qmlprofilerruncontrol.h"
#include "qmlprofilertool.h"

#include "perfprofilerruncontrol.h"
#include "perfprofilertool.h"
#include "perfrunconfigurationaspect.h"

#ifdef WITH_TESTS

#include "tests/dwarflinetable_test.h"
#include "tests/perfnativemixed_test.h"
#include "tests/perfdataparser_test.h"
#include "tests/perftraceconverter_test.h"
#include "tests/perfrecordreader_test.h"
#include "tests/perfresourcecounter_test.h"
#include "tests/perfsampler_test.h"
#include "tests/perfsamplersettings_test.h"

#include "tests/calltreeview_test.h"
#include "tests/cpuflamegraphview_test.h"
#include "tests/ctfloader_test.h"
#include "tests/ctftimelinemodel_test.h"
#include "tests/debugmessagesmodel_test.h"
#include "tests/flamegraphmodel_test.h"
#include "tests/flamegraphview_test.h"
#include "tests/inputeventsmodel_test.h"
#include "tests/localqmlprofilerrunner_test.h"
#include "tests/mcpsupport_test.h"
#include "tests/memoryusagemodel_test.h"
#include "tests/pixmapcachemodel_test.h"
#include "tests/profilerrecorder_test.h"
#include "tests/profilertracedocument_test.h"
#include "tests/qmlnote_test.h"
#include "tests/qmlprofileranimationsmodel_test.h"
#include "tests/qmlprofilerattachdialog_test.h"
#include "tests/qmlprofilerclientmanager_test.h"
#include "tests/qmlprofilerdashboard_test.h"
#include "tests/qmlprofilerdashboardstats_test.h"
#include "tests/qmlprofilerdetailsrewriter_test.h"
#include "tests/qmlprofilerfindingsmodel_test.h"
#include "tests/qmlprofilernotesmodel_test.h"
#include "tests/qmlprofilerrangemodel_test.h"
#include "tests/qmlprofilersampler_test.h"
#include "tests/qmlprofilerstatisticsmodel_test.h"
#include "tests/qmlprofilertool_test.h"
#include "tests/qmlprofilertracefile_test.h"
#include "tests/qmlprofilertracesummary_test.h"
#include "tests/qmlprofilertraceview_test.h"
#include "tests/quick3dframemodel_test.h"
#include "tests/quick3dmodel_test.h"
#include "tests/qttracesampler_test.h"
#include "tests/samplerlaunchtarget_test.h"
#include "tests/samplerviewmanager_test.h"
#include "tests/scenegraphtimelinemodel_test.h"

#endif // WITH_TESTS

#include <extensionsystem/iplugin.h>
#include <extensionsystem/pluginmanager.h>

using namespace ProjectExplorer;
using namespace Profiler::Internal;

namespace Profiler::Internal {

class ProfilerPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "Profiler.json")

    void initialize() final
    {
        // Must exist before the tools construct their perspectives.
        setupProfilerMode();
        setupProfilerTraceEditors();
        setupProfilerStartEditor();

        Profiler::Internal::setupCtfVisualizerTool();
        setupQmlProfilerTool();
        setupQmlProfilerRunning();
        setupProfilerSamplerRunning();

        registerMcpTools();

        // Lets Qt Creator's telemetry plugin find the usage events by name.
        ExtensionSystem::PluginManager::addObject(ProfilerUsage::instance());

        setupPerfProfilerTool();
        setupPerfProfilerRunWorker();

#ifdef WITH_TESTS
        addTest<CtfLoaderTest>();
        addTest<CtfTimelineModelTest>();
        addTest<DebugMessagesModelTest>();
        addTest<FlameGraphModelTest>();
        addTest<FlameGraphViewTest>();
        addTest<CallTreeViewTest>();
        addTest<CpuFlameGraphViewTest>();
        addTest<InputEventsModelTest>();
        addTest<LocalQmlProfilerRunnerTest>();
        addTest<ProfilerMcpSupportTest>();
        addTest<MemoryUsageModelTest>();
        addTest<PixmapCacheModelTest>();
        addTest<ProfilerRecorderTest>();
        addTest<ProfilerTraceDocumentTest>();
        addTest<QmlNoteTest>();
        addTest<QmlProfilerAnimationsModelTest>();
        addTest<QmlProfilerAttachDialogTest>();
        addTest<QmlProfilerClientManagerTest>();
        addTest<QmlProfilerDashboardTest>();
        addTest<QmlProfilerDashboardStatsTest>();
        addTest<QmlProfilerDetailsRewriterTest>();
        addTest<QmlProfilerFindingsModelTest>();
        addTest<QmlProfilerNotesModelTest>();
        addTest<QmlProfilerRangeModelTest>();
        addTest<QmlProfilerSamplerTest>();
        addTest<QmlProfilerStatisticsModelTest>();
        addTest<QmlProfilerToolTest>();
        addTest<QmlProfilerTraceFileTest>();
        addTest<QmlProfilerTraceSummaryTest>();
        addTest<QmlProfilerTraceViewTest>();
        addTest<Quick3DFrameModelTest>();
        addTest<Quick3DModelTest>();
        addTest<QtTraceSamplerTest>();
        addTestCreator(createSamplerLaunchTargetTest);
        addTest<SamplerViewManagerTest>();
        addTest<SceneGraphTimelineModelTest>();

        addTestCreator(createPerfNativeMixedTest);
        addTestCreator(createPerfDataParserTest);
        addTestCreator(createPerfTraceConverterTest);
        addTestCreator(createPerfRecordReaderTest);
        addTestCreator(createDwarfLineTableTest);
#ifdef Q_OS_LINUX
        addTestCreator(createPerfSamplerTest);
#endif
        addTestCreator(createPerfSamplerSettingsTest);
        addTestCreator(createPerfResourceCounterTest);
#endif
    }

    void extensionsInitialized() final
    {
        RunConfiguration::registerAspect<QmlProfilerRunConfigurationAspect>();
        RunConfiguration::registerAspect<PerfRunConfigurationAspect>();
    }

    ShutdownFlag aboutToShutdown() final
    {
        ExtensionSystem::PluginManager::removeObject(ProfilerUsage::instance());
        destroyPerfProfilerTool();
        destroyProfilerStartEditor();
        destroyProfilerTraceEditors();
        destroyProfilerMode();
        return SynchronousShutdown;
    }
};

} // namespace Profiler::Internal

#include "profilerplugin.moc"
