// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "gitsubmiteditor.h"

#include "gitclient.h"
#include "gitplugin.h"
#include "gitsubmiteditorwidget.h"
#include "gittr.h"

#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/iversioncontrol.h>
#include <coreplugin/progressmanager/taskprogress.h>

#include <utils/async.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/stringutils.h>

#include <vcsbase/submitfilemodel.h>
#include <vcsbase/vcsoutputwindow.h>

#include <QApplication>
#include <QClipboard>
#include <QDebug>
#include <QTemporaryDir>
#include <QStringList>
#include <QTimer>

#include <algorithm>

using namespace Core;
using namespace QtTaskTree;
using namespace Utils;
using namespace VcsBase;

namespace Git::Internal {

const char TASK_UPDATE_COMMIT[] = "Git.UpdateCommit";

class GitSubmitFileModel : public SubmitFileModel
{
public:
    GitSubmitFileModel(QObject *parent = nullptr) : SubmitFileModel(parent)
    { }

    void updateSelections(SubmitFileModel *source) override
    {
        QTC_ASSERT(source, return);
        auto gitSource = static_cast<GitSubmitFileModel *>(source);
        int j = 0;
        for (int i = 0; i < rowCount() && j < source->rowCount(); ++i) {
            CommitData::StateFilePair stateFile = stateFilePair(i);
            for (; j < source->rowCount(); ++j) {
                CommitData::StateFilePair sourceStateFile = gitSource->stateFilePair(j);
                if (stateFile == sourceStateFile) {
                    if (isCheckable(i) && source->isCheckable(j))
                        setChecked(i, source->checked(j));
                    break;
                } else if (((stateFile.first & UntrackedFile)
                            == (sourceStateFile.first & UntrackedFile))
                           && (stateFile < sourceStateFile)) {
                    break;
                }
            }
        }
    }

private:
    CommitData::StateFilePair stateFilePair(int row) const
    {
        return CommitData::StateFilePair(static_cast<FileStates>(extraData(row).toInt()), file(row));
    }
};

static Result<CommitData> fetchCommitData(CommitType commitType, const FilePath &repository,
                                         const CommitData &initial,
                                         const std::optional<AmendIndex> &index)
{
    if (!index)
        return gitClient().getCommitData(commitType, repository);

    const auto status = gitClient().runWithIndex(
        repository, index->path, {"--no-optional-locks", "status", "--porcelain", "-b", "-uall"});
    if (status.result() != ProcessResult::FinishedWithSuccess)
        return ResultError(status.cleanedStdErr());

    CommitData data = initial;
    data.files.clear();
    if (!data.parseFilesFromStatus(status.cleanedStdOut()))
        return ResultError(Tr::tr("Cannot read the amend index status."));
    data.files.removeIf([](const CommitData::StateFilePair &file) {
        return bool(file.first & StagedFile);
    });

    const auto staged = gitClient().runWithIndex(
        repository, index->path, {"diff", "--cached", "--name-status", "--no-renames",
                                   "--ita-invisible-in-index", "-z", index->base, "--"});
    const QString paths = QString::fromUtf8(staged.rawStdOut());
    if (staged.result() != ProcessResult::FinishedWithSuccess
        || paths.toUtf8() != staged.rawStdOut() || !data.parseFilesFromCommit(paths)) {
        return ResultError(Tr::tr("Cannot read the staged amend changes."));
    }
    data.files += data.committedFiles;
    std::stable_sort(data.files.begin(), data.files.end());
    return data;
}

static void filterAmendUntrackedFiles(CommitData &data)
{
    QStringList untracked = data.filterFiles(UntrackedFile);
    VcsBaseSubmitEditor::filterUntrackedFilesOfProject(data.panelInfo.repository, &untracked);
    data.files.removeIf([&](const CommitData::StateFilePair &file) {
        return file.first == UntrackedFile && !untracked.contains(file.second);
    });
}

/* The problem with git is that no diff can be obtained to for a random
 * multiselection of staged/unstaged files; it requires the --cached
 * option for staged files. So, we sort apart the diff file lists
 * according to a type flag we add to the model. */

GitSubmitEditor::GitSubmitEditor() :
    VcsBaseSubmitEditor(new GitSubmitEditorWidget)
{
    connect(this, &VcsBaseSubmitEditor::diffSelectedRows, this, &GitSubmitEditor::slotDiffSelected);
    connect(submitEditorWidget(), &GitSubmitEditorWidget::showRequested, this, &GitSubmitEditor::showCommit);
    connect(submitEditorWidget(), &GitSubmitEditorWidget::logRequested, this, &GitSubmitEditor::showLog);
    connect(submitEditorWidget(), &GitSubmitEditorWidget::fileActionRequested,
            this, &GitSubmitEditor::performFileAction);
    connect(submitEditorWidget(), &GitSubmitEditorWidget::amendContentsRequested,
            this, &GitSubmitEditor::enableAmendContents);
    connect(versionControl(), &IVersionControl::repositoryChanged,
            this, &GitSubmitEditor::forceUpdateFileModel);
    setCommitDiffTask([this](const CommitDiffStorage &diff) { return commitDiffTask(diff); });
}

void GitSubmitEditor::enableAmendContents()
{
    struct AmendContents
    {
        std::shared_ptr<QTemporaryDir> directory;
        AmendIndex index;
        CommitData data;
    };
    using ResultType = Result<AmendContents>;

    m_taskTreeRunner.reset();
    GitSubmitEditorWidget *w = submitEditorWidget();
    w->setAmendContentsActive(true);
    w->setUpdateInProgress(true);
    w->setEnabled(false);

    const auto onSetup = [this](Async<ResultType> &task) {
        task.setConcurrentCallData([](const CommitData &initial) -> ResultType {
            auto directory = std::make_shared<QTemporaryDir>();
            if (!directory->isValid())
                return ResultError(directory->errorString());

            const FilePath repository = initial.panelInfo.repository;
            const auto index = gitClient().createAmendIndex(
                repository, initial.amendHash, FilePath::fromString(directory->filePath("index")));
            if (!index)
                return ResultError(index.error());
            auto data = fetchCommitData(initial.commitType, repository, initial, *index);
            if (!data)
                return ResultError(data.error());
            return AmendContents{std::move(directory), *index, std::move(*data)};
        }, m_commitData);
    };
    const auto onDone = [this](const Async<ResultType> &task) {
        auto result = task.result();
        GitSubmitEditorWidget *w = submitEditorWidget();
        if (result) {
            filterAmendUntrackedFiles(result->data);
            m_amendDirectory = std::move(result->directory);
            m_amendIndex = std::move(result->index);
            setCommitData(result->data);
        } else {
            VcsOutputWindow::appendError(m_workingDirectory, result.error());
            w->setAmendContentsActive(false);
        }
        w->setEnabled(true);
        w->setUpdateInProgress(false);
    };
    m_taskTreeRunner.start({AsyncTask<ResultType>(onSetup, onDone, CallDoneFlag::OnSuccess)});
}

const AmendIndex *GitSubmitEditor::amendIndex() const
{
    return m_amendIndex ? &*m_amendIndex : nullptr;
}

// What the commit will be based on. Before the first commit, or when amending
// it, that is nothing, so the diff is against the empty tree.
static Result<QString> commitDiffBase(const FilePath &repository, bool amend)
{
    const QString base = amend ? QString("HEAD^") : QString("HEAD");
    const CommandResult verified = gitClient().vcsSynchronousExec(
        repository, {"rev-parse", "--verify", "--quiet", base + "^{commit}"}, RunFlag::NoOutput);
    if (verified.result() == ProcessResult::FinishedWithSuccess)
        return base;
    return gitClient().emptyTreeId(repository);
}

// The changes of the checked files: tracked ones as a diff against what the
// commit will be based on, untracked ones with their contents.
ExecutableItem GitSubmitEditor::commitDiffTask(const CommitDiffStorage &diff)
{
    const auto onSetup = [this, diff](Process &process) {
        // Larger untracked files are rarely sources that a message needs to describe.
        const qint64 maxUntrackedFileSize = 50000;

        QStringList trackedFiles;
        QString untrackedFiles;
        for (int row = 0; m_model && row < m_model->rowCount(); ++row) {
            if (!m_model->checked(row))
                continue;
            const QString file = m_model->file(row);
            const FileStates state = static_cast<FileStates>(m_model->extraData(row).toInt());
            if (!state.testFlag(UntrackedFile)) {
                trackedFiles += gitClient().splitRenamedFilePattern(file);
                continue;
            }
            const Result<QByteArray> contents
                = m_workingDirectory.pathAppended(file).fileContents(maxUntrackedFileSize);
            untrackedFiles += QString("New file %1:\n%2\n")
                                  .arg(file, contents ? QString::fromUtf8(*contents) : QString());
        }
        // The diff of the tracked files goes before these.
        *diff = untrackedFiles;
        if (trackedFiles.isEmpty())
            return SetupResult::StopWithSuccess;

        const auto base = commitDiffBase(m_workingDirectory, m_commitType == AmendCommit);
        if (!base) {
            *diff = ResultError(base.error());
            return SetupResult::StopWithError;
        }
        process.setEnvironment(gitClient().processEnvironment(m_workingDirectory));
        process.setWorkingDirectory(m_workingDirectory);
        process.setCommand({gitClient().vcsBinary(m_workingDirectory),
                            QStringList{"diff", "--no-color", "--no-ext-diff", *base, "--"}
                                + trackedFiles});
        return SetupResult::Continue;
    };
    const auto onDone = [diff](const Process &process, DoneWith result) {
        if (result == DoneWith::Success)
            *diff = process.cleanedStdOut() + diff->value_or(QString());
        else if (result == DoneWith::Error)
            *diff = ResultError(process.exitMessage(Process::FailureMessageFormat::WithStdErr));
    };
    return ProcessTask(onSetup, onDone);
}

GitSubmitEditor::~GitSubmitEditor() = default;

GitSubmitEditorWidget *GitSubmitEditor::submitEditorWidget()
{
    return static_cast<GitSubmitEditorWidget *>(widget());
}

const GitSubmitEditorWidget *GitSubmitEditor::submitEditorWidget() const
{
    return static_cast<GitSubmitEditorWidget *>(widget());
}

void GitSubmitEditor::setCommitData(const CommitData &d)
{
    using FileState = Core::VcsFileState;

    m_commitData = d;
    m_commitEncoding = d.commitEncoding;
    m_workingDirectory = d.panelInfo.repository;
    m_commitType = d.commitType;
    m_amenHash = d.amendHash;

    GitSubmitEditorWidget *w = submitEditorWidget();
    w->initialize(m_workingDirectory, d);
    w->setHasUnmerged(false);

    setEmptyFileListEnabled(m_commitType == AmendCommit); // Allow for just correcting the message

    m_model = new GitSubmitFileModel(this);
    m_model->setRepositoryRoot(d.panelInfo.repository);
    m_model->setFileStatusQualifier([](const QString &, const QVariant &extraData) {
        const FileStates state = static_cast<FileStates>(extraData.toInt());
        if (state & (UnmergedFile | UnmergedThem | UnmergedUs))
            return FileState::Unmerged;
        if (state.testFlag(UntrackedFile))
            return FileState::Untracked;
        if (state.testFlag(AddedFile))
            return FileState::Added;
        if (state.testFlag(ModifiedFile) || state.testFlag(TypeChangedFile))
            return FileState::Modified;
        if (state.testFlag(DeletedFile))
            return FileState::Deleted;
        if (state.testFlag(RenamedFile))
            return FileState::Renamed;
        return FileState::Unknown;
    } );

    const auto &files = d.files;

    if (!files.isEmpty()) {
        for (QList<CommitData::StateFilePair>::const_iterator it = files.constBegin();
             it != files.constEnd(); ++it) {
            const FileStates state = it->first;
            const QString file = it->second;
            CheckMode checkMode;
            if (state & UnmergedFile) {
                checkMode = Uncheckable;
                w->setHasUnmerged(true);
            } else if (state & StagedFile) {
                checkMode = Checked;
            } else {
                checkMode = Unchecked;
            }
            m_model->addFile(file, CommitData::stateDisplayName(state), checkMode,
                             QVariant(static_cast<int>(state)));
        }
    }
    setFileModel(m_model);
}

void GitSubmitEditor::slotDiffSelected(const QList<int> &rows)
{
    // Sort it apart into unmerged/staged/unstaged files
    QStringList unmergedFiles;
    QStringList unstagedFiles;
    QStringList stagedFiles;
    for (int row : rows) {
        const QString fileName = m_model->file(row);
        const FileStates state = static_cast<FileStates>(m_model->extraData(row).toInt());
        if (state & UnmergedFile) {
            unmergedFiles.push_back(fileName);
        } else if (state & StagedFile) {
            if (state & (RenamedFile | CopiedFile)) {
                const QStringList files = gitClient().splitRenamedFilePattern(fileName);
                if (files.size() == 2) {
                    stagedFiles.push_back(files.at(0));
                    stagedFiles.push_back(files.at(1));
                    continue;
                }
            }
            stagedFiles.push_back(fileName);
        } else if (state == UntrackedFile) {
            EditorManager::openEditor(m_workingDirectory.pathAppended(fileName));
        } else {
            unstagedFiles.push_back(fileName);
        }
    }
    if (m_amendIndex) {
        const auto refresh = [this] { forceUpdateFileModel(); };
        gitClient().diffAmendFiles(m_workingDirectory, *m_amendIndex, stagedFiles,
                                   GitClient::Staged, this, refresh);
        gitClient().diffAmendFiles(m_workingDirectory, *m_amendIndex, unstagedFiles,
                                   GitClient::Unstaged, this, refresh);
        return;
    }
    if (unmergedFiles.empty() && stagedFiles.empty() && unstagedFiles.size() == 1) {
        // a single unstaged file's changes are shown inline in its editor
        gitClient().inlineDiffFile(m_workingDirectory, unstagedFiles.constFirst());
    } else if (unmergedFiles.empty() && unstagedFiles.empty() && stagedFiles.size() == 1) {
        // a single staged file's changes (index against HEAD) are shown in a
        // read only inline diff; staged renames expand to two file names and
        // keep the classic view
        gitClient().inlineDiffStagedFile(m_workingDirectory, stagedFiles.constFirst());
    } else if (!unstagedFiles.empty() || !stagedFiles.empty()) {
        gitClient().diffFiles(m_workingDirectory, unstagedFiles, stagedFiles);
    }
    if (!unmergedFiles.empty())
        gitClient().merge(m_workingDirectory, unmergedFiles);
}

void GitSubmitEditor::showCommit(const QString &commit)
{
    if (!m_workingDirectory.isEmpty())
        gitClient().show(m_workingDirectory, commit);
}

void GitSubmitEditor::showLog(const QStringList &range)
{
    if (!m_workingDirectory.isEmpty())
        gitClient().log(m_workingDirectory, {}, false, range);
}

void GitSubmitEditor::performFileAction(const Utils::FilePath &filePath, IVersionControl::FileAction action)
{
    if (m_amendIndex && (action == IVersionControl::FileStage
                         || action == IVersionControl::FileUnstage)) {
        const QStringList command = action == IVersionControl::FileStage
            ? QStringList{"--literal-pathspecs", "add", "-A"}
            : QStringList{"--literal-pathspecs", "reset", "-q", m_amendIndex->base};
        const auto result = gitClient().runWithIndex(
            m_workingDirectory, m_amendIndex->path, command + QStringList{"--", filePath.path()});
        if (result.result() == ProcessResult::FinishedWithSuccess)
            forceUpdateFileModel();
        else
            VcsOutputWindow::appendError(m_workingDirectory, result.cleanedStdErr());
        return;
    }
    const bool refresh = Git::Internal::performFileAction(m_workingDirectory, filePath, action);
    if (refresh)
        QTimer::singleShot(100, this, &GitSubmitEditor::forceUpdateFileModel);
}

void GitSubmitEditor::updateFileModel()
{
    // Commit data is set when the editor is initialized, and updateFileModel immediately follows,
    // when the editor is activated. Avoid another call to git status
    if (m_firstUpdate) {
        m_firstUpdate = false;
        return;
    }
    GitSubmitEditorWidget *w = submitEditorWidget();
    if (w->updateInProgress() || m_workingDirectory.isEmpty())
        return;
    w->setUpdateInProgress(true);

    using ResultType = Result<CommitData>;
    // TODO: Check if fetch works OK from separate thread, refactor otherwise
    const auto onSetup = [this](Async<ResultType> &task) {
        task.setConcurrentCallData(&fetchCommitData, m_commitType, m_workingDirectory,
                                   m_commitData, m_amendIndex);
    };
    const auto onDone = [this](const Async<ResultType> &task) {
        ResultType result = task.result();
        GitSubmitEditorWidget *w = submitEditorWidget();
        if (result) {
            if (m_amendIndex)
                filterAmendUntrackedFiles(*result);
            setCommitData(*result);
            w->refreshLog(m_workingDirectory);
            w->setEnabled(true);
        } else {
            // Nothing to commit left!
            VcsOutputWindow::appendError(m_workingDirectory, result.error());
            m_model->clear();
            w->setEnabled(false);
        }
        w->setUpdateInProgress(false);
    };
    const auto onTreeSetup = [](QTaskTree &taskTree) {
        auto progress = new TaskProgress(&taskTree);
        progress->setDisplayName(Tr::tr("Refreshing Commit Data"));
        progress->setId(TASK_UPDATE_COMMIT);
    };
    m_taskTreeRunner.start(
        {AsyncTask<ResultType>(onSetup, onDone, CallDoneFlag::OnSuccess)},
        onTreeSetup);
}

void GitSubmitEditor::forceUpdateFileModel()
{
    GitSubmitEditorWidget *w = submitEditorWidget();
    if (w->updateInProgress())
        QTimer::singleShot(10, this, [this] { forceUpdateFileModel(); });
    else
        updateFileModel();
}

GitSubmitEditorPanelData GitSubmitEditor::panelData() const
{
    return submitEditorWidget()->panelData();
}

QString GitSubmitEditor::amendHash() const
{
    const QString commit = submitEditorWidget()->amendHash();
    return commit.isEmpty() ? m_amenHash : commit;
}

QByteArray GitSubmitEditor::fileContents() const
{
    const QString &text = description();

    // Do the encoding convert, When use user-defined encoding
    // e.g. git config --global i18n.commitencoding utf-8
    if (m_commitEncoding.isValid())
        return m_commitEncoding.encode(text);

    // Using utf-8 as the default encoding
    return text.toUtf8();
}

} // Git::Internal
