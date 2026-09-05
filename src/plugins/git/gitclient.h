// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "gitsettings.h"
#include "git_global.h"
#include "commitdata.h"

#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/iversioncontrol.h>

#include <diffeditor/inlinediff.h>

#include <texteditor/texteditorconstants.h>

#include <vcsbase/vcsbaseclient.h>
#include <vcsbase/vcscommand.h>
#include <vcsbase/vcsfilestatus.h>

#include <QtTaskTree/QSequentialTaskTreeRunner>

#include <QDeadlineTimer>
#include <QQueue>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <functional>

QT_BEGIN_NAMESPACE
class QMenu;

namespace QtTaskTree { class GroupItem; }
QT_END_NAMESPACE

namespace VcsBase { class SubmitFileModel; }

namespace Git::Internal {

class CommitData;
class GitBaseDiffEditorController;
struct AmendIndex;
class GitSubmitEditorPanelData;
class Stash;

struct ColorNames
{
    QString author;
    QString date;
    QString hash;
    QString decoration;
    QString subject;
    QString body;
};

enum StatusMode
{
    ShowAll = 0,
    NoUntracked = 1,
    NoSubmodules = 2
};
Q_DECLARE_FLAGS(StatusModes, StatusMode)

enum StashFlag {
    Default        = 0x00, /* Prompt and do not allow unstashed */
    AllowUnstashed = 0x01,
    NoPrompt       = 0x02
};

class SubmoduleData
{
public:
    QString dir;
    QString url;
    QString ignore;
};

using SubmoduleDataMap = QMap<QString, SubmoduleData>;

class UpstreamStatus
{
public:
    UpstreamStatus() = default;
    UpstreamStatus(int ahead, int behind) : ahead(ahead), behind(behind) {}

    int ahead = -1;
    int behind = -1;
};

struct Author {
    bool operator==(const Author &other) const {
        return name == other.name && email == other.email;
    }
    QString name;
    QString email;
};

enum class StatusResult { Changed, Unchanged, Failed };

// Result of parsing "git status -s --porcelain" output.
struct ParsedRepoStatus
{
    // File to collapsed max(X, Y) state, matching the VcsManager registry semantics.
    QHash<QString, Core::VcsFileState> modifiedFiles;
    // Per-file entries split into staged/unstaged/unmerged sections.
    VcsBase::VcsFileStatusList fileStatus;
};

GITSHARED_EXPORT ParsedRepoStatus parsePorcelainStatus(const QString &output);

class StatusResultData
{
public:
    StatusResult result = StatusResult::Failed;
    QString output;
    QString errorMessage;
};

class GITSHARED_EXPORT GitClient : public VcsBase::VcsBaseClientImpl
{
public:
    enum CommandInProgress { NoCommand, Revert, CherryPick,
                             Rebase, Merge, RebaseMerge };
    enum GitKLaunchTrial { Bin, ParentOfBin, SystemPath, None };

    class StashInfo
    {
    public:
        StashInfo() = default;
        enum StashResult { StashUnchanged, StashCanceled, StashFailed,
                           Stashed, NotStashed /* User did not want it */ };

        bool init(const Utils::FilePath &workingDirectory, const QString &command,
                  StashFlag flag = Default, PushAction pushAction = NoPush);
        bool stashingFailed() const;
        void end();

    private:
        void stashPrompt(const QString &command, const QString &statusOutput, QString *errorMessage);
        void executeStash(const QString &command, QString *errorMessage);

        StashResult m_stashResult = NotStashed;
        QString m_message;
        Utils::FilePath m_workingDir;
        StashFlag m_flags = Default;
        PushAction m_pushAction = NoPush;
    };

    struct ModificationInfo
    {
        Utils::FilePath rootPath;
        QHash<QString, Core::VcsFileState> modifiedFiles;
    };

    GitClient();
    ~GitClient();

    QStringList splitRenamedFilePattern(const QString &pattern) const;

    Utils::FilePath vcsBinary(const Utils::FilePath &forDirectory) const override;

    void vcsExecAbortable(const Utils::FilePath &workingDirectory, const QStringList &arguments,
                          bool isRebase = false, const QString &abortCommand = {},
                          const VcsBase::CommandHandler &handler = {});

    Utils::FilePath findRepositoryForDirectory(const Utils::FilePath &directory) const;
    Utils::FilePath findGitDirForRepository(const Utils::FilePath &repositoryDir) const;
    Utils::FilePath workingDirectoryForShow(const Utils::FilePath &workingDirectory) const;
    bool managesFile(const Utils::FilePath &workingDirectory, const QString &fileName) const;
    Utils::FilePaths unmanagedFiles(const Utils::FilePaths &filePaths) const;
    Utils::FilePaths monitorDirectory(const Utils::FilePath &path, bool monitor);
    void requestModificationUpdate(const Utils::FilePath &repository);

    enum DiffMode { Unstaged, Staged };
    bool isConflictFree(const Utils::FilePath &workingDirectory, const Utils::FilePath &fileName,
                        DiffMode diffMode = Unstaged) const;
    void diffIncoming(const Utils::FilePath &workingDirectory, const QString &fileName) const;
    void diffFile(const Utils::FilePath &workingDirectory, const QString &fileName,
                  DiffMode diffMode = Unstaged) const;
    // Opens the file in a text editor and shows the differences against the
    // index inline. Falls back to diffFile() when the file cannot be shown
    // in a text editor or is too large for live diffing.
    void inlineDiffFile(const Utils::FilePath &workingDirectory, const QString &fileName);
    // Like inlineDiffFile(), but compares against the given revision.
    // refFileName is the file's path at that revision, if it differs.
    void inlineDiffFileAgainst(const Utils::FilePath &workingDirectory, const QString &fileName,
                               const QString &ref, const QString &refFileName = {},
                               int line = -1);
    // Shows the differences between two revisions of the file inline, with
    // the newer revision in a read only editor. Used for following a file's
    // history backwards via the blame tooltips' "Diff Against Previous".
    void inlineDiffRevisions(const Utils::FilePath &workingDirectory,
                             const Utils::FilePath &filePath,
                             const QString &rightRef, const QString &rightFileName,
                             const QString &leftRef, const QString &leftFileName,
                             int line = -1);
    // Shows the file's staged changes (index against HEAD) inline, with the
    // index contents in a read only editor.
    void inlineDiffStagedFile(const Utils::FilePath &workingDirectory, const QString &fileName);
    // Stages the editor's state of the hunk's lines to the index. The blocks
    // to apply are derived from a diff against the index contents, so this
    // works from any working tree view, regardless of its baseline.
    void stageHunk(const Utils::FilePath &workingDirectory, const QString &relativeFile,
                   const DiffEditor::InlineDiffChunk &hunk, const QString &editorText);
    // Reports (asynchronously) the editor lines that differ from the index.
    void fetchUnstagedLines(
        const Utils::FilePath &workingDirectory, const QString &relativeFile,
        const QString &editorText,
        const std::function<void(const DiffEditor::InlineDiffLineRanges &)> &callback);
    void withIndexDiff(
        const Utils::FilePath &workingDirectory, const QString &relativeFile,
        const QString &editorText,
        const std::function<void(const Utils::Result<DiffEditor::InlineDiffRenderModel> &,
                                 const QString &indexText)> &handler);
    DiffEditor::InlineDiffBaseline indexBaseline(const Utils::FilePath &workingDirectory,
                                                 const QString &relativeFile);
    std::function<void(const DiffEditor::InlineDiffChunk &, const QString &)>
    stageHunkCallback(const Utils::FilePath &workingDirectory, const QString &relativeFile);
    DiffEditor::InlineDiffBaseline revisionBaseline(const Utils::FilePath &workingDirectory,
                                                    const QString &ref,
                                                    const QString &relativeFile);
    void diffFiles(const Utils::FilePath &workingDirectory,
                   const QStringList &unstagedFileNames,
                   const QStringList &stagedFileNames) const;
    Utils::Result<QString> emptyTreeId(const Utils::FilePath &repository) const;
    Utils::Result<AmendIndex> createAmendIndex(const Utils::FilePath &repository,
                                              const QString &commit,
                                              const Utils::FilePath &index) const;
    VcsBase::CommandResult runWithIndex(const Utils::FilePath &repository,
                                      const Utils::FilePath &index,
                                      const QStringList &arguments) const;
    void diffAmendFiles(const Utils::FilePath &repository, const AmendIndex &index,
                       const QStringList &files, DiffMode mode, QObject *context,
                       const std::function<void()> &onIndexChanged) const;
    void diffPath(const Utils::FilePath &workingDirectory, const QString &relativePath,
                  DiffMode diffMode = Unstaged, QString title = {}) const;
    void diffProject(const Utils::FilePath &workingDirectory,
                     const QString &projectDirectory, DiffMode diffMode = Unstaged) const;
    void diffUnstagedRepository(const Utils::FilePath &workingDirectory)
    {
        return diffRepository(workingDirectory, {}, {}, Unstaged);
    }
    void diffStagedRepository(const Utils::FilePath &workingDirectory)
    {
        return diffRepository(workingDirectory, {}, {}, Staged);
    }
    void diffRepository(const Utils::FilePath &workingDirectory,
                        const QString &leftCommit,
                        const QString &rightCommit,
                        DiffMode diffMode = Unstaged) const;
    void diffBranch(const Utils::FilePath &workingDirectory,
                    const QString &branchName) const;
    void openMergeEditor(const Utils::FilePath &workingDirectory, const QString &fileName);
    void merge(const Utils::FilePath &workingDirectory, const QStringList &unmergedFileNames = {});

    void status(const Utils::FilePath &workingDirectory);
    void fullStatus(const Utils::FilePath &workingDirectory);
    void log(const Utils::FilePath &workingDirectory, const QString &fileName = {},
             bool enableAnnotationContextMenu = false, const QStringList &args = {});
    void reflog(const Utils::FilePath &workingDirectory, const QString &branch = {});
    void annotate(const Utils::FilePath &workingDir, const QString &file,
                  int lineNumber = -1, const QString &revision = {},
                  const QStringList &extraOptions = {}, int firstLine = -1) override;
    void reset(const Utils::FilePath &workingDirectory, const QString &argument, const QString &commit = {});
    void removeStaleRemoteBranches(const Utils::FilePath &workingDirectory, const QString &remote);
    void recoverDeletedFiles(const Utils::FilePath &workingDirectory);
    void addFile(const Utils::FilePath &workingDirectory, const QString &fileName,
                 const VcsBase::CommandHandler &handler = {});
    Utils::Result<QString> synchronousLog(const Utils::FilePath &workingDirectory,
                                          const QStringList &arguments,
                                          VcsBase::RunFlags flags = VcsBase::RunFlag::None);
    bool synchronousAdd(const Utils::FilePath &workingDirectory, const QStringList &files,
                        const QStringList &extraOptions = {});
    bool synchronousDelete(const Utils::FilePath &workingDirectory,
                           bool force,
                           const QStringList &files);
    bool synchronousMove(const Utils::FilePath &workingDirectory,
                         const Utils::FilePath &from,
                         const Utils::FilePath &to);
    bool synchronousReset(const Utils::FilePath &workingDirectory, const QStringList &files = {},
                          QString *errorMessage = nullptr);
    bool synchronousCommit(const Utils::FilePath &workingDirectory, const QString &message);
    bool synchronousCleanList(const Utils::FilePath &workingDirectory, const QString &modulePath,
                              QStringList *files, QStringList *ignoredFiles, QString *errorMessage);
    bool synchronousApplyPatch(const Utils::FilePath &workingDirectory, const Utils::FilePath &file,
                               QString *errorMessage, const QStringList &extraArguments = {}) const;
    bool synchronousInit(const Utils::FilePath &workingDirectory);
    Utils::FilePath findGitignoreFor(const Utils::FilePath &workingDirectory) const;
    enum class CreateGitIgnore { Empty, Template };
    bool synchronousAddGitignore(const Utils::FilePath &workingDirectory,
                                 CreateGitIgnore create = CreateGitIgnore::Template);
    bool synchronousCheckoutFiles(const Utils::FilePath &workingDirectory, QStringList files = {},
                                  QString revision = {}, QString *errorMessage = nullptr,
                                  bool revertStaging = true);
    enum class StashMode { NoStash, TryStash };
    void checkout(const Utils::FilePath &workingDirectory, const QString &ref,
                  StashMode stashMode = StashMode::TryStash,
                  const VcsBase::CommandHandler &handler = {});

    QStringList setupCheckoutArguments(const Utils::FilePath &workingDirectory, const QString &ref);
    void updateSubmodulesIfNeeded(const Utils::FilePath &workingDirectory, bool prompt);

    // Do a stash and return identifier.
    enum { StashPromptDescription = 0x1, StashImmediateRestore = 0x2, StashIgnoreUnchanged = 0x4 };
    QString synchronousStash(const Utils::FilePath &workingDirectory,
                             const QString &messageKeyword = {},
                             unsigned flags = 0, bool *unchanged = nullptr) const;

    bool executeSynchronousStash(const Utils::FilePath &workingDirectory,
                                 const QString &message = {},
                                 bool unstagedOnly = false,
                                 QString *errorMessage = nullptr) const;
    bool synchronousStashRestore(const Utils::FilePath &workingDirectory,
                                 const QString &stash,
                                 bool pop = false,
                                 const QString &branch = {}) const;
    bool synchronousStashRemove(const Utils::FilePath &workingDirectory,
                                const QString &stash = {},
                                QString *errorMessage = nullptr) const;
    bool synchronousBranchCmd(const Utils::FilePath &workingDirectory, QStringList branchArgs,
                              QString *output, QString *errorMessage) const;
    bool synchronousTagCmd(const Utils::FilePath &workingDirectory, QStringList tagArgs,
                           QString *output, QString *errorMessage) const;
    bool synchronousForEachRefCmd(const Utils::FilePath &workingDirectory, QStringList args,
                               QString *output, QString *errorMessage = nullptr) const;
    bool synchronousRemoteCmd(const Utils::FilePath &workingDirectory, QStringList remoteArgs,
                              QString *output = nullptr, QString *errorMessage = nullptr,
                              bool silent = false) const;

    QMap<QString,QString> synchronousRemotesList(const Utils::FilePath &workingDirectory,
                                                 QString *errorMessage = nullptr) const;
    QStringList synchronousSubmoduleStatus(const Utils::FilePath &workingDirectory,
                                           QString *errorMessage = nullptr) const;
    SubmoduleDataMap submoduleList(const Utils::FilePath &workingDirectory) const;
    Utils::FilePaths submodulePaths(const Utils::FilePath &workingDirectory) const;
    QByteArray synchronousShow(const Utils::FilePath &workingDirectory, const QString &id,
                               VcsBase::RunFlags flags = VcsBase::RunFlag::None) const;

    bool synchronousRevListCmd(const Utils::FilePath &workingDirectory, const QStringList &extraArguments,
                               QString *output, QString *errorMessage = nullptr) const;

    bool synchronousParentRevisions(const Utils::FilePath &workingDirectory,
                                    const QString &revision,
                                    QStringList *parents,
                                    QString *errorMessage) const;
    QString synchronousShortDescription(const Utils::FilePath &workingDirectory, const QString &revision) const;
    QString synchronousShortDescription(const Utils::FilePath &workingDirectory, const QString &revision,
                                     const QString &format) const;

    QString synchronousCurrentLocalBranch(const Utils::FilePath &workingDirectory) const;

    struct TopicResult {
        Utils::Result<QString> topic;
        Utils::FilePaths watchedPaths;
        CommandInProgress command = NoCommand;
        bool changedDuringResolution = false;
        bool metadataChanged = false;
    };
    void asynchronousTopic(const Utils::FilePath &workingDirectory,
                           const std::function<void(const TopicResult &)> &callback,
                           Core::IVersionControl::TopicRefresh refresh
                               = Core::IVersionControl::TopicRefresh::ReuseDirectories);
    QString synchronousTopicForExpansion(const Utils::FilePath &repository) const;
    bool synchronousRevParseCmd(const Utils::FilePath &workingDirectory, const QString &ref,
                                QString *output, QString *errorMessage = nullptr) const;
    QtTaskTree::GroupItem topRevision(const Utils::FilePath &workingDirectory,
        const std::function<void(const QString &, const QDateTime &)> &callback);
    bool isRemoteCommit(const Utils::FilePath &workingDirectory, const QString &commit);

    void fetch(const Utils::FilePath &workingDirectory, const QString &remote);
    void pull(const Utils::FilePath &workingDirectory, bool rebase);
    void push(const Utils::FilePath &workingDirectory, const QStringList &pushArgs = {});
    bool synchronousMerge(const Utils::FilePath &workingDirectory, const QString &branch,
                          bool allowFastForward = true);
    bool canRebase(const Utils::FilePath &workingDirectory) const;
    void rebase(const Utils::FilePath &workingDirectory, const QString &argument);
    void cherryPick(const Utils::FilePath &workingDirectory, const QString &argument);
    void revert(const Utils::FilePath &workingDirectory, const QString &argument);

    bool synchronousRevert(const Utils::FilePath &workingDirectory, const QString &commit);
    bool synchronousCherryPick(const Utils::FilePath &workingDirectory, const QStringList &commits);
    void interactiveRebase(const Utils::FilePath &workingDirectory, const QString &commit, bool fixup);
    void synchronousAbortCommand(const Utils::FilePath &workingDir, const QString &abortCommand);
    QString synchronousTrackingBranch(const Utils::FilePath &workingDirectory,
                                      const QString &branch = {});
    // git svn support (asynchronous).
    void subversionFetch(const Utils::FilePath &workingDirectory);
    void subversionLog(const Utils::FilePath &workingDirectory);
    void subversionDeltaCommit(const Utils::FilePath &workingDirectory);

    void stashPop(const Utils::FilePath &workingDirectory, const QString &stash = {});
    void revertFiles(const Utils::FilePaths &files, bool revertStaging);
    QList<Stash> synchronousStashList(const Utils::FilePath &workingDirectory) const;

    QString readGitVar(const Utils::FilePath &workingDirectory, const QString &configVar) const;
    QString readConfigValue(const Utils::FilePath &workingDirectory, const QString &configVar) const;
    QString commentMarker(const Utils::FilePath &workingDirectory);
    void setConfigValue(const Utils::FilePath &workingDirectory, const QString &configVar,
                        const QString &value) const;

    Utils::Result<CommitData> enrichCommitData(const Utils::FilePath &repoDirectory,
                                               const QString &commit,
                                               const CommitData &commitDataIn);
    void populateCommittedFiles(CommitData &data);
    Utils::Result<CommitData> getCommitData(CommitType commitType,
                                            const Utils::FilePath &workingDirectory);

    bool addAndCommit(const Utils::FilePath &workingDirectory,
                      const GitSubmitEditorPanelData &data,
                      CommitType commitType,
                      const QString &amendHash,
                      const Utils::FilePath &messageFile,
                      VcsBase::SubmitFileModel *model, const AmendIndex *amendIndex = nullptr);

    void formatPatch(const Utils::FilePath &workingDirectory, const QStringList &patchRange);

    StatusResult gitStatus(const Utils::FilePath &workingDirectory, StatusModes mode,
                           QString *output = nullptr, QString *errorMessage = nullptr) const;

    QtTaskTree::ExecutableItem statusTask(const Utils::FilePath &workingDirectory, StatusModes mode,
                                       const QtTaskTree::Storage<StatusResultData> &resultStorage) const;

    CommandInProgress checkCommandInProgress(const Utils::FilePath &workingDirectory) const;

    void continueCommandIfNeeded(const Utils::FilePath &workingDirectory, bool allowContinue = true);

    void launchGitK(const Utils::FilePath &workingDirectory, const QString &fileName);
    void launchGitK(const Utils::FilePath &workingDirectory) { launchGitK(workingDirectory, QString()); }
    bool launchGitGui(const Utils::FilePath &workingDirectory);
    Utils::FilePath gitBinDirectory() const;
    bool launchGitBash(const Utils::FilePath &workingDirectory);

    void launchRepositoryBrowser(const Utils::FilePath &workingDirectory);

    QStringList synchronousRepositoryBranches(const QString &repositoryURL,
                                              const Utils::FilePath &workingDirectory = {}) const;

    Utils::Environment processEnvironment(const Utils::FilePath &appliedTo) const override;

    bool beginStashScope(const Utils::FilePath &workingDirectory, const QString &command,
                         StashFlag flag = Default, PushAction pushAction = NoPush);
    void endStashScope(const Utils::FilePath &workingDirectory);
    static bool isValidRevision(const QString &revision);
    void handleMergeConflicts(const Utils::FilePath &workingDir, const QString &commit,
                              const QStringList &files, const QString &abortCommand);

    static QString msgNoChangedFiles();
    static QString msgNoCommits(bool includeRemote);
    void show(const Utils::FilePath &source, const QString &id, const QString &name = {});
    void archive(const Utils::FilePath &workingDirectory, QString commit);

    enum class BranchTargetType { Remote, Commit };
    static QString suggestedLocalBranchName(
            const Utils::FilePath &workingDirectory, const QStringList &existingLocalNames,
            const QString &target, BranchTargetType targetType);
    static void addChangeActions(QMenu *menu, const Utils::FilePath &source, const QString &change,
                                 int line = 0);
    static Utils::FilePath fileWorkingDirectory(const Utils::FilePath &file);
    enum class ShowEditor { OnlyIfDifferent, Always };
    Core::IEditor *openShowEditor(const Utils::FilePath &workingDirectory, const QString &ref,
                                  const Utils::FilePath &path, ShowEditor showSetting = ShowEditor::Always,
                                  int line = 1);

    void resolveLine(const Utils::FilePath &workingDirectory,
                     const QString &relativeFilePath,
                     int originalLine,
                     const QString &hash,
                     const std::function<void(const QString &, int)> &callback);

    Author parseAuthor(const QString &authorInfo);
    Author getAuthor(const Utils::FilePath &workingDirectory);

    Utils::TextEncoding defaultCommitEncoding() const;
    enum EncodingType { EncodingSource, EncodingLogOutput, EncodingCommit, EncodingDefault };
    Utils::TextEncoding encoding(EncodingType encodingType, const Utils::FilePath &source = {}) const;

    void readConfigAsync(const Utils::FilePath &workingDirectory, const QStringList &arguments,
                         const VcsBase::CommandHandler &handler);

    static QString styleColorName(TextEditor::TextStyle style);
    static ColorNames colorNames();

private:
    static GitSettings &settings();

    void finishSubmoduleUpdate();

    void requestReload(const QString &documentId, const Utils::FilePath &source,
                       const QString &title, const Utils::FilePath &workingDirectory,
                       std::function<GitBaseDiffEditorController *(Core::IDocument *)> factory) const;

    void openSnapshotInlineDiff(const Utils::FilePath &topLevel, const Utils::FilePath &filePath,
                                const QString &showSpec, const QString &blameRev,
                                const QString &snapshotFileName,
                                const DiffEditor::InlineDiffBaseline &baseline,
                                const QString &title, int line,
                                const std::function<void()> &classicFallback);

    QString readOneLine(const Utils::FilePath &workingDirectory, const QStringList &arguments) const;

    enum RevertResult { RevertOk, RevertUnchanged, RevertCanceled, RevertFailed };
    RevertResult revertI(const Utils::FilePaths &files,
                         bool *isDirectory,
                         QString *errorMessage,
                         bool revertStaging,
                         Utils::FilePath *repository);
    bool executeAndHandleConflicts(const Utils::FilePath &workingDirectory, const QStringList &arguments,
                                   const QString &abortCommand = {}) const;
    void tryLaunchingGitK(const Utils::Environment &env,
                          const Utils::FilePath &workingDirectory,
                          const QString &fileName,
                          GitKLaunchTrial trial = GitKLaunchTrial::Bin) const;
    void handleGitKFailedToStart(const Utils::Environment &env,
                                 const Utils::FilePath &workingDirectory,
                                 const QString &fileName,
                                 const GitKLaunchTrial oldTrial,
                                 const Utils::FilePath &oldGitBinDir) const;
    bool cleanList(const Utils::FilePath &workingDirectory, const QString &modulePath,
                   const QString &flag, QStringList *files, QString *errorMessage);
    void updateModificationInfos();
    void updateNextModificationInfo();

    enum ContinueCommandMode {
        ContinueOnly,
        SkipOnly,
        SkipIfNoChanges
    };

    void continuePreviousGitCommand(const Utils::FilePath &workingDirectory, const QString &msgBoxTitle,
                                    QString msgBoxText, const QString &buttonName,
                                    const QString &gitCommand, ContinueCommandMode continueMode);

    mutable QMap<Utils::FilePath, Utils::FilePath> m_gitExecutableCache;

    QString m_gitQtcEditor;
    QMap<Utils::FilePath, StashInfo> m_stashInfo;
    QSet<Utils::FilePath> m_monitoredPaths;
    QQueue<Utils::FilePath> m_statusUpdateQueue;
    QTimer m_timer;
    QString m_diffCommit;
    Utils::FilePaths m_updatedSubmodules;
    bool m_disableSequenceEditor = false;
    struct CachedTopic {
        Utils::FilePath gitDir;
        Utils::FilePath commonDir;
        QString fingerprint;
        QString topic;
        QDeadlineTimer expires{0};
    };
#ifdef WITH_TESTS
    friend class GitTest;
#endif
    QHash<Utils::FilePath, CachedTopic> m_topicCache;
    QtTaskTree::QSequentialTaskTreeRunner m_topicTaskRunner;
};

GITSHARED_EXPORT GitClient &gitClient();

class GitRemote : public Core::IVersionControl::RepoUrl
{
public:
    GitRemote(const QString &location);
};

} // Git::Internal
