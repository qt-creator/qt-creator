// Copyright (C) 2019 Luxoft Sweden AB
// Copyright (C) 2018 Pelagicore AG
// Copyright (C) 2023 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagercreatepackagestep.h"
#include "appmanagerdeployconfigurationautoswitcher.h"
#include "appmanagerdeployconfigurationfactory.h"
#include "appmanagerdeploypackagestep.h"
#include "appmanagerinstallpackagestep.h"
#include "appmanagermanifestcache.h"
#include "appmanagercmakepackagestep.h"
#include "appmanagerconstants.h"
#include "appmanagerrunconfiguration.h"
#include "appmanagerruncontrol.h"
#include "appmanagertr.h"
#ifdef WITH_TESTS
#include "appmanager_test.h"
#endif

#include <extensionsystem/iplugin.h>
#include <projectexplorer/taskhub.h>

namespace AppManager::Internal {

class AppManagerPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "QtApplicationManagerIntegration.json")

    void initialize() final
    {
        ProjectExplorer::TaskHub::addCategory(
            {Constants::TASK_CATEGORY_APPMANAGER,
             Tr::tr("Qt Application Manager"),
             Tr::tr("Issues found in Qt Application Manager package manifests.")});

        setupAppManagerManifestCache();

        setupAppManagerCMakePackageStep();
        setupAppManagerCreatePackageStep();
        setupAppManagerDeployPackageStep();
        setupAppManagerInstallPackageStep();

        setupAppManagerDeployConfiguration();
        setupAppManagerDeployConfigurationAutoSwitcher();

        setupAppManagerRunConfiguration();

        setupAppManagerRunWorker();
        setupAppManagerDebugWorker();
        setupAppManagerQmlToolingWorker();
        setupAppManagerPerfProfilerWorker();

#ifdef WITH_TESTS
        addTestCreator(createAppManagerManifestTest);
        addTestCreator(createAppManagerManifestCacheTest);
        addTestCreator(createAppManagerStepTest);
#endif
    }
};

} // AppManager::Internal

#include "appmanagerplugin.moc"
