import qbs 1.0
import qbs.Environment
import qbs.File
import qbs.FileInfo

QtcPlugin {
    name: "Profiler"

    Properties {
        condition: project.qtprofilerWasm
        cpp.defines: base.concat(["QTPROFILER_WASM", "QTPROFILER_STANDALONE"])
    }

    Depends { name: "Qt"; submodules: ["widgets", "network"] }

    Depends { name: "CommonTraceFormat" }
    // Only the details rewriter parses QML, and it cannot resolve a source
    // file on WebAssembly (see the CMakeLists.txt).
    Depends {
        name: "QmlJS"
        condition: !project.qtprofilerWasm
    }
    Depends { name: "QmlDebug" }
    Depends { name: "Utils" }
    Depends { name: "Tracing"; required: false }
    Depends { name: "QtTaskTree" }
    Depends { name: "McpServerLib" }

    Depends { name: "Core" }
    // ProjectExplorer and QtSupport are only needed by the Qt Creator
    // integration, which a WebAssembly build leaves out (see CMakeLists.txt).
    Depends {
        name: "ProjectExplorer"
        condition: !project.qtprofilerWasm
    }
    Depends {
        name: "QtSupport"
        condition: !project.qtprofilerWasm
    }
    // TextEditor is only used for the text marks that annotate source in Qt
    // Creator's editors, which a WebAssembly build has none of.
    Depends {
        name: "TextEditor"
        condition: !project.qtprofilerWasm
    }

    condition: Tracing.present
    // The Windows sampler backend is compiled on every Windows toolchain, so
    // the libraries it needs are linked for all of them.
    Properties {
        condition: qbs.targetOS.contains("windows")
        cpp.dynamicLibraries: outer.concat(["advapi32", "dbghelp", "psapi"])
    }

    // canSampleOtherProcesses() asks the Security framework what entitlements
    // this process was granted (see macsampler.cpp).
    Properties {
        condition: qbs.targetOS.contains("macos")
        cpp.frameworks: ["Security"]
    }

    Group {
        name: "details rewriter"
        condition: !qbs.toolchain.contains("emscripten")
        files: ["qmlprofilerdetailsrewriter.cpp"]
    }

    Group {
        name: "details rewriter (WebAssembly)"
        condition: project.qtprofilerWasm
        files: ["qmlprofilerdetailsrewriter_wasm.cpp"]
    }

    Group {
        name: "Qt Creator integration"
        condition: !project.qtprofilerWasm
        files: [
            "mcpsupport.cpp", "mcpsupport.h",
            "profilerplugin.cpp",
            "qmlprofilertool.cpp", "qmlprofilertool.h",
            "perfprofilertool.cpp", "perfprofilertool.h",
            "profilermode.cpp", "profilermode.h",
            "profilersamplerruncontrol.cpp", "profilersamplerruncontrol.h",
            "profilerstarteditor.cpp", "profilerstarteditor.h",
            "qmlprofilerattachdialog.cpp", "qmlprofilerattachdialog.h",
            "qmlprofilerrunconfigurationaspect.cpp", "qmlprofilerrunconfigurationaspect.h",
            "qmlprofilerruncontrol.cpp", "qmlprofilerruncontrol.h",
            "perfloaddialog.cpp", "perfloaddialog.h",
            "perfprofilerruncontrol.cpp", "perfprofilerruncontrol.h",
            "perfrunconfigurationaspect.cpp", "perfrunconfigurationaspect.h",
            "perftracepointdialog.cpp", "perftracepointdialog.h",
        ]
    }

    // Only part of the build on Windows: the sources use Windows APIs without
    // Q_OS_WIN guards.
    Group {
        name: "Windows sampler"
        condition: qbs.targetOS.contains("windows")
        files: [
            "etwlauncher_win.cpp", "etwlauncher_win.h",
            "winsampler.cpp", "winsampler.h",
            "winsymbolicator.cpp", "winsymbolicator.h",
        ]
    }

    // Optional: enables unwinding dwarf-mode call graphs of perf recordings
    // (perfdwarfunwinder.cpp), via libdw's Dwfl_Thread_Callbacks API, and
    // resolving the functions inlined at an address (perfsymbolizer.cpp).
    // ELFUTILS_INSTALL_DIR points at an elfutils of its own.
    // libdw/libelf are dual-licensed LGPL-3.0-or-later / GPL-2.0-or-later;
    // the LGPL election is what makes linking them into this dual-licensed
    // plugin possible. No qt_attributions.json entry: that file covers
    // vendored third-party source shipped in this repo, not a
    // dynamically-linked system library. See CMakeLists.txt for the
    // equivalent CMake-side comment.
    Probe {
        id: elfutilsProbe
        property string installBase: Environment.getEnv("ELFUTILS_INSTALL_DIR")
        property string includeDir: installBase
            ? FileInfo.joinPaths(installBase, "include")
            : "/usr/include"
        property string libDir: installBase ? FileInfo.joinPaths(installBase, "lib") : ""
        property bool found
        configure: {
            found = File.exists(FileInfo.joinPaths(includeDir, "elfutils", "libdwfl.h"));
        }
    }

    property bool withLibdw: elfutilsProbe.found

    cpp.includePaths: withLibdw
        ? base.concat([elfutilsProbe.includeDir,
                       FileInfo.joinPaths(elfutilsProbe.includeDir, "elfutils")])
        : base
    cpp.libraryPaths: withLibdw && elfutilsProbe.libDir
        ? base.concat([elfutilsProbe.libDir])
        : base
    cpp.dynamicLibraries: withLibdw
        ? base.concat(qbs.targetOS.contains("windows") ? ["dw", "elf", "eu_compat"] : ["dw", "elf"])
        : base
    // An installation brings its own elfutils, in lib/elfutils (see
    // scripts/deploy.py), for systems that have none.
    cpp.rpaths: withLibdw ? base.concat(["$ORIGIN/../../elfutils"]) : base
    cpp.defines: {
        var defines = base;
        if (withLibdw)
            defines = defines.concat(["WITH_LIBDW"]);
        if (qtc.withPluginTests) {
            defines = defines.concat(['QT_TESTCASE_BUILDDIR="'
                + FileInfo.joinPaths(project.buildDirectory, "src/plugins/profiler") + '"']);
        }
        return defines;
    }

    Group {
        name: "DwarfUnwinder"
        condition: withLibdw
        files: ["perfdwarfunwinder.cpp", "perfdwarfunwinder.h", "perfelfutils.h"]
    }

    Group {
        name: "General"
        files: [
            "ctfloader.cpp", "ctfloader.h",
            "callstacklanemodel.cpp", "callstacklanemodel.h",
            "callstacksampler.cpp", "callstacksampler.h",
            "calltreemodel.cpp", "calltreemodel.h",
            "combinedsampler.cpp", "combinedsampler.h",
            "combinedtraceloader.cpp", "combinedtraceloader.h",
            "calltreeview.cpp", "calltreeview.h",
            "cpuflamegraphroles.h",
            "cpuflamegraphview.cpp", "cpuflamegraphview.h",
            "cpuusagemodel.cpp", "cpuusagemodel.h",
            "macsampler.cpp", "macsampler.h",
            "processpickerdialog.cpp", "processpickerdialog.h",
            "qmlprofilersampler.cpp", "qmlprofilersampler.h",
            "qttracesampler.cpp", "qttracesampler.h",
            "samplemerge.cpp", "samplemerge.h",
            "sampler.cpp", "sampler.h",
            "samplerrecipe.cpp", "samplerrecipe.h",
            "samplertracebackend.cpp", "samplertracebackend.h",
            "samplerviewmanager.cpp", "samplerviewmanager.h",
            "sampletrace.cpp", "sampletrace.h",
            "symbolicator.cpp", "symbolicator.h",
            "ctfplainviewmanager.cpp", "ctfplainviewmanager.h",
            "ctfstatisticsmodel.cpp", "ctfstatisticsmodel.h",
            "ctftracebackend.cpp", "ctftracebackend.h",
            "ctfstatisticsview.cpp", "ctfstatisticsview.h",
            "ctftimelinemodel.cpp", "ctftimelinemodel.h",
            "ctftracemanager.cpp", "ctftracemanager.h",
            "ctfvisualizerconstants.h",
            "ctfvisualizertool.cpp", "ctfvisualizertool.h",
            "debugmessagesmodel.cpp", "debugmessagesmodel.h",
            "flamegraphmodel.cpp", "flamegraphmodel.h",
            "flamegraphview.cpp", "flamegraphview.h",
            "inputeventsmodel.cpp", "inputeventsmodel.h",
            "memoryusagemodel.cpp", "memoryusagemodel.h",
            "pixmapcachemodel.cpp", "pixmapcachemodel.h",
            "qmlnote.cpp", "qmlnote.h",
            "profilerrecorder.cpp", "profilerrecorder.h",
            "profilertracebackend.cpp", "profilertracebackend.h",
            "profilertracedocument.cpp", "profilertracedocument.h",
            "profilertraceeditor.cpp", "profilertraceeditor.h",
            "profilertr.h",
            "profilerusage.cpp", "profilerusage.h",
            "profiler_global.h",
            "recordingpage.cpp", "recordingpage.h",
            "traceformat.cpp", "traceformat.h",
            "welcomepage.cpp", "welcomepage.h",
            "qmlprofileranimationsmodel.h", "qmlprofileranimationsmodel.cpp",
            "qmlprofilerclientmanager.cpp", "qmlprofilerclientmanager.h",
            "qmlprofilerconstants.h",
            "qmlprofilerdashboardstats.cpp", "qmlprofilerdashboardstats.h",
            "qmlprofilerdashboardview.cpp", "qmlprofilerdashboardview.h",
            "qmlprofilerdetailsrewriter.h",
            "qmlprofilerfindings.cpp", "qmlprofilerfindings.h",
            "qmlprofilerfindingsmodel.cpp", "qmlprofilerfindingsmodel.h",
            "qmlprofilerfindingsview.cpp", "qmlprofilerfindingsview.h",
            "qmlprofilereventsview.h",
            "qmlprofilermodelmanager.cpp", "qmlprofilermodelmanager.h",
            "qmlprofilernotesmodel.cpp", "qmlprofilernotesmodel.h",
            "qmlprofilerplainviewmanager.cpp", "qmlprofilerplainviewmanager.h",
            "qmlprofilerrangemodel.cpp", "qmlprofilerrangemodel.h",
            "qmlprofilersettings.cpp", "qmlprofilersettings.h",
            "qmlprofilerstatemanager.cpp", "qmlprofilerstatemanager.h",
            "qmlprofilerstatewidget.cpp", "qmlprofilerstatewidget.h",
            "qmlprofilerstatisticsmodel.cpp", "qmlprofilerstatisticsmodel.h",
            "qmlprofilerstatisticsview.cpp", "qmlprofilerstatisticsview.h",
            "qmlprofilertimelinemodel.cpp", "qmlprofilertimelinemodel.h",
            "qmlprofilertracebackend.cpp", "qmlprofilertracebackend.h",
            "qmlprofilertracefile.cpp", "qmlprofilertracefile.h",
            "qmlprofilertracesummary.cpp", "qmlprofilertracesummary.h",
            "qmlprofilertraceview.cpp", "qmlprofilertraceview.h",
            "qmlrecordingtimeline.h",
            "quick3dmodel.cpp", "quick3dmodel.h",
            "quick3dframeview.cpp", "quick3dframeview.h",
            "quick3dframemodel.cpp", "quick3dframemodel.h",
            "scenegraphtimelinemodel.cpp", "scenegraphtimelinemodel.h",
        ]
    }

    // Formerly the separate PerfProfiler plugin, folded in. See
    // design-docs/native-mixed-profiler-design.md.
    Group {
        name: "Perf"
        files: [
            "dwarflinetable.cpp", "dwarflinetable.h",
            "perfconfigeventsmodel.cpp", "perfconfigeventsmodel.h",
            "perfdatareader.cpp", "perfdatareader.h",
            "perfevent.h",
            "perfeventtype.h",
            "perfnativemixed.cpp", "perfnativemixed.h",
            "perfprofilerconstants.h",
            "perfprofilerflamegraphmodel.cpp", "perfprofilerflamegraphmodel.h",
            "perfprofilertracebackend.cpp", "perfprofilertracebackend.h",
            "perfprofilerstatisticsmodel.cpp", "perfprofilerstatisticsmodel.h",
            "perfprofilerstatisticsview.cpp", "perfprofilerstatisticsview.h",
            "perfprofilertracefile.cpp", "perfprofilertracefile.h",
            "perfprofilertracemanager.cpp", "perfprofilertracemanager.h",
            "perfconversion.cpp", "perfconversion.h",
            "perfdataparser.cpp", "perfdataparser.h",
            "perfrecordreader.cpp", "perfrecordreader.h",
            "perfregisters.h",
            "perfsymbolizer.cpp", "perfsymbolizer.h",
            "perftraceconverter.cpp", "perftraceconverter.h",
            "perftracepointformats.cpp", "perftracepointformats.h",
            "perfresourcecounter.h",
            "perfsampler.cpp", "perfsampler.h",
            "perfsettings.cpp", "perfsettings.h",
            "perftimelinemodel.cpp", "perftimelinemodel.h",
            "perftimelinemodelmanager.cpp", "perftimelinemodelmanager.h",
        ]
    }

    Group {
        name: "Perf profiler runtime resources"
        Qt.core.resourcePrefix: "/perfprofiler"
        files: "tracepoints.sh"
        fileTags: "qt.core.resource_data"
    }

    Group {
        name: "images"
        prefix: "images/"
        files: [
            "mode_profiler_mask.png",
            "mode_profiler_mask@2x.png",
        ]
        fileTags: "qt.core.resource_data"
    }

    QtcTestResources {
        name: "QML profiler test data"
        prefix: "tests/"
        Qt.core.resourcePrefix: "/qmlprofiler"
        files: "Test.qml"
    }

    QtcTestResources {
        name: "QML profiler test source and data"
        condition: qtc.withPluginTests
        prefix: "tests/"
        Qt.core.resourcePrefix: "/qmlprofiler"
        files: "qmlprofilerdetailsrewriter_test.cpp"
        fileTags: base.concat("cpp")
    }

    QtcTestResources {
        name: "perf profiler test data"
        Qt.core.resourcePrefix: "/perfprofiler"
        files: "tests/probe.file.ptr"
    }

    QtcTestFiles {
        name: "Perf sampler tests"
        condition: qtc.withPluginTests && qbs.targetOS.contains("linux")
        prefix: "tests/"
        files: ["perfsampler_test.cpp", "perfsampler_test.h"]
    }

    QtcTestFiles {
        prefix: "tests/"
        files: [
            "dwarflinetable_test.cpp", "dwarflinetable_test.h",
            "perfnativemixed_test.cpp", "perfnativemixed_test.h",
            "perfprofilertracefile_test.cpp", "perfprofilertracefile_test.h",
            "perfdataparser_test.cpp", "perfdataparser_test.h",
            "perftraceconverter_test.cpp", "perftraceconverter_test.h",
            "perfrecordreader_test.cpp", "perfrecordreader_test.h",
            "perfsamplersettings_test.cpp", "perfsamplersettings_test.h",
            "perfresourcecounter_test.cpp", "perfresourcecounter_test.h",

            "calltreeview_test.cpp", "calltreeview_test.h",
            "cpuflamegraphview_test.cpp", "cpuflamegraphview_test.h",
            "ctfloader_test.cpp", "ctfloader_test.h",
            "ctftimelinemodel_test.cpp", "ctftimelinemodel_test.h",
            "debugmessagesmodel_test.cpp", "debugmessagesmodel_test.h",
            "fakedebugserver.cpp", "fakedebugserver.h",
            "flamegraphmodel_test.cpp", "flamegraphmodel_test.h",
            "flamegraphview_test.cpp", "flamegraphview_test.h",
            "inputeventsmodel_test.cpp", "inputeventsmodel_test.h",
            "localqmlprofilerrunner_test.cpp", "localqmlprofilerrunner_test.h",
            "mcpsupport_test.cpp", "mcpsupport_test.h",
            "memoryusagemodel_test.cpp", "memoryusagemodel_test.h",
            "pixmapcachemodel_test.cpp", "pixmapcachemodel_test.h",
            "profilerrecorder_test.cpp", "profilerrecorder_test.h",
            "profilertracedocument_test.cpp", "profilertracedocument_test.h",
            "qmlnote_test.cpp", "qmlnote_test.h",
            "qmlprofileranimationsmodel_test.cpp", "qmlprofileranimationsmodel_test.h",
            "qmlprofilerattachdialog_test.cpp", "qmlprofilerattachdialog_test.h",
            "qmlprofilerclientmanager_test.cpp", "qmlprofilerclientmanager_test.h",
            "qmlprofilerdashboard_test.cpp", "qmlprofilerdashboard_test.h",
            "qmlprofilerdashboardstats_test.cpp", "qmlprofilerdashboardstats_test.h",
            "qmlprofilerdetailsrewriter_test.h",
            "qmlprofilerfindingsmodel_test.cpp", "qmlprofilerfindingsmodel_test.h",
            "qmlprofilernotesmodel_test.cpp", "qmlprofilernotesmodel_test.h",
            "qmlprofilerrangemodel_test.cpp", "qmlprofilerrangemodel_test.h",
            "qmlprofilersampler_test.cpp", "qmlprofilersampler_test.h",
            "qmlprofilerstatisticsmodel_test.cpp", "qmlprofilerstatisticsmodel_test.h",
            "qmlprofilertool_test.cpp", "qmlprofilertool_test.h",
            "qmlprofilertracefile_test.cpp", "qmlprofilertracefile_test.h",
            "qmlprofilertracesummary_test.cpp", "qmlprofilertracesummary_test.h",
            "qmlprofilertraceview_test.cpp", "qmlprofilertraceview_test.h",
            "quick3dframemodel_test.cpp", "quick3dframemodel_test.h",
            "quick3dmodel_test.cpp", "quick3dmodel_test.h",
            "qttracesampler_test.cpp", "qttracesampler_test.h",
            "samplerlaunchtarget_test.cpp", "samplerlaunchtarget_test.h",
            "samplerviewmanager_test.cpp", "samplerviewmanager_test.h",
            "scenegraphtimelinemodel_test.cpp", "scenegraphtimelinemodel_test.h",
        ]
    }
}
