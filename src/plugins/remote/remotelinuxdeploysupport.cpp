// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "remotelinuxdeploysupport.h"

#include "connectdevicestep.h"
#include "genericdeploystep.h"
#include "genericdirectuploadstep.h"
#include "makeinstallstep.h"
#include "remotelinux_constants.h"
#include "remotelinuxtr.h"

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/project.h>
#include <projectexplorer/target.h>

using namespace ProjectExplorer;

namespace Remote::Internal {

class RemoteLinuxDeployConfigurationFactory final : public DeployConfigurationFactory
{
public:
    RemoteLinuxDeployConfigurationFactory()
    {
        setConfigBaseId(Remote::Constants::DeployToGenericLinux);
        addSupportedTargetDeviceType(Remote::Constants::GenericLinuxOsType);
        addSupportedTargetDeviceType(Remote::Constants::GenericMacOsType);
        addSupportedTargetDeviceType(Remote::Constants::GenericWindowsOsType);
        setDefaultDisplayName(Tr::tr("Deploy to Remote Host"));
        setUseDeploymentDataView();
        setIsPreferred([](BuildConfiguration *bc) {
            return BuildDeviceKitAspect::deviceId(bc->kit())
                   != RunDeviceKitAspect::deviceId(bc->kit());
        });

        const auto needsMakeInstall = [](BuildConfiguration *bc)
        {
            const Project * const prj = bc->project();
            return bc->buildSystem()->deploymentKnowledge() == DeploymentKnowledge::Bad
                   && prj->hasMakeInstallEquivalent();
        };
        setPostRestore([needsMakeInstall](DeployConfiguration *dc, const Utils::Store &map) {
            // 4.9 -> 4.10. See QTCREATORBUG-22689.
            if (map.value("_checkMakeInstall").toBool()
                && needsMakeInstall(dc->buildConfiguration())) {
                dc->stepList()->insertStep(0, Constants::MakeInstallStepId);
            }
        });

        // Make sure we can use the steps below.
        setupGenericDirectUploadStep();
        setupGenericDeployStep();
        setupMakeInstallStep();
        setupConnectDeviceStep();

        addInitialStep(Constants::MakeInstallStepId, needsMakeInstall);
        addInitialStep(Constants::ConnectStepId);
        addInitialStep(Constants::KillAppStepId);
        addInitialStep(Constants::GenericDeployStepId);
    }
};

void setupRemoteLinuxDeploySupport()
{
    static RemoteLinuxDeployConfigurationFactory deployConfigurationFactory;
}

} // Remote::Internal
