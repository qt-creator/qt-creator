// Copyright (C) 2019 Luxoft Sweden AB
// Copyright (C) 2018 Pelagicore AG
// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagerrunconfiguration.h"

#include "appmanagerconstants.h"
#include "appmanagermanifestcache.h"
#include "appmanagerstringaspect.h"
#include "appmanagertargetinformation.h"
#include "appmanagertr.h"
#include "appmanagerutilities.h"

#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/environmentaspect.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/target.h>

#include <remote/remote_constants.h>

#include <utils/algorithm.h>

using namespace ProjectExplorer;
using namespace Utils;

namespace AppManager::Internal {

class AppManagerRunConfiguration : public RunConfiguration
{
public:
    AppManagerRunConfiguration(BuildConfiguration *bc, Id id)
        : RunConfiguration(bc, id)
    {
        setDefaultDisplayName(Tr::tr("Run an Application Manager Package"));

        setUpdater([this, bc] {
            QList<TargetInformation> tis = TargetInformation::readFromProject(bc, buildKey());
            if (tis.isEmpty())
                return;
            const TargetInformation targetInformation = tis.at(0);

            controller.setValue(getToolFilePath(Constants::APPMAN_CONTROLLER, kit(),
                                                RunDeviceKitAspect::device(kit())));

            appId.setValue(targetInformation.manifest.id);
            appId.setReadOnly(true);
        });

        connect(buildSystem(), &BuildSystem::parsingFinished, this, &RunConfiguration::update);
        connect(bc, &BuildConfiguration::kitChanged, this, &RunConfiguration::update);
        connect(DeviceManager::instance(), &DeviceManager::deviceUpdated,
                this, &RunConfiguration::update);
        connect(project(), &Project::displayNameChanged, this, &RunConfiguration::update);
    }

    QString disabledReason(Id runMode) const override
    {
        if (RunConfiguration::isEnabled(runMode) && !isDeclared()) {
            const QString error = ManifestCache::instance()->errorFor(buildConfiguration(),
                                                                      buildKey());
            return !error.isEmpty() ? error
                : Tr::tr("The application \"%1\" is not declared in any package manifest.")
                      .arg(buildKey());
        }
        return RunConfiguration::disabledReason(runMode);
    }

    bool isEnabled(Id runMode) const override
    {
        return RunConfiguration::isEnabled(runMode) && isDeclared();
    }

    AppManagerControllerAspect controller{this};
    AppManagerIdAspect appId{this};
    AppManagerDocumentUrlAspect documentUrl{this};
    AppManagerRestartIfRunningAspect restartIfRunning{this};
    AppManagerInstanceIdAspect instanceId{this};

private:
    bool isDeclared() const
    {
        return !TargetInformation::readFromProject(buildConfiguration(), buildKey()).isEmpty();
    }
};

class AppManagerRunAndDebugConfiguration final : public AppManagerRunConfiguration
{
public:
    AppManagerRunAndDebugConfiguration(BuildConfiguration *bc, Id id)
        : AppManagerRunConfiguration(bc, id)
    {
        setDefaultDisplayName(Tr::tr("Run and Debug an Application Manager Package"));
        environment.addPreferredBaseEnvironment(Tr::tr("Clean Environment"), {});
    }

    EnvironmentAspect environment{this};
};

class AppManagerRunConfigurationFactory : public RunConfigurationFactory
{
public:
    AppManagerRunConfigurationFactory()
    {
        registerRunConfiguration<AppManagerRunConfiguration>(Constants::RUNCONFIGURATION_ID);
        addSupportedTargetDeviceType(ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE);
        addSupportedTargetDeviceType(Remote::Constants::GenericLinuxOsType);
        addSupportedTargetDeviceType(ProjectExplorer::Constants::BOOT2QT_DEVICE_TYPE);
    }

    bool supportsBuildKey(BuildConfiguration *bc, const QString &key) const final
    {
        return !TargetInformation::readFromProject(bc, key).isEmpty();
    }

    virtual bool filterTarget(Kit *kit, const TargetInformation &ti) const
    {
        return !ti.manifest.supportsDebugging() ||
               RunDeviceKitAspect::device(kit)->osType() != OsType::OsTypeLinux;
    }

    QList<RunConfigurationCreationInfo> availableCreators(BuildConfiguration *bc) const final
    {
        const auto buildTargets = TargetInformation::readFromProject(bc);
        const auto filteredTargets = Utils::filtered(buildTargets, [this, bc](const TargetInformation &ti) {
            const auto device = RunDeviceKitAspect::device(bc->kit());
            if (!device)
                return false;

            return filterTarget(bc->kit(), ti);
        });
        auto result = Utils::transform(filteredTargets, [this, bc](const TargetInformation &ti) {
            RunConfigurationCreationInfo rci;
            rci.factory = this;
            rci.buildKey = ti.buildKey;
            rci.displayName = decoratedTargetName(ti.displayName, bc->kit());
            rci.displayNameUniquifier = ti.displayNameUniquifier;
            rci.creationMode = RunConfigurationCreationInfo::AlwaysCreate;
            rci.projectFilePath = ti.manifest.filePath;
            rci.useTerminal = false;
            return rci;
        });

        return result;
    }
};

class AppManagerRunAndDebugConfigurationFactory final : public AppManagerRunConfigurationFactory
{
public:
    AppManagerRunAndDebugConfigurationFactory()
    {
        registerRunConfiguration<AppManagerRunAndDebugConfiguration>(Constants::RUNANDDEBUGCONFIGURATION_ID);
        addSupportedTargetDeviceType(ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE);
        addSupportedTargetDeviceType(Remote::Constants::GenericLinuxOsType);
        addSupportedTargetDeviceType(ProjectExplorer::Constants::BOOT2QT_DEVICE_TYPE);
    }

    bool filterTarget(Kit *kit, const TargetInformation &ti) const final
    {
        return !AppManagerRunConfigurationFactory::filterTarget(kit, ti);
    }
};

void setupAppManagerRunConfiguration()
{
    static AppManagerRunConfigurationFactory theAppManagerRunConfigurationFactory;
    static AppManagerRunAndDebugConfigurationFactory theAppManagerRunAndDebugConfigurationFactory;
}

} // AppManager::Internal
