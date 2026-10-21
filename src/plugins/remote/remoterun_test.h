// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "linuxdevice.h"

#include <projectexplorer/devicesupport/idevicefwd.h>

#include <QObject>

namespace Remote::Internal {

class RemoteRunTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void testStandardInput();
    void testEnvironmentListChanges();
    void testRefusedPortsAreSkipped();
    void testNoReachablePortStopsTheRun();
    // Last: it closes the connection to the device, also when it fails or is skipped.
    void testTunneledChannelReachesTheDevice();
    void cleanupTestCase();

private:
    ProjectExplorer::IDeviceConstPtr m_device;
    LinuxDevice::Ptr m_linuxDevice;
};

} // Remote::Internal
