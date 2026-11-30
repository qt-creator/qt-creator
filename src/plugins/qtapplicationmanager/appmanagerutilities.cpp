// Copyright (C) 2019 Luxoft Sweden AB
// Copyright (C) 2018 Pelagicore AG
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagerutilities.h"

#include "appmanagerconstants.h"
#include "appmanagertr.h"

#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/projectexplorerconstants.h>

#include <remote/remotelinux_constants.h>

#include <qtsupport/baseqtversion.h>
#include <qtsupport/qtkitaspect.h>

#include <utils/hostosinfo.h>

using namespace ProjectExplorer;
using namespace QtSupport;
using namespace Utils;

namespace AppManager::Internal {

static QString getToolNameByDevice(const QString &baseName, const std::shared_ptr<const IDevice> &device)
{
    return OsSpecificAspects::withExecutableSuffix(device ? device->osType() : HostOsInfo::hostOs(), baseName);
}

static FilePath getToolPathByQtVersion(const QtVersion *qtVersion,
                                       const QString &toolname = QString(Constants::APPMAN_PACKAGER))
{
    if (qtVersion) {
        const auto toolExistsInDir = [&toolname](const FilePath &dir) {
            return dir.pathAppended(getToolNameByDevice(toolname, nullptr)).isFile();
        };

        const FilePath qtHostBinsDir = qtVersion->hostBinPath();
        if (toolExistsInDir(qtHostBinsDir))
            return qtHostBinsDir;

        const FilePath qtBinDir = qtVersion->binPath();
        if (toolExistsInDir(qtBinDir))
            return qtBinDir;
    }
    return {};
}

FilePath getToolFilePath(const QString &toolname, const Kit *kit, const IDevice::ConstPtr &device)
{
    const bool local = !device || device->type() == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE;
    const FilePath path = local ? getToolPathByQtVersion(QtKitAspect::qtVersion(kit))
                                : FilePath(Constants::REMOTE_DEFAULT_BIN_PATH);
    const QString name = getToolNameByDevice(toolname, device);
    const FilePath filePath = !path.isEmpty() ? path.pathAppended(name) : FilePath::fromString(name);
    return device ? device->filePath(filePath.path()) : filePath;
}

QString installFailureMessage(const QString &stdErr, int exitCode)
{
    const QString prefix = "ERROR:";
    for (const QString &line : stdErr.split('\n')) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(prefix)) {
            return Tr::tr("Installing the package failed: %1")
                .arg(trimmed.mid(prefix.size()).trimmed());
        }
    }
    return Tr::tr("Installing the package failed with exit code %1.").arg(exitCode);
}

Result<> checkInstallInput(const FilePath &packageFile, const FilePath &controller,
                           bool hasRunDevice)
{
    if (!hasRunDevice)
        return ResultError(Tr::tr("No run device is set."));
    if (controller.isEmpty())
        return ResultError(Tr::tr("No controller program is set."));
    if (packageFile.isEmpty()) {
        return ResultError(Tr::tr("No package file. Select a run configuration for an "
                                  "installable Application Manager package."));
    }
    return ResultOk;
}

Result<> checkPackageFile(const FilePath &packageFile)
{
    if (!packageFile.isFile()) {
        return ResultError(Tr::tr("The package file \"%1\" does not exist.")
                               .arg(packageFile.toUserOutput()));
    }
    return ResultOk;
}

Result<> checkUploadInput(bool targetInformationValid, bool hasRunDevice, const FilePath &source)
{
    if (!targetInformationValid) {
        return ResultError(Tr::tr("The package manifest of the selected run configuration is "
                                  "missing or invalid."));
    }
    if (!hasRunDevice)
        return ResultError(Tr::tr("No run device is set."));
    if (source.isEmpty()) {
        return ResultError(Tr::tr("No package file. Select a run configuration for an "
                                  "installable Application Manager package."));
    }
    return ResultOk;
}

FilePath onDevice(const IDevice::ConstPtr &device, const FilePath &path)
{
    if (!device || device->type() == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE)
        return path;
    return device->filePath(path.path());
}

FilePath onRunDevice(const Kit *kit, const FilePath &path)
{
    return onDevice(RunDeviceKitAspect::device(kit), path);
}

QList<StepInsertion> missingDeviceSteps(const QList<Id> &present, bool remoteRunDevice)
{
    if (!remoteRunDevice)
        return {};

    QList<Id> steps = present;
    QList<StepInsertion> result;
    const auto insert = [&](int index, Id id) {
        steps.insert(index, id);
        result.append({index, id});
    };

    if (!steps.contains(Remote::Constants::ConnectStepId))
        insert(0, Remote::Constants::ConnectStepId);
    const int install = steps.indexOf(Constants::INSTALL_PACKAGE_STEP_ID);
    if (install >= 0 && !steps.contains(Constants::DEPLOY_PACKAGE_STEP_ID))
        insert(install, Constants::DEPLOY_PACKAGE_STEP_ID);
    return result;
}

Result<> checkRunDevice(const IDevice::ConstPtr &device)
{
    if (!device)
        return ResultError(Tr::tr("No run device is set."));
    if (device->type() == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE || device->isUp())
        return ResultOk;
    return ResultError(Tr::tr("Device \"%1\" is not connected.").arg(device->displayName()));
}

} // AppManager::Internal
