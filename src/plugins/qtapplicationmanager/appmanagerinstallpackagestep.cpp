// Copyright (C) 2019 Luxoft Sweden AB
// Copyright (C) 2018 Pelagicore AG
// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagerinstallpackagestep.h"

#include "appmanagerstringaspect.h"
#include "appmanagerconstants.h"
#include "appmanagertargetinformation.h"
#include "appmanagertr.h"
#include "appmanagerutilities.h"

#include <remote/abstractremotedeploystep.h>

#include <projectexplorer/buildstep.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/target.h>
#include <projectexplorer/runconfigurationaspects.h>

#include <utils/qtcprocess.h>

using namespace ProjectExplorer;
using namespace Utils;
using namespace QtTaskTree;

namespace AppManager::Internal {

#define SETTINGSPREFIX "ApplicationManagerPlugin.Deploy.InstallPackageStep."

const char ArgumentsDefault[] = "install-package --acknowledge";

class AppManagerInstallPackageStep final : public Remote::AbstractRemoteDeployStep
{
public:
    AppManagerInstallPackageStep(BuildStepList *bsl, Id id);

private:
    GroupItem deployRecipe() final;

private:
    FilePath resolvedPackageFile() const;

    AppManagerCustomizeAspect customizeStep{this};
    AppManagerControllerAspect controller{this};
    ProjectExplorer::ArgumentsAspect arguments{this};
    FilePathAspect packageFile{this};
};

AppManagerInstallPackageStep::AppManagerInstallPackageStep(BuildStepList *bsl, Id id)
    : AbstractRemoteDeployStep(bsl, id)
{
    setDisplayName(Tr::tr("Install Application Manager package"));

    arguments.setSettingsKey(SETTINGSPREFIX "Arguments");
    arguments.setResetter([] { return QLatin1String(ArgumentsDefault); });
    arguments.resetArguments();

    packageFile.setSettingsKey(SETTINGSPREFIX "FileName");
    packageFile.setLabelText(Tr::tr("Package file:"));
    packageFile.setEnabler(&customizeStep);

    setInternalInitializer([this]() -> Result<> {
        const Result<> possible = isDeploymentPossible();
        if (!possible)
            return possible;
        const IDeviceConstPtr device = RunDeviceKitAspect::device(kit());
        const Result<> result = checkInstallInput(
            resolvedPackageFile(),
            controller().isEmpty() ? FilePath::fromString(controller.defaultValue()) : controller(),
            bool(device));
        if (!result)
            emit addTask(DeploymentTask(Task::DisruptingError, result.error()));
        return result;
    });

    const auto updateAspects = [this]  {
        controller.setDefaultPathValue(getToolFilePath(Constants::APPMAN_CONTROLLER, kit(),
                                                       RunDeviceKitAspect::device(kit())));

        if (customizeStep.value())
            return;

        const TargetInformation targetInformation(buildConfiguration());

        IDeviceConstPtr device = RunDeviceKitAspect::device(kit());
        const FilePath path
            = device && device->type() == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE
                  ? targetInformation.packageFilePath
                  : targetInformation.runDirectory.pathAppended(
                        targetInformation.packageFilePath.fileName());
        packageFile.setValue(path);
        packageFile.setDefaultPathValue(path);

        setStepEnabled(!targetInformation.isBuiltin);
    };

    connect(buildConfiguration(), &BuildConfiguration::activeRunConfigurationChanged,
            this, updateAspects);
    connect(buildConfiguration(), &BuildConfiguration::activeDeployConfigurationChanged,
            this, updateAspects);
    connect(buildSystem(), &BuildSystem::parsingFinished, this, updateAspects);
    connect(buildConfiguration(), &BuildConfiguration::runConfigurationsUpdated,
            this, updateAspects);
    connect(project(), &Project::displayNameChanged, this, updateAspects);
    connect(&customizeStep, &BaseAspect::changed, this, updateAspects);
    connect(buildConfiguration(), &BuildConfiguration::kitChanged, this, updateAspects);
    connect(DeviceManager::instance(), &DeviceManager::deviceUpdated, this, updateAspects);
    updateAspects();
}

FilePath AppManagerInstallPackageStep::resolvedPackageFile() const
{
    return packageFile().isEmpty() ? FilePath::fromString(packageFile.defaultValue())
                                   : packageFile();
}

GroupItem AppManagerInstallPackageStep::deployRecipe()
{
    const FilePath controllerPath = controller().isEmpty()
        ? getToolFilePath(Constants::APPMAN_CONTROLLER, kit(), RunDeviceKitAspect::device(kit()))
        : onRunDevice(kit(), controller());
    const QString controllerArguments = arguments();
    CommandLine cmd(controllerPath);
    cmd.addArgs(controllerArguments, CommandLine::Raw);
    cmd.addArg(resolvedPackageFile().nativePath());

    const Storage<QString> stdErrStorage;

    const auto onCheck = [this, packageFile = resolvedPackageFile()] {
        const IDeviceConstPtr device = RunDeviceKitAspect::device(kit());
        Result<> result = checkRunDevice(device);
        if (result && device->type() == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE)
            result = checkPackageFile(packageFile);
        if (result)
            return SetupResult::Continue;
        addErrorMessage(result.error());
        return SetupResult::StopWithError;
    };

    const auto setupHandler = [this, cmd, stdErrStorage](Process &process) {
        addProgressMessage(Tr::tr("Starting command \"%1\".").arg(cmd.displayName()));

        process.setCommand(cmd);
        // Prevent the write channel to be closed, otherwise the appman-controller will exit
        process.setProcessMode(ProcessMode::Writer);
        Process *proc = &process;
        connect(proc, &Process::readyReadStandardOutput, this, [this, proc] {
            handleStdOutData(proc->readAllStandardOutput());
        });
        QString *stdErr = stdErrStorage.activeStorage();
        connect(proc, &Process::readyReadStandardError, this, [this, proc, stdErr] {
            const QString data = proc->readAllStandardError();
            *stdErr += data;
            handleStdErrData(data);
        });
    };
    const auto doneHandler = [this, stdErrStorage](const Process &process, DoneWith result) {
        if (result == DoneWith::Success) {
            addProgressMessage(Tr::tr("Command finished successfully."));
            return;
        }
        QString message;
        if (process.error() != ProcessError::UnknownError
            || process.exitStatus() != ProcessExitStatus::NormalExit) {
            message = Tr::tr("Process failed: %1").arg(process.errorString());
        } else if (process.exitCode() != 0) {
            message = installFailureMessage(*stdErrStorage, process.exitCode());
        } else {
            return;
        }
        DeploymentTask task(Task::Error, message);
        task.setDetails(QString(*stdErrStorage).remove('\r').split('\n', Qt::SkipEmptyParts));
        emit addOutput(message, OutputFormat::ErrorMessage);
        emit addTask(task, 1);
    };

    return Group {
        stdErrStorage,
        onGroupSetup(onCheck),
        ProcessTask(setupHandler, doneHandler)
    };
}

// Factory

class AppManagerInstallPackageStepFactory final : public BuildStepFactory
{
public:
    AppManagerInstallPackageStepFactory()
    {
        registerStep<AppManagerInstallPackageStep>(Constants::INSTALL_PACKAGE_STEP_ID);
        setDisplayName(Tr::tr("Install Application Manager package"));
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
    }
};

void setupAppManagerInstallPackageStep()
{
    static AppManagerInstallPackageStepFactory theAppManagerInstallPackageStepFactory;
}

} // namespace AppManager::Internal
