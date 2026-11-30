// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <projectexplorer/task.h>

#include <QByteArray>
#include <QList>
#include <QString>

namespace AppManager::Internal {

class ManifestIssue
{
public:
    ProjectExplorer::Task::TaskType type = ProjectExplorer::Task::Error;
    QString message;
    int line = -1; // 1-based, -1 when unknown

    friend bool operator==(const ManifestIssue &, const ManifestIssue &) = default;
};

class ManifestApplication
{
public:
    QString id;
    QString code;
    QString runtime;
};

class ManifestParseResult
{
public:
    QList<ManifestApplication> applications;
    QList<ManifestIssue> issues;
};

ManifestParseResult parseManifest(const QByteArray &contents);

} // namespace AppManager::Internal
