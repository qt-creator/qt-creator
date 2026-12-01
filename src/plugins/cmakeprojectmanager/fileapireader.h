// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "builddirparameters.h"
#include "fileapidataextractor.h"

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <QDateTime>

namespace ProjectExplorer { class ProjectNode; }

namespace CMakeProjectManager::Internal {

class FileApiReader final : public QObject
{
    Q_OBJECT

public:
    ~FileApiReader() override;

    void setParameters(const BuildDirParameters &p);
    void setProjectHeaders(const QHash<Utils::FilePath, Utils::FilePaths> &projectHeaders);

    void resetData();
    void parse(bool forceCMakeRun,
               bool forceInitialConfiguration,
               bool forceExtraConfiguration,
               bool debugging,
               const Utils::FilePath &profilingOutput);
    void stop();
    void stopCMakeRun();

    bool isParsing() const;
    bool cmakeExitedInLastParse() const;

    QList<CMakeBuildTarget> takeBuildTargets(QString &errorMessage);
    QList<CMakeJavaTarget> javaTargets() const { return m_data.javaTargets; }
    QSet<CMakeFileInfo> takeCMakeFileInfos(QString &errorMessage);
    CMakeConfig takeParsedConfiguration();
    InstallRuleDeployment takeDeployment();
    QString ctestPath() const;
    ProjectExplorer::RawProjectParts createRawProjectParts(QString &errorMessage);

    bool isMultiConfig() const;
    bool usesAllCapsTargets() const;

    std::unique_ptr<CMakeProjectNode> rootProjectNode();

    Utils::FilePath topCmakeFile() const;

    QString cmakeGenerator() const;

signals:
    void configurationStarted() const;
    void dataAvailable(bool restoredFromBackup) const;
    void dirty() const;
    void errorOccurred(const QString &message) const;
    void debuggingStarted() const;
    void cancelCMakeRequested() const;

private:
    void handleReplyIndexFileChange(const Utils::FilePath &indexFile);
    void makeBackupConfiguration(bool store);
    void writeConfigurationIntoBuildDirectory(const QStringList &configuration);
    void setupCMakeFileApi();

    FileApiQtcData m_data;
    bool m_restoredFromBackup = false;
    bool m_lastCMakeFailed = false;
    bool m_cmakeExited = false;

    BuildDirParameters m_parameters;
    QHash<Utils::FilePath, Utils::FilePaths> m_projectHeaders;

    // Notification on changes outside of creator:
    std::unique_ptr<Utils::FilePathWatcher> m_watcher;
    QDateTime m_lastReplyTimestamp;
    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;
};

#ifdef WITH_TESTS
QObject *createCMakeHelperDirectoryTest();
#endif

} // CMakeProjectManager::Internal
