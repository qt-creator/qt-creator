// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "sampler.h"

#include "profilertr.h"
#include "samplerrecipe.h"

#include <utils/hostosinfo.h>
#include <utils/pathchooser.h>
#include <utils/qtcsettings.h>

using namespace QtTaskTree;
using namespace Utils;

namespace Profiler::Internal {

QString stoppedBeforeResumeMessage()
{
    return Tr::tr("Nothing was recorded: the recording was stopped before it was resumed.");
}

QString exitedBeforeResumeMessage()
{
    return Tr::tr("Nothing was recorded: the target exited before the recording was resumed.");
}

void Sampler::prepareLaunch(const std::shared_ptr<RecordingSession> &) const
{
    // Backends that must adjust the launch command before the process starts
    // override this; most attach after start and need nothing here.
}

void Sampler::completeRecording(const std::shared_ptr<RecordingSession> &) const
{
    // Backends whose capture produces the trace itself have nothing left to do
    // once the target is gone; one whose target writes the trace overrides this.
}

ExecutableItem Sampler::recordRecipe(const std::shared_ptr<RecordingSession> &session) const
{
    prepareLaunch(session);
    // The completion runs in the enclosing group's done handler, so it is
    // reached after the launch group has torn the target down, and whether or
    // not the recording succeeded.
    return Group {
        launchThenCapture(session, captureRecipe(session)),
        onGroupDone([this, session] {
            completeRecording(session);
            // A target that failed explains an empty recording better than the
            // backend can, so it is reported instead of the backend's account
            // of one -- but never instead of a trace that was recorded.
            if (session->targetError && (!session->result || !*session->result))
                session->result.emplace(ResultError(*session->targetError));
        }),
    };
}

LaunchTargetSettings &LaunchTargetSettings::instance()
{
    static LaunchTargetSettings settings;
    return settings;
}

LaunchTargetSettings::LaunchTargetSettings()
{
    setSettingsGroup("LaunchTarget");
    setAutoApply(true);

    executable.setSettingsKey("Executable");
    executable.setExpectedKind(PathChooserKind::Command);
    executable.setLabelText(Tr::tr("Executable:"));

    arguments.setSettingsKey("Arguments");
    arguments.setDisplayStyle(StringAspect::LineEditDisplay);
    arguments.setLabelText(Tr::tr("Arguments:"));

    workingDirectory.setSettingsKey("WorkingDirectory");
    workingDirectory.setExpectedKind(PathChooserKind::ExistingDirectory);
    workingDirectory.setLabelText(Tr::tr("Working directory:"));

    seededExecutable.setSettingsKey("SeededExecutable");
    seededArguments.setSettingsKey("SeededArguments");
    seededWorkingDirectory.setSettingsKey("SeededWorkingDirectory");
}

SamplerSettings::SamplerSettings()
    : executable(LaunchTargetSettings::instance().executable)
    , arguments(LaunchTargetSettings::instance().arguments)
    , workingDirectory(LaunchTargetSettings::instance().workingDirectory)
{
    setAutoApply(true);
}

std::shared_ptr<RecordingSession> SamplerSettings::createRunControlSession() const
{
    auto session = std::make_shared<RecordingSession>();
    fillOptions(*session);
    return session;
}

void SamplerSettings::setLaunchTarget(const CommandLine &command)
{
    LaunchTargetSettings::instance().setLaunchTarget(command);
}

void LaunchTargetSettings::setLaunchTarget(const CommandLine &command)
{
    setForThisRun(executable, command.executable());
    setForThisRun(arguments, command.arguments());
    // The working directory is deliberately left as it is: a command line names
    // no working directory, so there is nothing here that would be more right
    // than what the settings hold.
    // The fields now hold exactly what was put there, which is what the seeded
    // shadows record -- so a value the user goes on to type over this one still
    // reads as theirs (see ProfilerRecorder::seedLaunchTarget).
    setForThisRun(seededExecutable, command.executable());
    setForThisRun(seededArguments, command.arguments());
}

// Set twice, an aspect still goes back to what it held before the first time.
QVariant RunOverridableSettings::valueBeforeThisRun(const BaseAspect &aspect) const
{
    for (const RunValue &run : m_runValues) {
        if (run.aspect == &aspect)
            return run.persisted;
    }
    return aspect.variantValue();
}

void RunOverridableSettings::rememberThisRun(BaseAspect &aspect, const QVariant &persisted)
{
    for (RunValue &run : m_runValues) {
        if (run.aspect == &aspect) {
            run.set = aspect.variantValue();
            return;
        }
    }
    m_runValues.push_back({&aspect, persisted, aspect.variantValue()});
}

// What is read replaces whatever was set for this run.
void RunOverridableSettings::readSettings()
{
    AspectContainer::readSettings();
    m_runValues.clear();
}

void RunOverridableSettings::writeSettings() const
{
    AspectContainer::writeSettings();
    if (m_runValues.empty())
        return;
    // What was set for this run only is written as it was before, unless it has
    // been changed since, which makes the new value the user's.
    const SettingsGroupNester nester(settingsGroups());
    for (const RunValue &run : m_runValues) {
        if (run.aspect->variantValue() != run.set)
            continue;
        Utils::userSettings().setValueWithDefault(
            run.aspect->settingsKey(),
            run.aspect->toSettingsValue(run.persisted),
            run.aspect->toSettingsValue(run.aspect->defaultVariantValue()));
    }
}

void SamplerSettings::setTargetChosenElsewhere(bool chosen)
{
    if (m_targetChosenElsewhere == chosen)
        return;
    m_targetChosenElsewhere = chosen;
    updateTargetEnabled();
    emit targetSelectionChanged();
}

void SamplerSettings::setOptionsChosenElsewhere(bool chosen)
{
    if (m_optionsChosenElsewhere == chosen)
        return;
    m_optionsChosenElsewhere = chosen;
    updateOptionsEnabled();
    emit optionsSelectionChanged();
}

void SamplerSettings::fillOptions(RecordingSession &) const
{
    // Backends with options of their own -- a cadence, a feature set -- override
    // this; the rest read their settings when they build their recipe.
}

void SamplerSettings::updateTargetEnabled()
{
    const bool enabled = !m_targetChosenElsewhere;
    executable.setEnabled(enabled);
    arguments.setEnabled(enabled);
    workingDirectory.setEnabled(enabled);
}

void SamplerSettings::updateOptionsEnabled() {}

Result<> SamplerSettings::fillLaunch(RecordingSession &session) const
{
    const FilePath exe = executable();
    if (exe.isEmpty())
        return ResultError(Tr::tr("Set an executable to launch, or choose a different start mode."));
    session.launchCommand = CommandLine(exe,
                                        ProcessArgs::splitArgs(arguments(), HostOsInfo::hostOs()));
    session.launchWorkingDir = workingDirectory();
    return ResultOk;
}

} // namespace Profiler::Internal
