// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "accessiblehostpaths.h"

#include "remotetr.h"

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>

#include <utils/hostosinfo.h>

using namespace ProjectExplorer;
using namespace Utils;

namespace Remote {

/*!
    \class Remote::AccessibleHostPathsAspect
    \internal

    The host directories that the user made accessible on a remote device by
    other means, such as a network file system, and where they are on the
    device. Projects in them can be built on the device.
*/

AccessibleHostPathsAspect::AccessibleHostPathsAspect(IDevice *device, OsType deviceOsType)
    : FilePathListAspect(device)
    , m_device(device)
    , m_deviceOsType(deviceOsType)
{
    const QString hostExample = HostOsInfo::isWindowsHost() ? QString("C:\\src")
                                                            : QString("/home/user/src");
    const QString deviceExample = deviceOsType == OsTypeWindows ? QString("D:\\work")
                                                                : QString("/work");
    setSettingsKey("AccessibleHostPaths");
    setLabelText(Tr::tr("Accessible host paths:"));
    setToolTip(
        Tr::tr("Host directories that are accessible from the remote machine, one per line. A "
               "plain path is accessible under the same name. If it is accessible elsewhere, "
               "append the path on the remote machine, as in \"%1\".")
            .arg(hostExample + ':' + deviceExample));
    setPlaceHolderText(Tr::tr("Host directories that are accessible from the remote device."));
    addOnChanged(DeviceManager::instance(), [device] {
        DeviceManager::instance()->deviceUpdated(device->id());
    });
}

/*!
    Returns the entries as mappings. On a Windows device, a device path without
    a drive is on the drive of the device's root path, rather than on whichever
    drive is current for the process that gets it.
*/
PathMappings AccessibleHostPathsAspect::pathMappings() const
{
    PathMappings mappings = parsePathMappings(value(), m_deviceOsType, macroExpander());
    if (m_deviceOsType != OsTypeWindows)
        return mappings;
    QString drive;
    for (PathMapping &mapping : mappings) {
        const QString path = mapping.devicePath.path();
        if (mapping.devicePath.startsWithDriveLetter() || !path.startsWith('/')
            || path.startsWith("//")) {
            continue;
        }
        if (drive.isEmpty())
            drive = m_device->rootPath().path().left(2);
        mapping.devicePath = FilePath::fromString(drive + path);
    }
    return mappings;
}

/*!
    Returns the path on the device for \a filePath, for the file accesses of
    the device. A path that no entry maps stays as it is.
*/
QString AccessibleHostPathsAspect::mapToDevicePath(const FilePath &filePath) const
{
    if (!filePath.isLocal())
        return filePath.path();
    const FilePath mapped = mappedDevicePath(pathMappings(), filePath);
    return mapped.isEmpty() ? filePath.path() : mapped.path();
}

/*!
    Returns where \a devicePath comes from on the host, or an empty path if it
    is not in an accessible host path.
*/
FilePath AccessibleHostPathsAspect::hostPath(const FilePath &devicePath) const
{
    return mappedHostPath(pathMappings(), devicePath);
}

/*!
    Returns where the device below \a deviceRoot accesses \a localPath, or an
    empty path if it cannot.
*/
FilePath AccessibleHostPathsAspect::devicePath(const FilePath &localPath,
                                               const FilePath &deviceRoot) const
{
    if (!localPath.isLocal())
        return {};
    const PathMappings mappings = pathMappings();
    if (!isMappedHostPath(mappings, localPath))
        return {};
    const FilePath mapped = mappedDevicePath(mappings, localPath);
    return deviceRoot.withNewPath(mapped.isEmpty() ? localPath.path() : mapped.path());
}

bool AccessibleHostPathsAspect::isAccessible(const FilePath &localPath) const
{
    return localPath.isLocal() && isMappedHostPath(pathMappings(), localPath);
}

} // namespace Remote
