// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QObject>

namespace AppManager::Internal {

QObject *createAppManagerManifestTest();
QObject *createAppManagerManifestCacheTest();
QObject *createAppManagerStepTest();

} // namespace AppManager::Internal
