// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QObject>

namespace Remote::Internal {

class LinuxDevicePathMappingTest : public QObject
{
    Q_OBJECT

private slots:
    void testConfiguredDevicePath();
    void testLocalSource();
    void testEnsureReachable();
    void testMappedPathWithoutConnection();
    void testDeviceEnvironmentPathIsNotMapped();

    void testWindowsConfiguredDevicePath();
    void testWindowsLocalSource();
    void testWindowsEnsureReachable();
    void testWindowsMappedPathWithoutConnection();
};

} // Remote::Internal
