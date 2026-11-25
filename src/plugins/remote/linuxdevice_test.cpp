// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "linuxdevice_test.h"

#include "linuxdevice.h"
#include "remotelinux_constants.h"

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/sshparameters.h>

#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/result.h>

#include <QScopeGuard>
#include <QTest>

using namespace ProjectExplorer;
using namespace Utils;

namespace Remote::Internal {

// None of this needs a connection: the device answers from its settings, so
// the host name does not have to exist.
static LinuxDevice::Ptr createDevice()
{
    const LinuxDevice::Ptr device = LinuxDevice::create();
    device->setupId(IDevice::ManuallyAdded);
    device->setType(Constants::GenericLinuxOsType);
    device->setDisplayName("Path mapping test device");
    SshParameters params;
    params.setHost("mapping.test");
    params.setUserName("user");
    device->sshParametersAspectContainer().setSshParameters(params);
    device->mounts.setValue({"/home/user/src:/work", "/opt/shared"});
    return device;
}

void LinuxDevicePathMappingTest::testConfiguredDevicePath()
{
    const LinuxDevice::Ptr device = createDevice();
    const FilePath root = device->rootPath();

    QCOMPARE(device->configuredDevicePath(FilePath::fromString("/home/user/src/a.pro")),
             root.withNewPath("/work/a.pro"));
    QCOMPARE(device->configuredDevicePath(FilePath::fromString("/opt/shared/b")),
             root.withNewPath("/opt/shared/b"));
    // The device cannot reach it, so there is no path for it there.
    QVERIFY(device->configuredDevicePath(FilePath::fromString("/elsewhere/c")).isEmpty());
    // Already on the device, so there is nothing to translate.
    QVERIFY(device->configuredDevicePath(root.withNewPath("/work/a.pro")).isEmpty());
}

void LinuxDevicePathMappingTest::testLocalSource()
{
    const LinuxDevice::Ptr device = createDevice();
    const FilePath root = device->rootPath();

    const Result<FilePath> mapped = device->localSource(root.withNewPath("/work/x"));
    if (!mapped)
        QFAIL(qPrintable(mapped.error()));
    QCOMPARE(*mapped, FilePath::fromString("/home/user/src/x"));

    const Result<FilePath> oneToOne = device->localSource(root.withNewPath("/opt/shared/y"));
    if (!oneToOne)
        QFAIL(qPrintable(oneToOne.error()));
    QCOMPARE(*oneToOne, FilePath::fromString("/opt/shared/y"));

    // The host side of a mapping is not where it is on the device.
    QVERIFY(!device->localSource(root.withNewPath("/home/user/src/x")));
}

void LinuxDevicePathMappingTest::testEnsureReachable()
{
    const LinuxDevice::Ptr device = createDevice();

    QVERIFY(device->ensureReachable(FilePath::fromString("/home/user/src/x")));
    QVERIFY(device->ensureReachable(FilePath::fromString("/opt/shared")));
    QVERIFY(!device->ensureReachable(FilePath::fromString("/work/x")));
    QVERIFY(!device->ensureReachable(FilePath::fromString("/elsewhere")));
}

// Build directories are mapped onto the build device as soon as a project is
// restored, which can be before the device is connected, or while it is not.
void LinuxDevicePathMappingTest::testMappedPathWithoutConnection()
{
    // A settings save queued by an earlier test would persist the device.
    QCoreApplication::sendPostedEvents();
    const LinuxDevice::Ptr device = createDevice();
    DeviceManager::addDevice(device);
    const auto removeDevice = qScopeGuard([id = device->id()] { DeviceManager::removeDevice(id); });
    QVERIFY(!device->fileAccess());

    const FilePath root = device->rootPath();
    QCOMPARE(root.withNewMappedPath(FilePath::fromString("/home/user/src/build")),
             root.withNewPath("/work/build"));
    QCOMPARE(root.withNewMappedPath(root.withNewPath("/home/user/src/build")),
             root.withNewPath("/home/user/src/build"));
}

// The PATH of the device's own environment lists directories on the device,
// so a directory that happens to lie under the host side of a mapping stays.
void LinuxDevicePathMappingTest::testDeviceEnvironmentPathIsNotMapped()
{
    // A settings save queued by an earlier test would persist the device.
    QCoreApplication::sendPostedEvents();
    const LinuxDevice::Ptr device = createDevice();
    DeviceManager::addDevice(device);
    const auto removeDevice = qScopeGuard([id = device->id()] { DeviceManager::removeDevice(id); });

    Environment env(OsTypeLinux);
    env.set("PATH", "/home/user/src/bin:/usr/bin");
    const FilePath root = device->rootPath();
    QCOMPARE(env.mappedPath(root),
             FilePaths({root.withNewPath("/home/user/src/bin"), root.withNewPath("/usr/bin")}));
}

} // Remote::Internal
