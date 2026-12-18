// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "accessiblehostpaths.h"
#include "remote_export.h"

#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/devicesupport/idevicefactory.h>

#include <utils/aspects.h>

namespace Remote {

// A remote Windows machine reached over SSH. Unlike LinuxDevice, all file and
// process operations are expressed in native Windows terms (PowerShell, backslash
// paths) instead of a POSIX shell. The SSH transport itself is shared with
// LinuxDevice via the project-wide SshParameters / sshSettings() machinery.
class REMOTE_EXPORT WindowsDevice : public ProjectExplorer::IDevice
{
public:
    using Ptr = std::shared_ptr<WindowsDevice>;
    using ConstPtr = std::shared_ptr<const WindowsDevice>;

    ~WindowsDevice() override;

    static Ptr create() { return Ptr(new WindowsDevice); }

    ProjectExplorer::IDeviceWidget *createWidget() override;
    bool hasDeviceTester() const override { return true; }
    ProjectExplorer::DeviceTester *createDeviceTester() override;

    bool canCreateProcessModel() const override { return true; }

    // The application is started on the interactive desktop session by a scheduled task
    // (see WindowsProcessInterface), so it has no standard input reaching back here. Leaving
    // the SSH client's own stdin open would on top of that hold the session open past the
    // application's exit, as Windows OpenSSH waits for EOF there.
    bool supportsStandardInput() const override { return false; }

    QString userAtHost() const;
    QString userAtHostAndPort() const;

    Utils::Result<Utils::OsArch> osArch() const;

    Utils::FilePath rootPath() const override;

    Utils::Result<> handlesFile(const Utils::FilePath &filePath) const override;
    Utils::Result<> ensureReachable(const Utils::FilePath &other) const override;
    Utils::Result<Utils::FilePath> localSource(const Utils::FilePath &other) const override;
    Utils::FilePath configuredDevicePath(const Utils::FilePath &localPath) const override;
    Utils::Result<> supportsBuildingProject(const Utils::FilePath &projectDir) const override;
    bool prepareForBuild(const ProjectExplorer::Target *target) override;

    Utils::ProcessInterface *createProcessInterface() const override;

    QtTaskTree::ExecutableItem signalOperationRecipeImpl(
        const ProjectExplorer::SignalOperationData &data,
        const QtTaskTree::Storage<Utils::Result<>> &resultStorage) const override;

    void tryToConnect(const Utils::Continuation<> &cont) const override;

    void postLoad() override;

    // Connect the device on startup (see postLoad), so it has file access and shows up in
    // device-aware file dialogs. On by default; auto-disabled after a failed auto-connect.
    Utils::BoolAspect autoConnectOnStartup{this};

    // Device directory that holds the CDB helper extension's per-arch subdirectories
    // (qtcreatorcdbext{,arm}{32,64}), i.e. the "lib" directory of a Qt Creator installed on the
    // device. Used for debugging the device's binaries with a remote cdb.exe; empty disables it.
    Utils::FilePathAspect cdbExtensionDirectory{this};

    AccessibleHostPathsAspect mounts{this, Utils::OsTypeWindows};

protected:
    WindowsDevice();

    class WindowsDevicePrivate *d;
    friend class WindowsDevicePrivate;
};

namespace Internal {

class WindowsDeviceFactory final : public ProjectExplorer::IDeviceFactory
{
public:
    WindowsDeviceFactory();
};

} // namespace Internal
} // namespace Remote
