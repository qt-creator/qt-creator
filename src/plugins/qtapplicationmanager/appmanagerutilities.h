// Copyright (C) 2019 Luxoft Sweden AB
// Copyright (C) 2018 Pelagicore AG
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <projectexplorer/devicesupport/idevice.h>

#include <utils/result.h>

namespace AppManager::Internal {

Utils::FilePath getToolFilePath(const QString &toolname, const ProjectExplorer::Kit *kit,
                                const ProjectExplorer::IDevice::ConstPtr &device);

QString installFailureMessage(const QString &stdErr, int exitCode);

Utils::Result<> checkInstallInput(const Utils::FilePath &packageFile,
                                  const Utils::FilePath &controller,
                                  bool hasRunDevice);

Utils::Result<> checkPackageFile(const Utils::FilePath &packageFile);

Utils::Result<> checkUploadInput(bool targetInformationValid, bool hasRunDevice,
                                 const Utils::FilePath &source);

Utils::FilePath onDevice(const ProjectExplorer::IDevice::ConstPtr &device,
                         const Utils::FilePath &path);
Utils::FilePath onRunDevice(const ProjectExplorer::Kit *kit, const Utils::FilePath &path);

struct StepInsertion
{
    int index;
    Utils::Id id;
};

QList<StepInsertion> missingDeviceSteps(const QList<Utils::Id> &present, bool remoteRunDevice);

Utils::Result<> checkRunDevice(const ProjectExplorer::IDevice::ConstPtr &device);

} // AppManager::Internal
