// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "valgrindutils.h"

#include "valgrindprocess.h"
#include "valgrindsettings.h"
#include "valgrindtr.h"

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/projectexplorericons.h>
#include <projectexplorer/runconfigurationaspects.h>
#include <projectexplorer/runcontrol.h>

#include <utils/checkablemessagebox.h>
#include <utils/processinterface.h>

#include <QMessageBox>

using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace Valgrind::Internal {

static QString selfModifyingCodeDetectionToString(ValgrindSettings::SelfModifyingCodeDetection detection)
{
    switch (detection) {
    case ValgrindSettings::DetectSmcNo:                return "none";
    case ValgrindSettings::DetectSmcEverywhere:        return "all";
    case ValgrindSettings::DetectSmcEverywhereButFile: return "all-non-file";
    case ValgrindSettings::DetectSmcStackOnly:         return "stack";
    }
    return {};
}

void loadValgrindSettings(ValgrindSettings &settings, const RunControl *runControl)
{
    Store map = runControl->settingsData(ANALYZER_VALGRIND_SETTINGS);
    if (map.isEmpty()) // Started without a run configuration.
        globalSettings().toMap(map);
    settings.fromMap(map);
}

ExecutableItem initValgrindRecipe(const Storage<ValgrindSettings> &storage, RunControl *runControl)
{
    const auto onSetup = [storage, runControl] {
        loadValgrindSettings(*storage, runControl);
        if (storage->valgrindExecutable().searchInPath().isExecutableFile()) {
            runControl->reportStarted();
            return DoneResult::Success;
        }
        runControl->postMessage(Tr::tr("Valgrind executable \"%1\" not found or not executable.\n"
            "Check settings or ensure Valgrind is installed and available in PATH.")
            .arg(storage->valgrindExecutable().toUserOutput()), ErrorMessageFormat);
        return DoneResult::Error;
    };
    return QSyncTask(onSetup);
}

ProcessRunData debuggeeRunData(const ProcessRunData &runnable, const ValgrindSettings &settings)
{
    ProcessRunData debuggee = runnable;
    if (!settings.downloadDebugInfo()) {
        // A local process starts with the system environment if env is empty.
        // Setting the variable alone would remove all others then.
        if (!debuggee.environment.hasChanges() && debuggee.command.executable().isLocal())
            debuggee.environment = Utils::Environment::systemEnvironment();
        // An empty value also overrides what a remote device sets at login.
        debuggee.environment.set("DEBUGINFOD_URLS", {});
    }
    return debuggee;
}

void setupValgrindProcess(ValgrindProcess *process, RunControl *runControl,
                          const CommandLine &valgrindCommand, const ValgrindSettings &settings)
{
    runControl->setIcon(ProjectExplorer::Icons::ANALYZER_START_SMALL_TOOLBAR);

    QObject::connect(process, &ValgrindProcess::appendMessage, runControl,
                     [runControl](const QString &msg, OutputFormat format) {
        runControl->postMessage(msg, format);
    });
    QObject::connect(process, &ValgrindProcess::processErrorReceived, runControl,
                     [runControl](const QString &errorString, ProcessResult result) {
        runControl->postMessage(errorString, ErrorMessageFormat);
        if (result != ProcessResult::Canceled)
            runControl->showOutputPane();
    });
    QObject::connect(runControl, &RunControl::canceled, process, &ValgrindProcess::stop);
    process->setValgrindCommand(valgrindCommand);
    process->setDebuggee(debuggeeRunData(runControl->runnable(), settings));
    if (auto aspect = runControl->aspectData<TerminalAspect>())
        process->setUseTerminal(aspect->useTerminal);
}

CommandLine defaultValgrindCommand(RunControl *runControl, const ValgrindSettings &settings)
{
    FilePath valgrindExecutable = settings.valgrindExecutable();
    if (IDevice::ConstPtr dev = RunDeviceKitAspect::device(runControl->kit()))
        valgrindExecutable = dev->filePath(valgrindExecutable.path());

    CommandLine valgrindCommand{valgrindExecutable};
    valgrindCommand.addArgs(settings.valgrindArguments(), CommandLine::Raw);
    valgrindCommand.addArg("--smc-check=" + selfModifyingCodeDetectionToString(
                               settings.selfModifyingCodeDetection()));
    return valgrindCommand;
}

static bool buildTypeAccepted(QFlags<ToolMode> toolMode, BuildConfiguration::BuildType buildType)
{
    if (buildType == BuildConfiguration::Unknown)
        return true;
    if (buildType == BuildConfiguration::Debug && (toolMode & DebugMode))
        return true;
    if (buildType == BuildConfiguration::Release && (toolMode & ReleaseMode))
        return true;
    if (buildType == BuildConfiguration::Profile && (toolMode & ProfileMode))
        return true;
    return false;
}

static BuildConfiguration::BuildType startupBuildType()
{
    BuildConfiguration::BuildType buildType = BuildConfiguration::Unknown;
    if (RunConfiguration *runConfig = activeRunConfigForActiveProject()) {
        if (const BuildConfiguration *buildConfig = runConfig->buildConfiguration())
            buildType = buildConfig->buildType();
    }
    return buildType;
}

bool wantRunTool(ToolMode toolMode, const QString &toolName)
{
    BuildConfiguration::BuildType buildType = startupBuildType();
    if (!buildTypeAccepted(toolMode, buildType)) {
        QString currentMode;
        switch (buildType) {
            case BuildConfiguration::Debug:
                currentMode = msgBuildConfigurationDebug();
                break;
            case BuildConfiguration::Profile:
                currentMode = msgBuildConfigurationProfile();
                break;
            case BuildConfiguration::Release:
                currentMode = msgBuildConfigurationRelease();
                break;
            default:
                QTC_CHECK(false);
        }

        QString toolModeString;
        switch (toolMode) {
            case DebugMode:
                toolModeString = Tr::tr("The tool is designed to be used in Debug mode.");
                break;
            case ProfileMode:
                toolModeString = Tr::tr("The tool is designed to be used in Profile mode.");
                break;
            case ReleaseMode:
                toolModeString = Tr::tr("The tool is designed to be used in Release mode.");
                break;
            case SymbolsMode:
                toolModeString = Tr::tr(
                    "The tool is designed to be used with debug symbols (Debug or Profile mode).");
                break;
            case OptimizedMode:
                toolModeString = Tr::tr(
                    "The tool is designed to be used on optimized code (Profile or Release mode).");
                break;
            default:
                QTC_CHECK(false);
        }
        //: %1 = tool name, %2 = debug/release/profile
        const QString title = Tr::tr("Run %1 in %2 Mode?").arg(toolName, currentMode);
        const QString message = "<html><head/><body>"
                                + Tr::tr(
                                      "<p>You are trying "
                                      "to run the tool \"%1\" on an application in %2 mode. "
                                      "%3</p><p>"
                                      "Run-time characteristics differ significantly between "
                                      "optimized and non-optimized binaries. Analytical "
                                      "findings for one mode may or may not be relevant for "
                                      "the other.</p><p>"
                                      "Running tools that need debug symbols on binaries that "
                                      "don't provide any may lead to missing function names "
                                      "or otherwise insufficient output.</p><p>"
                                      "Do you want to continue and run the tool in %2 mode?</p>")
                                      .arg(toolName, currentMode, toolModeString)
                                + "</body></html>";
        if (Utils::CheckableMessageBox::question(title,
                                                 message,
                                                 Key("AnalyzerCorrectModeWarning"))
            != QMessageBox::Yes)
                return false;
    }

    return true;
}

} // Valgrind::Internal
