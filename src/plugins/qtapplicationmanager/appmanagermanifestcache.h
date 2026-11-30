// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "appmanagermanifest.h"
#include "appmanagertargetinformation.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QVariantList>

namespace ProjectExplorer { class BuildConfiguration; }

namespace AppManager::Internal {

class ManifestCachePrivate;

class ManifestCache final : public QObject
{
public:
    static ManifestCache *instance();

    QList<TargetInformation> targets(const ProjectExplorer::BuildConfiguration *bc);
    QString errorFor(const QObject *key, const QString &appId) const;

private:
    friend void setupAppManagerManifestCache();
    ManifestCache();
    ~ManifestCache() final;

    QList<TargetInformation> targetsFor(const QObject *key, const QVariantList &packageTargets);
    void invalidate(const QObject *key);
    void dropManifests(const QSet<Utils::FilePath> &files, const QObject *except = nullptr);
    void manifestFileChanged(const Utils::FilePath &manifestFilePath);
#ifdef WITH_TESTS
    friend class ManifestCacheTest;
    QList<ManifestIssue> reportedIssues(const Utils::FilePath &file) const;
#endif

    ManifestCachePrivate *d;
};

void setupAppManagerManifestCache();

} // namespace AppManager::Internal
