// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/commandline.h>
#include <utils/filepath.h>

#include <QtTaskTree/qbarriertask.h>

#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace ProjectExplorer {
class BuildConfiguration;
class RunControl;
} // namespace ProjectExplorer
namespace Utils { class CommandLine; class Process; }

namespace HarmonyOs::Internal {

// The application bundle name from the generated project's AppScope/app.json5.
QString bundleName(const Utils::FilePath &buildDir, const QString &buildKey);

// Where harmonydeployqt generates the HAP project, which is beside the application target.
Utils::FilePath generatedProjectDir(const Utils::FilePath &buildDir, const QString &buildKey);

// What harmonydeployqt was told, beside the application target. Empty before the first
// build.
Utils::FilePath deploymentSettings(const Utils::FilePath &buildDir, const QString &buildKey);

// The library the build produced, as harmonydeployqt was told about it. Empty when the
// deployment settings are not there yet.
Utils::FilePath applicationLibrary(const Utils::FilePath &buildDir, const QString &buildKey);

bool isPlainExecutable(const Utils::FilePath &library, const Utils::FilePath &target);
QString thisDeviceDeploymentName();
QString selectThisDeviceDeployment();
Utils::Result<> checkApplicationLibrary(const Utils::FilePath &library);
std::optional<Utils::Result<Utils::FilePath>> installedApplicationLibrary(
    ProjectExplorer::RunControl *runControl);

// Where the libraries the application links against are, as harmonydeployqt was told.
Utils::FilePaths libraryDirectories(const Utils::FilePath &deploymentSettings);
// Those and where the project's own libraries are, which a package of the application takes.
Utils::FilePaths packagedLibraryDirectories(const Utils::FilePath &deploymentSettings);

// The file a DT_NEEDED entry names, in the directories above. A versioned name falls back
// to the unversioned one, which is what the libraries built for the platform carry.
Utils::FilePath findLibrary(const QString &name, const Utils::FilePaths &directories);

// One file of a Qt that is handed over, under the name the runner keeps it as: a file name
// for a library, and "<category>/<file>" for a plugin, which is how a plugin stays
// recognizable as one on the far side.
class QtLibrary
{
public:
    QString name;
    Utils::FilePath file;
};

// What the application needs beside itself, and the name the runner caches that set under.
// An installed package carries the Qt it was built with and nothing else, so an application
// built against another one - which is every application a Qt Creator on the device builds,
// because the Qt it installs lands in its own storage - has to be given it.
class QtLibraries
{
public:
    QString tag;
    QList<QtLibrary> files;
};

// The plugins a handed-over Qt cannot leave behind. Qt reaches a plugin by dlopening it,
// which the platform refuses for a file an application wrote, so the ones an application
// cannot start without travel with the libraries and are registered by hand instead of
// being found. The platform plugin is that, and for now it is all of it.
Utils::FilePaths qtPlugins(const Utils::FilePath &deploymentSettings);

Utils::FilePath platformPlugin(const Utils::FilePath &deploymentSettings);

Utils::FilePaths qmlPlugins(const Utils::FilePath &deploymentSettings);

class QmlModule
{
public:
    Utils::FilePath directory;
    QString relativePath;
    Utils::FilePath plugin;
};

Utils::Result<QList<QmlModule>> qmlModules(const Utils::FilePath &deploymentSettings);

// The transitive DT_NEEDED closure of the application and of the plugins, as far as the
// directories can answer it. What they cannot is the device's own business, exactly as in
// packaging. The tag covers what the files are as well as which, so a Qt that was rebuilt
// is a different one.
QtLibraries qtLibraries(const Utils::FilePath &library, const Utils::FilePaths &directories,
                        const Utils::FilePaths &plugins = {});

// The files of the Qt that the runner's cache for it lacks, going by a listing of that cache
// as "<size> <path>" lines. A file of another size is what a lost transfer leaves behind.
QList<QtLibrary> missingLibraries(const QtLibraries &qt, const QString &listing);

// What a project needs in its package beyond what harmonydeployqt stages, written by the
// project's own build into "<target>-harmonyos-extras.json".
class HarmonyOsExtras
{
public:
    Utils::FilePaths resourceDirectories;
    Utils::FilePaths nativePackageFiles;
    QStringList launchArguments;
    // Schemes of the implicit wants the package answers.
    QStringList launchSchemes;
    // Whether the native package is to carry a toolchain for building on the device,
    // which only Qt Creator's own package has a use for.
    bool deviceToolchain = false;
};

HarmonyOsExtras harmonyOsExtras(const Utils::FilePath &buildDir, const QString &buildKey);

// Where the runner holds an application for a debugger, as it reported it: the libraries it
// mapped itself, which the debugger cannot find by itself, each with its slide, whether the
// debugger released the application, whether the application ended, and whether an installed
// one was started and not ended by its run.
class RunnerHold
{
public:
    qint64 pid = 0;
    QList<std::pair<Utils::FilePath, QString>> slides;
    bool released = false;
    bool ended = false;
    bool leftToEnd = false;
};

// A run through the runner that holds the application until a debugger has it, and
// advances the barrier once it does.
class RunnerDebugging
{
public:
    QtTaskTree::Storage<RunnerHold> hold;
    QtTaskTree::QStoredBarrier held;
};

QtTaskTree::Group deviceRunRecipe(ProjectExplorer::RunControl *runControl,
                                  const std::optional<RunnerDebugging> &debugging = {});

// Makes the hdc command line for the run device.
using HdcCommand = std::function<Utils::CommandLine(const QStringList &)>;

// Ends the application on the device, if it runs.
QtTaskTree::Group forceStopTask(const HdcCommand &command, const QString &bundle);
// Asks the device for the application's pid and hands what "pidof" printed to onOutput, which
// decides the result.
QtTaskTree::ExecutableItem pidOfProcessTask(
    const HdcCommand &command,
    const QString &bundle,
    const std::function<bool(const QString &output)> &onOutput);
// Asks the device for the application's pid and hands it to onPid, which decides the result.
// The pid is empty when the application has no process, and when hdc failed, which it
// reports on stdout as well.
QtTaskTree::ExecutableItem pidOfTask(
    const HdcCommand &command,
    const QString &bundle,
    const std::function<bool(const QString &pid)> &onPid);
enum class ApplicationState { Running, Ended, Unknown };
// What "pidof" printed tells about the process with the given pid.
ApplicationState applicationState(const QString &pidofOutput, const QString &pid);
// Follows the "pidof" answers for a process until it is gone or the device stops answering.
class ApplicationPoll
{
public:
    // Whether the polling is done after this answer.
    bool takeAnswer(const QString &pidofOutput, const QString &pid);

    int unanswered = 0;
    bool seenRunning = false;
    bool deviceLost = false;
};

// Ends once the process with the given pid is gone. Ends with an error, and says so, when the
// device no longer answers. Calls onRunning when it first sees the process.
QtTaskTree::ExecutableItem untilApplicationGone(
    ProjectExplorer::RunControl *runControl,
    const HdcCommand &command,
    const QString &bundle,
    const QtTaskTree::Storage<QString> &pid,
    const std::function<void()> &onRunning = {});
void reportApplicationEnded(ProjectExplorer::RunControl *runControl, const QString &bundle);

enum class InstalledRun { Plain, Debugged };

// A run of the package installed on this device. A debugged run leaves reporting the start
// to the debugger, and a paused application cannot answer a stop in time.
QtTaskTree::Group installedRunRecipe(ProjectExplorer::RunControl *runControl,
                                     InstalledRun run = InstalledRun::Plain,
                                     const std::function<void(bool)> &setLeftToEnd = {});
QtTaskTree::ExecutableItem endInstalledApplicationTask(
    ProjectExplorer::RunControl *runControl, const QtTaskTree::Storage<QString> &bundle);

// The device does not execute what it built, so a plain executable runs in qtchost.
Utils::Result<> checkQtcHostAvailable();
Utils::CommandLine hostedCommandLine(const Utils::CommandLine &inferior, int gatePort);
void setupHostedProcess(
    Utils::Process &process, ProjectExplorer::RunControl *runControl, int gatePort);

void setupHarmonyOsRunSupport();

#ifdef WITH_TESTS
QObject *createHarmonyOsInstalledRunTest();
#endif

} // namespace HarmonyOs::Internal
