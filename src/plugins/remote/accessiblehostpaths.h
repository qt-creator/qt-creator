// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "remote_export.h"

#include <projectexplorer/devicesupport/pathmapping.h>

#include <utils/aspects.h>

namespace ProjectExplorer { class IDevice; }

namespace Remote {

class REMOTE_EXPORT AccessibleHostPathsAspect : public Utils::FilePathListAspect
{
public:
    AccessibleHostPathsAspect(ProjectExplorer::IDevice *device, Utils::OsType deviceOsType);

    ProjectExplorer::PathMappings pathMappings() const;

    QString mapToDevicePath(const Utils::FilePath &filePath) const;
    Utils::FilePath hostPath(const Utils::FilePath &devicePath) const;
    Utils::FilePath devicePath(const Utils::FilePath &localPath,
                               const Utils::FilePath &deviceRoot) const;
    bool isAccessible(const Utils::FilePath &localPath) const;

private:
    ProjectExplorer::IDevice *m_device;
    Utils::OsType m_deviceOsType;
};

} // namespace Remote
