// Copyright (C) 2019 Luxoft Sweden AB
// Copyright (C) 2018 Pelagicore AG
// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagerdeploypackagestep.h"

#include "appmanagerconstants.h"
#include "appmanagerstringaspect.h"
#include "appmanagertargetinformation.h"
#include "appmanagertr.h"
#include "appmanagerutilities.h"

#include <projectexplorer/buildstep.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runconfiguration.h>
#include <projectexplorer/target.h>

#include <utils/filestreamer.h>

using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace AppManager::Internal {

#define SETTINGSPREFIX "ApplicationManagerPlugin.Deploy.DeployPackageStep."

class AppManagerDeployPackageStep : public BuildStep
{
public:
    AppManagerDeployPackageStep(BuildStepList *bsl, Id id)
        : BuildStep(bsl, id)
    {
        setDisplayName(Tr::tr("Deploy Application Manager package"));

        packageFilePath.setSettingsKey(SETTINGSPREFIX "FilePath");
        packageFilePath.setLabelText(Tr::tr("Package file:"));
        packageFilePath.setEnabler(&customizeStep);

        targetDirectory.setSettingsKey(SETTINGSPREFIX "TargetDirectory");
        targetDirectory.setLabelText(Tr::tr("Target directory:"));
        targetDirectory.setEnabler(&customizeStep);

        const auto updateAspects = [this] {
            if (customizeStep.value())
                return;

            const TargetInformation targetInformation(buildConfiguration());

            packageFilePath.setValue(targetInformation.packageFilePath);
            packageFilePath.setDefaultValue(packageFilePath.value());

            targetDirectory.setValue(targetInformation.runDirectory);
            targetDirectory.setDefaultValue(targetDirectory.value());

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

        updateAspects();
    }

private:
    bool init() final
    {
        const IDeviceConstPtr device = RunDeviceKitAspect::device(kit());
        m_source = packageFilePath().isEmpty() ? FilePath::fromString(packageFilePath.defaultValue())
                                               : packageFilePath();
        const FilePath targetDir = targetDirectory().isEmpty()
                                       ? FilePath::fromString(targetDirectory.defaultValue())
                                       : targetDirectory();
        m_destination = device ? device->filePath(targetDir.path()).pathAppended(m_source.fileName())
                               : FilePath();

        const Result<> result = checkUploadInput(TargetInformation(buildConfiguration()).isValid(),
                                                 bool(device), m_source);
        if (!result) {
            emit addOutput(result.error(), OutputFormat::ErrorMessage);
            emit addTask(DeploymentTask(Task::DisruptingError, result.error()));
        }
        return bool(result);
    }

    GroupItem runRecipe() final
    {
        const FilePath source = m_source;
        const FilePath destination = m_destination;
        const auto onSetup = [this, source, destination](FileStreamer &streamer) {
            Result<> result = checkRunDevice(RunDeviceKitAspect::device(kit()));
            if (result)
                result = checkPackageFile(source);
            if (!result) {
                emit addOutput(result.error(), OutputFormat::ErrorMessage);
                emit addTask(DeploymentTask(Task::Error, result.error()));
                return SetupResult::StopWithError;
            }
            streamer.setSource(source);
            streamer.setDestination(destination);
            emit addOutput(Tr::tr("Uploading %1 to %2...")
                               .arg(source.toUserOutput(), destination.toUserOutput()),
                           OutputFormat::NormalMessage);
            return SetupResult::Continue;
        };
        const auto onDone = [this, source, destination](DoneWith result) {
            if (result == DoneWith::Success) {
                emit addOutput(Tr::tr("Uploading finished."), OutputFormat::NormalMessage);
            } else if (result == DoneWith::Error) {
                const QString message = Tr::tr("Uploading %1 to %2 failed.")
                                            .arg(source.toUserOutput(), destination.toUserOutput());
                emit addOutput(message, OutputFormat::ErrorMessage);
                emit addTask(DeploymentTask(Task::Error, message));
            }
        };
        return FileStreamerTask(onSetup, onDone);
    }

    AppManagerCustomizeAspect customizeStep{this};
    FilePathAspect packageFilePath{this};
    FilePathAspect targetDirectory{this};

    FilePath m_source;
    FilePath m_destination;
};

// Factory

class AppManagerDeployPackageStepFactory final : public BuildStepFactory
{
public:
    AppManagerDeployPackageStepFactory()
    {
        registerStep<AppManagerDeployPackageStep>(Constants::DEPLOY_PACKAGE_STEP_ID);
        setDisplayName(Tr::tr("Deploy Application Manager package"));
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
    }
};

void setupAppManagerDeployPackageStep()
{
   static AppManagerDeployPackageStepFactory theAppManagerDeployPackageStepFactory;
}

} // namespace AppManager::Internal
