// Copyright (C) 2024 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "project.h"

#include <utils/filepath.h>
#include <utils/filesystemwatcher.h>
#include <utils/store.h>

#include <QtTaskTree/QSequentialTaskTreeRunner>

#include <QJsonObject>
#include <QSet>
#include <QtGlobal>

namespace Core {
class IVersionControl;
}

namespace ProjectExplorer {

constexpr int WorkspaceScanEntryLimit = 100000;

class PROJECTEXPLORER_EXPORT WorkspaceProject : public Project
{
    Q_OBJECT
public:
    WorkspaceProject(const Utils::FilePath &file, const QJsonObject &defaultConfiguration = {});

    ~WorkspaceProject() override;

    Utils::FilePath projectDirectory() const final;
    RestoreResult fromMap(const Utils::Store &map, QString *errorMessage) override;

    void excludeNode(Node *node);

    void setFilters(const QList<QRegularExpression> &filters) { m_filters = filters; }
    const QList<QRegularExpression> &filters() const { return m_filters; }
    int scanLimit() const { return m_scanLimit; }
    void setScanLimit(int limit) { m_scanLimit = limit; }
    void scan(const Utils::FilePath &path);

    void addTargetForExecutable(const Utils::FilePath &path);

private:
    void updateBuildConfigurations();
    void saveProjectDefinition(const QJsonObject &json);
    void excludePath(const Utils::FilePath &path);
    bool isFiltered(
        const Utils::FilePath &path, QList<Core::IVersionControl *> versionControls) const;
    void handleDirectoryChanged(const Utils::FilePath &directory);

private:
    Task m_scanLimitWarning;
    bool m_scanTruncated = false;
    int m_scanLimit = WorkspaceScanEntryLimit;
    QSet<Utils::FilePath> m_scanSet;
    QtTaskTree::QSequentialTaskTreeRunner m_taskTreeRunner;
    QList<QRegularExpression> m_filters;
    std::unique_ptr<Utils::FileSystemWatcher> m_watcher;
};

#ifdef WITH_TESTS
QObject *createWorkspaceProjectTest();
#endif

void setupWorkspaceProject(QObject *guard);

} // namespace ProjectExplorer
