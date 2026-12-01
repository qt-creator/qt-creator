// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "builddirparameters.h"
#include "cmakebuildtarget.h"
#include "cmaketool.h"
#include "fileapireader.h"
#include "headerdependencyupdater.h"

#include <cmakelang/cmakesignature.h>

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/task.h>

#include <utils/temporarydirectory.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <optional>

namespace ProjectExplorer {
    class ExtraCompiler;
    class FolderNode;
    class ProjectUpdater;
}

namespace Utils {
    class Process;
    class Link;
}

namespace CMakeProjectManager {

class CMakeBuildConfiguration;
class CMakeProject;

namespace Internal {

// --------------------------------------------------------------------
// CMakeBuildSystem:
// --------------------------------------------------------------------

class CMakeBuildSystem final : public ProjectExplorer::BuildSystem
{
    Q_OBJECT

public:
    explicit CMakeBuildSystem(ProjectExplorer::BuildConfiguration *bc);
    ~CMakeBuildSystem() final;

    static QString name() { return "cmake"; }
    void triggerParsing() final;
    void requestDebugging() final;

    bool supportsAction(ProjectExplorer::Node *context,
                        ProjectExplorer::ProjectAction action,
                        const ProjectExplorer::Node *node) const final;

    bool addFiles(ProjectExplorer::Node *context,
                  const Utils::FilePaths &filePaths, Utils::FilePaths *) final;

    struct SnippetAndLocation
    {
        QString snippet;
        int line = -1;
        int column = -1;
    };

    struct ProjectFileArgumentPosition
    {
        Utils::FilePath cmakeFile;
        QString relativeFileName;
        // The parse the argument belongs to, which keeps it alive.
        CMakeLang::DocumentPtr document;
        CMakeLang::ArgumentAST *argument = nullptr;
        // The keyword that the argument is the only value of. Removing the
        // argument has to remove the keyword as well.
        CMakeLang::ArgumentAST *keyword = nullptr;
        bool fromGlobbing = false;
    };

    bool addTargetProperty(ProjectExplorer::Node *context, const QString &property, const QString &value,
                           const std::string &condition = std::string{}) final;


    ProjectExplorer::RemovedFilesFromProject removeFiles(ProjectExplorer::Node *context,
                                                         const Utils::FilePaths &filePaths,
                                                         Utils::FilePaths *notRemoved
                                                         = nullptr) final;

    bool canRenameFile(ProjectExplorer::Node *context,
                       const Utils::FilePath &oldFilePath,
                       const Utils::FilePath &newFilePath) final;
    bool renameFiles(ProjectExplorer::Node *context,
                     const Utils::FilePairs &filesToRename,
                     Utils::FilePaths *notRenamed) final;
    void buildNamedTarget(const QString &target) final;
    void buildFile(ProjectExplorer::FileNode *file) final;
    bool canBuildFile(ProjectExplorer::FileNode *file) const final;
    ProjectExplorer::ProjectNode *buildableSubProject(ProjectExplorer::FileNode *file) const override;

    Utils::FilePaths filesGeneratedFrom(const Utils::FilePath &sourceFile) const final;
    Utils::FilePaths binariesForSourceFile(const Utils::FilePath &sourceFile) const final;

    bool addDependencies(ProjectExplorer::Node *context, const QStringList &dependencies) final;

    // Re-run CMake with explicit flags. Used by the MCP cmake_reconfigure tool and
    // other callers that need direct control over the reparse parameters.
    enum ReparseParameters {
        REPARSE_DEFAULT = 0,
        REPARSE_FORCE_CMAKE_RUN = (1 << 0),
        REPARSE_FORCE_INITIAL_CONFIGURATION = (1 << 1),
        REPARSE_FORCE_EXTRA_CONFIGURATION = (1 << 2),
        REPARSE_URGENT = (1 << 3),
        REPARSE_DEBUG = (1 << 4),
        REPARSE_PROFILING = (1 << 5),
    };
    void reparse(int reparseParameters);

    // Actions:
    void runCMake();
    void runCMakeAndScanProjectTree();
    void runCMakeWithExtraArguments();
    // Runs CMake with profiling into a file of its own, so that earlier runs stay
    // around to compare against. Returns the trace file, which exists once the
    // run has finished.
    Utils::FilePath runCMakeWithProfiling();
    void stopCMakeRun();

    bool persistCMakeState();
    void clearCMakeCache();
    void disableCMakeBuildMenuActions();

    // Context menu actions:
    void buildCMakeTarget(const QString &buildTarget);
    void reBuildCMakeTarget(const QString &cleanTarget, const QString &buildTarget);

    // Queries:
    const QList<ProjectExplorer::BuildTargetInfo> appTargets() const;
    QStringList buildTargetTitles() const;
    const QList<CMakeBuildTarget> &buildTargets() const;
    std::optional<ProjectExplorer::DeploymentData> deploymentDataFromFile() const;
    void updateDeploymentData();

    CMakeBuildConfiguration *cmakeBuildConfiguration() const;

    QList<ProjectExplorer::TestCaseInfo> const testcasesInfo() const final;
    Utils::CommandLine commandLineForTests(const QStringList &tests,
                                           const QStringList &options) const final;
    Utils::FilePath ctestPath() const;

    ProjectExplorer::DeploymentKnowledge deploymentKnowledge() const final;

    Utils::FilePath activeBuildTool() const final;

    ProjectExplorer::MakeInstallCommand makeInstallCommand(
            const Utils::FilePath &installRoot) const final;

    static bool filteredOutTarget(const CMakeBuildTarget &target);

    bool isMultiConfig() const;
    void setIsMultiConfig(bool isMultiConfig);

    bool isMultiConfigReader() const;
    bool usesAllCapsTargets() const;

    CMakeProject *project() const;

    QString cmakeBuildType() const;
    ProjectExplorer::BuildConfiguration::BuildType buildType() const;

    CMakeConfig configurationFromCMake() const;
    CMakeConfig configurationChanges() const;

    QStringList configurationChangesArguments(bool initialParameters = false) const;

    void setConfigurationFromCMake(const CMakeConfig &config);
    void setConfigurationChanges(const CMakeConfig &config);

    QString error() const;
    QString warning() const;

    const QHash<QString, Utils::Link> &cmakeSymbolsHash() const { return m_cmakeSymbolsHash; }
    const QSet<CMakeFileInfo> &cmakeFiles() const { return m_cmakeFiles; }
    CMakeKeywords projectKeywords() const { return m_projectKeywords; }
    CMakeLang::SignatureTable commandSignatures() const { return m_commandSignatures; }
    // Counts up whenever the signatures change, so that what one reads out of
    // them can be held on to.
    int commandSignaturesGeneration() const { return m_commandSignaturesGeneration; }
    QStringList projectImportedTargets() const { return m_projectImportedTargets; }
    QStringList projectFindPackageVariables() const { return m_projectFindPackageVariables; }
    const QHash<QString, Utils::Link> &dotCMakeFilesHash() const { return m_dotCMakeFilesHash; }
    const QHash<QString, Utils::Link> &findPackagesFilesHash() const { return m_findPackagesFilesHash; }

    QString cmakeGenerator() const;
    bool hasSubprojectBuildSupport() const;

    QVariant additionalData(Utils::Id id) const override;
    QString deploymentHint() const override;

    bool isDestructing() const { return m_isDestructing; }
signals:
    void configurationCleared();
    void configurationChanged(const CMakeConfig &config);
    void profilingFinished();

private:
    CMakeConfig initialCMakeConfiguration() const;

    QList<QPair<Utils::Id, QString>> generators() const override;
    void runGenerator(Utils::Id id) override;
    ProjectExplorer::ExtraCompiler *findExtraCompiler(
            const ExtraCompilerFilter &filter) const override;

    enum ForceEnabledChanged { False, True };
    void clearError(ForceEnabledChanged fec = ForceEnabledChanged::False);

    void setError(const QString &message);
    void setWarning(const QString &message);

    bool addSrcFiles(ProjectExplorer::Node *context, const Utils::FilePaths &filePaths,
                     Utils::FilePaths *);
    bool addTsFiles(ProjectExplorer::Node *context, const Utils::FilePaths &filePaths,
                    Utils::FilePaths *);
    bool addTracepointFiles(ProjectExplorer::Node *context, const Utils::FilePaths &filePaths,
                            Utils::FilePaths *);
    bool addQrcFiles(ProjectExplorer::Node *context, const Utils::FilePaths &filePaths,
                     Utils::FilePaths *);
    bool renameFile(CMakeTargetNode *context,
                    const Utils::FilePath &oldFilePath,
                    const Utils::FilePath &newFilePath, bool &shouldRunCMake);

    // Actually ask for parsing:
    QString reparseParametersString(int reparseFlags);
    void setParametersAndRequestParse(const BuildDirParameters &parameters,
                                      const int reparseParameters);

    bool mustApplyConfigurationChangesArguments(const BuildDirParameters &parameters);
    // Adds a build system task and returns false if `parameters` name no CMake that can
    // parse the project, in which case a reparse does not start.
    bool checkCMakeTool(const BuildDirParameters &parameters) const;

    // State handling:
    // Parser states:
    void handleParsingSuccess();
    void handleParsingError();

    // Combining Treescanner and Parser states:
    void combineScanAndParse(bool restoredFromBackup);
    void checkAndReportError(QString &errorMessage);

    void updateCMakeConfiguration();

    void updateProjectData();
    void wireUpHeaderDependencySetting();
    bool configureHeaderDependencyUpdater();
    void updateHeaderDependencies(const ProjectExplorer::ProjectUpdateInfo &updateInfo);
    void updateExtraData();
    void updateFallbackProjectData();
    QList<ProjectExplorer::ExtraCompiler *> findExtraCompilers();
    void updateInitialCMakeExpandableVars();

    void updateFileSystemNodes(std::unique_ptr<ProjectExplorer::FolderNode> &&folderNode);

    void handleParsingSucceeded(bool restoredFromBackup);
    void handleParsingFailed(const QString &msg);

    void wireUpConnections();

    void ensureBuildDirectory(const BuildDirParameters &parameters);
    void stopParsingAndClearState();
    void becameDirty();

    void updateReparseParameters(const int parameters);
    int takeReparseParameters();

    void runCTest();

    void setupCMakeSymbolsHash();
    void setupCommandSignatures();

    void updateQmlCodeModelInfo(ProjectExplorer::QmlCodeModelInfo &projectInfo) final;

    Utils::Result<ProjectFileArgumentPosition> projectFileArgumentPosition(
        const QString &targetName, const QString &fileName);

    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;

    bool m_waitingForParse = false;
    bool m_combinedScanAndParseResult = false;
    bool m_isProfilingRun = false;

    bool m_isMultiConfig = false;

    ParseGuard m_currentGuard;

    ProjectExplorer::ProjectUpdater *m_cppCodeModelUpdater = nullptr;
    HeaderDependencyUpdater m_headerDependencyUpdater;
    bool m_scanningHeaderDependencies = false;
    QList<ProjectExplorer::ExtraCompiler *> m_extraCompilers;
    QList<CMakeBuildTarget> m_buildTargets;
    QList<CMakeJavaTarget> m_javaTargets;
    QSet<CMakeFileInfo> m_cmakeFiles;
    InstallRuleDeployment m_deploymentFromInstallRules;
    ProjectExplorer::DeploymentKnowledge m_deploymentKnowledge
        = ProjectExplorer::DeploymentKnowledge::Bad;
    CMakeLang::SignatureTable m_commandSignatures;
    int m_commandSignaturesGeneration = 0;
    QHash<QString, Utils::Link> m_cmakeSymbolsHash;
    QHash<QString, Utils::Link> m_dotCMakeFilesHash;
    QHash<QString, Utils::Link> m_findPackagesFilesHash;
    CMakeKeywords m_projectKeywords;
    QStringList m_projectImportedTargets;
    QStringList m_projectFindPackageVariables;

    // Parsing state:
    BuildDirParameters m_parameters;
    int m_reparseParameters = REPARSE_DEFAULT;
    Utils::FilePath m_profilingOutput;
    FileApiReader m_reader;
    mutable bool m_isHandlingError = false;

    // CTest integration
    Utils::FilePath m_ctestPath;
    std::unique_ptr<Utils::Process> m_ctestProcess;
    QList<ProjectExplorer::TestCaseInfo> m_testNames;

    CMakeConfig m_configurationFromCMake;
    CMakeConfig m_configurationChanges;

    QString m_error;
    QString m_warning;

    QStringList m_extraHeaderPaths;
    QList<QByteArray> m_moduleMappings;
    ProjectExplorer::Task m_generatorError;

    bool m_isDestructing = false;
};

#ifdef WITH_TESTS
QObject *createAddDependenciesTest();
QObject *createBinariesForSourceFileTest();
QObject *createJavaBuildTargetTest();
QObject *createJavaExecutableTest();
QObject *createJavaExtraDataTest();
QObject *createLibrarySearchPathsTest();
QObject *createQmlModuleFilesTest();
QObject *createResourceFilesTest();
QObject *createSourceFilesTest();
QObject *createTargetSymbolsTest();
QObject *createTracepointFilesTest();
#endif

QString quoteString(const QString &fileName);

} // namespace Internal
} // namespace CMakeProjectManager
