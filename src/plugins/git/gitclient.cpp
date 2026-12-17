// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "gitclient.h"

#include "branchadddialog.h"
#include "commitdata.h"
#include "gitconstants.h"
#include "giteditor.h"
#include "githighlighters.h"
#include "gitplugin.h"
#include "gittr.h"
#include "gitutils.h"
#include "instantblame.h"
#include "mergetool.h"
#include "temporarypatchfile.h"

#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/generatedfile.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>
#include <coreplugin/iversioncontrol.h>
#include <coreplugin/vcsmanager.h>

#include <diffeditor/diffeditorconstants.h>
#include <diffeditor/diffutils.h>
#include <diffeditor/mergeeditor.h>

#include <QtTaskTree/QConditional>

#include <texteditor/fontsettings.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>

#include <utils/ansiescapecodehandler.h>
#include <utils/algorithm.h>
#include <utils/textfileformat.h>
#include <utils/async.h>
#include <utils/checkablemessagebox.h>
#include <utils/commandline.h>
#include <utils/differ.h>
#include <utils/environment.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/infobar.h>
#include <utils/mimeutils.h>
#include <utils/qtcprocess.h>
#include <utils/qtcassert.h>
#include <utils/shutdownguard.h>
#include <utils/stringutils.h>
#include <utils/temporaryfile.h>
#include <utils/theme/theme.h>

#include <vcsbase/commonvcssettings.h>
#include <vcsbase/submitfilemodel.h>
#include <vcsbase/vcsbasediffeditorcontroller.h>
#include <vcsbase/vcsbaseeditor.h>
#include <vcsbase/vcsbaseeditorconfig.h>
#include <vcsbase/vcsbaseplugin.h>
#include <vcsbase/vcsbasesubmiteditor.h>
#include <vcsbase/vcscommand.h>
#include <vcsbase/vcsoutputwindow.h>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTime>
#include <QTimer>
#include <QToolBar>
#include <QWidgetAction>

static const char HEAD[] = "HEAD";
static const char CHERRY_PICK_HEAD[] = "CHERRY_PICK_HEAD";
static const char BRANCHES_PREFIX[] = "Branches: ";
static const char stashNamePrefix[] = "stash@{";
static const char noColorOption[] = "--no-color";
static const char colorOption[] = "--color=always";
static const char patchOption[] = "--patch";
static const char graphOption[] = "--graph";
static const char decorateOption[] = "--decorate";
static const char allBranchesOption[] = "--all";
static const char followOption[] = "--follow";
static const char gitIgnoreFile[] = ".gitignore";

static const char gitGuiEncoding[] = "gui.encoding";
static const char gitLogOutputEncoding[] = "i18n.logOutputEncoding";
static const char gitCommitEncoding[] = "i18n.commitEncoding";

using namespace Core;
using namespace DiffEditor;
using namespace QtTaskTree;
using namespace Utils;
using namespace VcsBase;

namespace Git::Internal {

static QString branchesDisplay(const QString &prefix, QStringList *branches, bool *first)
{
    const int limit = 12;
    const int count = branches->count();
    int more = 0;
    QString output;
    if (*first)
        *first = false;
    else
        output += QString(sizeof(BRANCHES_PREFIX) - 1 /* the \0 */, ' '); // Align
    output += prefix + ": ";
    // If there are more than 'limit' branches, list limit/2 (first limit/4 and last limit/4)
    if (count > limit) {
        const int leave = limit / 2;
        more = count - leave;
        branches->erase(branches->begin() + leave / 2 + 1, branches->begin() + count - leave / 2);
        (*branches)[leave / 2] = "...";
    }
    output += branches->join(", ");
    //: Displayed after the untranslated message "Branches: branch1, branch2 'and %n more'"
    //  in git show.
    if (more > 0)
        output += ' ' + Tr::tr("and %n more", nullptr, more);
    return output;
}

static QString msgParentRevisionFailed(const FilePath &workingDirectory,
                                       const QString &revision,
                                       const QString &why)
{
    //: Failed to find parent revisions of a hash for "annotate previous"
    return Tr::tr("Cannot find parent revisions of \"%1\" in \"%2\": %3")
            .arg(revision, workingDirectory.toUserOutput(), why);
}

static QString msgInvalidRevision()
{
    return Tr::tr("Invalid revision");
}

// Split a line of "<commit> <parent1> ..." to obtain parents from "rev-list" or "log".
static inline bool splitCommitParents(const QString &line,
                                      QString *commit = nullptr,
                                      QStringList *parents = nullptr)
{
    if (commit)
        commit->clear();
    if (parents)
        parents->clear();
    QStringList tokens = line.trimmed().split(' ');
    if (tokens.size() < 2)
        return false;
    if (commit)
        *commit = tokens.front();
    tokens.pop_front();
    if (parents)
        *parents = tokens;
    return true;
}

///////////////////////////////

static void stage(DiffEditorController *diffController, const QString &patch, bool revert)
{
    if (patch.isEmpty())
        return;
    TemporaryPatchFile patchFile(patch);
    const FilePath baseDir = diffController->workingDirectory();
    QStringList args = {"--cached"};
    if (revert)
        args << "--reverse";
    QString errorMessage;
    if (gitClient().synchronousApplyPatch(baseDir, patchFile.filePath(), &errorMessage, args)) {
        if (errorMessage.isEmpty()) {
            if (revert)
                VcsOutputWindow::appendSilently(baseDir, Tr::tr("Chunk successfully unstaged"));
            else
                VcsOutputWindow::appendSilently(baseDir, Tr::tr("Chunk successfully staged"));
        } else {
            VcsOutputWindow::appendError(baseDir, errorMessage);
        }
        diffController->requestReload();
    } else {
        VcsOutputWindow::appendError(baseDir, errorMessage);
    }
}

///////////////////////////////

class GitBaseDiffEditorController : public VcsBaseDiffEditorController
{
    Q_OBJECT

public:
    void setAmendIndex(const FilePath &index, GitClient::DiffMode mode)
    {
        m_amendIndex = index;
        m_amendDiffIsStaged = mode == GitClient::Staged;
    }

signals:
    void amendIndexChanged();

protected:
    bool isAmendDiff() const { return !m_amendIndex.isEmpty(); }
    bool amendIndexUnavailable() const { return isAmendDiff() && !m_amendIndex.exists(); }
    explicit GitBaseDiffEditorController(IDocument *document);
    DiffEditor::DescriptionEditorProvider descriptionEditorProvider() const final;
    QStringList addConfigurationArguments(const QStringList &args) const;

    virtual QString revisionForSide(DiffSide side) const
    {
        Q_UNUSED(side)
        return {};
    }

    virtual bool usesWorkingTreeForSide(DiffSide side) const
    {
        Q_UNUSED(side)
        return false;
    }

    void requestLineAnnotation(const QString &relativeFilePath, DiffSide side, int originalLine,
                               const DiffEditor::AnnotationCallback &callback) final
    {
        m_annotationRunner.reset();
        if (!settings().instantBlame() || relativeFilePath.isEmpty() || originalLine <= 0) {
            callback({});
            return;
        }
        const QString revision = revisionForSide(side);
        if (revision.isEmpty() && !usesWorkingTreeForSide(side)) {
            callback({});
            return;
        }
        const QStringList arguments = instantBlameArguments(relativeFilePath, revision, originalLine);
        const FilePath topLevel = workingDirectory();
        const FilePath filePath = topLevel / relativeFilePath;
        m_annotationRunner.start({gitClient().commandTask({
            .workingDirectory = workingDirectory(),
            .arguments = arguments,
            .flags = RunFlag::SuppressCommandLogging,
            .commandHandler = [callback, topLevel, filePath, originalLine](const CommandResult &result) {
                if (result.result() != ProcessResult::FinishedWithSuccess) {
                    callback({});
                    return;
                }
                callback(instantBlameAnnotation(result.cleanedStdOut(), topLevel, filePath,
                                                originalLine));
            }})});
    }

private:
    QSingleTaskTreeRunner m_annotationRunner;

    void addExtraActions(QMenu *menu, int fileIndex, int chunkIndex,
                         const ChunkSelection &selection) final
    {
        menu->addSeparator();

        auto stageChunk = [this, fileIndex, chunkIndex](DiffEditorController::PatchOptions options,
                                                        const DiffEditor::ChunkSelection &selection) {
            options |= DiffEditorController::AddPrefix;
            const QString patch = makePatch(fileIndex, chunkIndex, selection, options);
            if (m_amendIndex.isEmpty()) {
                stage(this, patch, options & Revert);
                return;
            }
            if (!m_amendIndex.exists() || patch.isEmpty() || isReloading())
                return;
            const TemporaryPatchFile patchFile(patch);
            if (patchFile.filePath().isEmpty())
                return;
            QStringList args = {"apply", "--cached", "--whitespace=nowarn"};
            if (options & Revert)
                args << "--reverse";
            const auto result = gitClient().runWithIndex(
                workingDirectory(), m_amendIndex, args << patchFile.filePath().nativePath());
            if (result.result() == ProcessResult::FinishedWithSuccess) {
                requestReload();
                emit amendIndexChanged();
            } else {
                VcsOutputWindow::appendError(workingDirectory(), result.cleanedStdErr());
            }
        };

        QAction *stageChunkAction = menu->addAction(Tr::tr("Stage Chunk"));
        connect(stageChunkAction, &QAction::triggered, this, [stageChunk] {
            stageChunk(DiffEditorController::NoOption, {});
        });
        QAction *stageLinesAction = menu->addAction(Tr::tr("Stage Selection (%n Lines)", "",
                                                           selection.selectedRowsCount()));
        connect(stageLinesAction, &QAction::triggered,  this, [stageChunk, selection] {
            stageChunk(DiffEditorController::NoOption, selection);
        });
        QAction *unstageChunkAction = menu->addAction(Tr::tr("Unstage Chunk"));
        connect(unstageChunkAction, &QAction::triggered, this, [stageChunk] {
            stageChunk(DiffEditorController::Revert, {});
        });
        QAction *unstageLinesAction = menu->addAction(Tr::tr("Unstage Selection (%n Lines)", "",
                                                             selection.selectedRowsCount()));
        connect(unstageLinesAction, &QAction::triggered, this, [stageChunk, selection] {
            stageChunk(DiffEditorController::Revert, selection);
        });

        if (!m_amendIndex.isEmpty()) {
            stageChunkAction->setVisible(!m_amendDiffIsStaged);
            stageLinesAction->setVisible(!m_amendDiffIsStaged);
            unstageChunkAction->setVisible(m_amendDiffIsStaged);
            unstageLinesAction->setVisible(m_amendDiffIsStaged);
        }
        if (selection.isNull()) {
            stageLinesAction->setVisible(false);
            unstageLinesAction->setVisible(false);
        }
        if (amendIndexUnavailable() || !chunkExists(fileIndex, chunkIndex)) {
            stageChunkAction->setEnabled(false);
            stageLinesAction->setEnabled(false);
            unstageChunkAction->setEnabled(false);
            unstageLinesAction->setEnabled(false);
        }
    }

    FilePath m_amendIndex;
    bool m_amendDiffIsStaged = false;
};

class GitDiffEditorController : public GitBaseDiffEditorController
{
public:
    explicit GitDiffEditorController(IDocument *document,
                                     const QString &leftCommit,
                                     const QString &rightCommit,
                                     const QStringList &extraArgs);
private:
    QString revisionForSide(DiffSide side) const override
    {
        return side == LeftSide ? m_effectiveLeftCommit : m_effectiveRightCommit;
    }

    bool usesWorkingTreeForSide(DiffSide side) const override
    {
        return side == RightSide && m_rightIsWorkingTree;
    }

    QStringList diffArgs(const QString &leftCommit, const QString &rightCommit,
                         const QStringList &extraArgs)
    {
        QStringList res = {"diff"};
        if (!leftCommit.isEmpty())
            res << leftCommit;

        // This is workaround for lack of support for merge commits and resolving conflicts,
        // we compare the current state of working tree to the HEAD of current branch
        // instead of showing unsupported combined diff format.
        auto fixRightCommit = [this](const QString &commit) {
            if (!commit.isEmpty() || isAmendDiff())
                return commit;
            if (gitClient().checkCommandInProgress(workingDirectory()) == GitClient::NoCommand)
                return QString();
            return QString(HEAD);
        };
        m_effectiveRightCommit = fixRightCommit(rightCommit);
        if (!m_effectiveRightCommit.isEmpty())
            res << m_effectiveRightCommit;
        m_effectiveLeftCommit = leftCommit;
        if (leftCommit.isEmpty()) {
            m_effectiveLeftCommit = m_effectiveRightCommit;
            m_effectiveRightCommit.clear();
        }
        m_rightIsWorkingTree = m_effectiveRightCommit.isEmpty()
                               && !extraArgs.contains("--cached");

        res << extraArgs;
        return res;
    }

    QString m_effectiveLeftCommit;
    QString m_effectiveRightCommit;
    bool m_rightIsWorkingTree = false;
};

GitDiffEditorController::GitDiffEditorController(IDocument *document,
                                                 const QString &leftCommit,
                                                 const QString &rightCommit,
                                                 const QStringList &extraArgs)
    : GitBaseDiffEditorController(document)
{
    m_effectiveLeftCommit = leftCommit;
    const Storage<QString> diffInputStorage;

    const auto onDiffSetup = [this, leftCommit, rightCommit, extraArgs](Process &process) {
        if (amendIndexUnavailable()) {
            VcsOutputWindow::appendError(workingDirectory(), Tr::tr("The amend editor was closed."));
            return SetupResult::StopWithError;
        }
        process.setEncoding(VcsBaseEditor::getEncoding(workingDirectory(), {}));
        setupCommand(process, {addConfigurationArguments(diffArgs(leftCommit, rightCommit, extraArgs))});
        VcsOutputWindow::appendCommand(process);
        return SetupResult::Continue;
    };
    const auto onDiffDone = [diffInputStorage](const Process &process) {
        if (process.result() == ProcessResult::FinishedWithSuccess)
            *diffInputStorage = process.cleanedStdOut();
        else
            VcsOutputWindow::appendError(process.workingDirectory(), process.cleanedStdErr());
    };

    const Group root {
        diffInputStorage,
        ProcessTask(onDiffSetup, onDiffDone),
        postProcessTask(diffInputStorage)
    };
    setReloadRecipe(root);
}

GitBaseDiffEditorController::GitBaseDiffEditorController(IDocument *document)
    : VcsBaseDiffEditorController(document)
{
    setDisplayName("Git Diff");
    setDiffAlgorithmEnabled(true);
}

DiffEditor::DescriptionEditorProvider
GitBaseDiffEditorController::descriptionEditorProvider() const
{
    const FilePath source = workingDirectory();
    VcsBaseDescriptionEditorParameters parameters;
    parameters.source = source;
    parameters.changeUnderCursor = [](const QTextCursor &cursor) {
        QTextCursor word = cursor;
        word.select(QTextCursor::WordUnderCursor);
        if (!word.hasSelection())
            return QString();

        static const QRegularExpression hashPattern(
            QRegularExpression::anchoredPattern("[a-f0-9]{7,40}"));
        const QString change = word.selectedText();
        return hashPattern.match(change).hasMatch() ? change : QString();
    };
    parameters.isValidRevision = [](const QString &revision) {
        return gitClient().isValidRevision(revision);
    };
    parameters.addChangeActions = [source](QMenu *menu, const QString &change, int line) {
        GitClient::addChangeActions(menu, source, change, line);
    };
    parameters.describe = [](const FilePath &source, const QString &change) {
        gitClient().show(source, change);
    };
    DescriptionEditorProvider provider = createVcsBaseDescriptionEditorProvider(parameters);
    provider.create = [parameters](QWidget *parent) {
        auto *editor = new VcsBaseDescriptionEditorWidget(parameters, parent);
        editor->textDocument()->resetSyntaxHighlighter([] {
            auto *highlighter = new GitLogHighlighter;
            highlighter->setEnabled(false);
            return highlighter;
        });
        return editor;
    };
    return provider;
}

///////////////////////////////

QStringList GitBaseDiffEditorController::addConfigurationArguments(const QStringList &args) const
{
    QTC_ASSERT(!args.isEmpty(), return args);

    QStringList realArgs = {
        "-c",
        "diff.color=false",
        args.at(0),
        "-m", // show diff against parents instead of merge commits
        "-M", "-C", // Detect renames and copies
        "--first-parent" // show only first parent
    };
    if (ignoreWhitespace())
        realArgs << "--ignore-space-change";
    switch (diffAlgorithm()) {
    case Utils::Differ::Default: break;
    case Utils::Differ::Histogram: realArgs << "--histogram"; break;
    case Utils::Differ::Patience: realArgs << "--patience"; break;
    case Utils::Differ::Myers: realArgs << "--diff-algorithm=myers"; break;
    }
    realArgs << "--unified=" + QString::number(contextLineCount())
             << "--src-prefix=a/" << "--dst-prefix=b/" << args.mid(1);

    return realArgs;
}

class FileListDiffController : public GitBaseDiffEditorController
{
public:
    FileListDiffController(IDocument *document, const QStringList &stagedFiles,
                           const QStringList &unstagedFiles);
};

FileListDiffController::FileListDiffController(IDocument *document, const QStringList &stagedFiles,
                                               const QStringList &unstagedFiles)
        : GitBaseDiffEditorController(document)
{
    struct DiffStorage {
        QString m_stagedOutput;
        QString m_unstagedOutput;
    };

    const Storage<DiffStorage> storage;
    const Storage<QString> diffInputStorage;

    const auto onStagedSetup = [this, stagedFiles](Process &process) {
        if (stagedFiles.isEmpty())
            return SetupResult::StopWithError;
        process.setEncoding(VcsBaseEditor::getEncoding(workingDirectory(), stagedFiles));
        setupCommand(process, addConfigurationArguments(
                              QStringList({"diff", "--cached", "--"}) + stagedFiles));
        VcsOutputWindow::appendCommand(process);
        return SetupResult::Continue;
    };
    const auto onStagedDone = [storage](const Process &process) {
        storage->m_stagedOutput = process.cleanedStdOut();
    };

    const auto onUnstagedSetup = [this, unstagedFiles](Process &process) {
        if (unstagedFiles.isEmpty())
            return SetupResult::StopWithError;
        process.setEncoding(VcsBaseEditor::getEncoding(workingDirectory(), unstagedFiles));
        setupCommand(process, addConfigurationArguments(
                              QStringList({"diff", "--"}) + unstagedFiles));
        VcsOutputWindow::appendCommand(process);
        return SetupResult::Continue;
    };
    const auto onUnstagedDone = [storage](const Process &process) {
        storage->m_unstagedOutput = process.cleanedStdOut();
    };

    const auto onDone = [storage, diffInputStorage] {
        *diffInputStorage = storage->m_stagedOutput + storage->m_unstagedOutput;
    };

    const Group root {
        storage,
        diffInputStorage,
        Group {
            parallel,
            continueOnSuccess,
            ProcessTask(onStagedSetup, onStagedDone, CallDoneFlag::OnSuccess),
            ProcessTask(onUnstagedSetup, onUnstagedDone, CallDoneFlag::OnSuccess),
            onGroupDone(onDone, CallDoneFlag::OnSuccess)
        },
        postProcessTask(diffInputStorage)
    };
    setReloadRecipe(root);
}

class ShowController : public GitBaseDiffEditorController
{
    Q_OBJECT

public:
    ShowController(IDocument *document, const QString &id);

signals:
    void parentsChanged();
    void parentIndexChanged(int index);

private:
    QAction *createToolBarAction(QObject *parent) override;

    QString revisionForSide(DiffSide side) const override
    {
        if (side == RightSide)
            return m_revision.isEmpty() ? m_id : m_revision;
        return m_revision.isEmpty() ? m_id + '^' : m_parents.value(m_parentIndex);
    }

    void resolveCurrentLine(const QString &filePath,
                            int originalLineNumber,
                            const std::function<void(const QString &, int)> &callback) override
    {
        gitClient().resolveLine(workingDirectory(), filePath, originalLineNumber,
                                revisionForSide(RightSide), callback);
    }

    QString m_id;
    QString m_revision;
    QStringList m_parents;
    int m_parentIndex = 0;
    QString m_description;
    bool m_diffOnlyReload = false;
};

QAction *ShowController::createToolBarAction(QObject *parent)
{
    auto *action = new QWidgetAction(parent);
    auto *combo = new QComboBox;
    action->setDefaultWidget(combo);
    combo->setObjectName("GitShowMergeParent");
    combo->setToolTip(Tr::tr("Select the merge parent to compare against."));
    const auto update = [this, combo, action] {
        const QSignalBlocker blocker(combo);
        combo->clear();
        const bool isMerge = m_parents.size() > 1;
        if (isMerge) {
            for (int i = 0; i < m_parents.size(); ++i)
                combo->addItem(Tr::tr("Parent %1 (%2)").arg(i + 1).arg(m_parents.at(i).left(8)));
            combo->setCurrentIndex(m_parentIndex);
        }
        action->setVisible(isMerge);
    };
    combo->setEnabled(!isReloading());
    connect(document(), &IDocument::aboutToReload, combo, [combo] { combo->setEnabled(false); });
    connect(document(), &IDocument::reloadFinished, combo, [combo](bool success) {
        combo->setEnabled(success);
    });
    connect(this, &ShowController::parentsChanged, combo, update);
    connect(this, &ShowController::parentIndexChanged, combo, [combo](int index) {
        const QSignalBlocker blocker(combo);
        combo->setCurrentIndex(index);
    });
    connect(combo, &QComboBox::currentIndexChanged, this, [this, combo](int index) {
        if (!combo->isEnabled() || index < 0 || index == m_parentIndex)
            return;
        m_parentIndex = index;
        emit parentIndexChanged(index);
        m_diffOnlyReload = true;
        requestReload();
    });
    update();
    return action;
}

ShowController::ShowController(IDocument *document, const QString &id)
    : GitBaseDiffEditorController(document),
      m_id(id)
{
    setDisplayName("Git Show");
    setAnsiEnabled(true);
    static const QString busyMessage = Tr::tr("<resolving>");
    const QColor color = QColor::fromString(GitClient::styleColorName(TextEditor::C_LOG_DECORATION));
    const QString decorateColor = AnsiEscapeCodeHandler::ansiFromColor(color);
    const QString noColor = AnsiEscapeCodeHandler::noColor();

    struct ReloadStorage {
        bool diffOnly = false;
        bool postProcessDescription = false;

        QString objectId;
        TextEncoding encoding;
        QString header;
        QString body;
        QString branches;
        QString precedes;
        QStringList follows;
    };

    const Storage<ReloadStorage> storage;

    const auto updateDescription = [this, decorateColor, noColor](const ReloadStorage &storage) {
        QString desc = storage.header;
        if (!storage.branches.isEmpty())
            desc.append(BRANCHES_PREFIX + storage.branches + '\n');
        if (!storage.precedes.isEmpty())
            desc.append("Precedes: " + decorateColor + storage.precedes + noColor + '\n');
        QStringList follows;
        for (const QString &str : storage.follows) {
            if (!str.isEmpty())
                follows.append(str);
        }
        if (!follows.isEmpty())
            desc.append("Follows: " + decorateColor + follows.join(", ") + noColor + '\n');
        desc.append('\n' + storage.body);
        setDescription(desc);
    };

    const auto onEncodingSetup = [this](Process &process) {
        setupCommand(process, {"config", gitCommitEncoding});
        setDescription(Tr::tr("Waiting for data..."));
    };
    const auto onEncodingDone = [storage](const Process &process) {
        ReloadStorage *data = storage.activeStorage();
        const QString codecName = process.cleanedStdOut();
        if (codecName.isEmpty())
            data->encoding = gitClient().defaultCommitEncoding();
        else
            data->encoding = TextEncoding(codecName.toUtf8());
        return DoneResult::Success;
    };

    const auto onDescriptionSetup = [this, storage](Process &process) {
        process.setEncoding(storage.activeStorage()->encoding);
        const ColorNames colors = GitClient::colorNames();

        const QString showFormat = QStringLiteral(
                                    "--pretty=format:"
                                    "commit %C(%1)%H%Creset%C(%2)% d%Creset%n"
                                    "Author: %C(%3)%aN <%aE>%Creset, %C(%4)%ad (%ar)%Creset%n"
                                    "Committer: %C(%3)%cN <%cE>%Creset, %C(%4)%cd (%cr)%Creset%n"
                                    "%n%C(%5)%s%Creset%n%n%b"
                                    ).arg(colors.hash, colors.decoration, colors.author,
                                          colors.date, colors.subject);
        setupCommand(process, {"show", "-s", colorOption, showFormat, storage->objectId});
        VcsOutputWindow::appendCommand(process);
    };
    const auto onDescriptionDone = [this, storage, updateDescription](const Process &process) {
        ReloadStorage *data = storage.activeStorage();
        const QString output = process.cleanedStdOut();
        data->postProcessDescription = output.startsWith("commit ");
        if (!data->postProcessDescription) {
            setDescription(output);
            return;
        }
        const int lastHeaderLine = output.indexOf("\n\n") + 1;
        data->header = output.left(lastHeaderLine);
        data->body = output.mid(lastHeaderLine + 1);
        updateDescription(*data);
    };

    const auto reportLookupFailure = [this](const QString &reason) {
        m_revision.clear();
        m_parents.clear();
        m_parentIndex = 0;
        emit parentsChanged();
        VcsOutputWindow::appendError(workingDirectory(), reason);
    };
    // Keep the object ID as well as the peeled commit so Git Show can still describe annotated tags.
    const auto onRevisionSetup = [this, storage, id](Process &process) {
        if (storage->diffOnly)
            return SetupResult::StopWithSuccess;
        setupCommand(process, {"rev-parse", "--verify", "--end-of-options", id});
        return SetupResult::Continue;
    };
    const auto onRevisionDone = [this, storage, reportLookupFailure](const Process &process,
                                                                    DoneWith result) {
        storage->objectId = process.cleanedStdOut().trimmed();
        if (result != DoneWith::Success || storage->objectId.isEmpty()) {
            if (result != DoneWith::Cancel)
                reportLookupFailure(Tr::tr("Cannot resolve revision %1.").arg(m_id));
            return DoneResult::Error;
        }
        return DoneResult::Success;
    };
    const auto onParentRevsSetup = [this, storage](Process &process) {
        if (storage->diffOnly)
            return SetupResult::StopWithSuccess;
        setupCommand(process, {"rev-list", noColorOption, "--parents", "--max-count=1",
                               storage->objectId});
        VcsOutputWindow::appendCommand(process);
        return SetupResult::Continue;
    };
    const auto onParentRevsDone = [this, reportLookupFailure](const Process &process, DoneWith result) {
        QStringList parents = process.cleanedStdOut().trimmed().split(' ', Qt::SkipEmptyParts);
        if (result != DoneWith::Success || parents.isEmpty()) {
            if (result != DoneWith::Cancel)
                reportLookupFailure(Tr::tr("Cannot read the parents of %1.").arg(m_id));
            return DoneResult::Error;
        }
        m_revision = parents.takeFirst();
        if (parents != m_parents) {
            m_parents = parents;
            if (m_parentIndex >= m_parents.size())
                m_parentIndex = 0;
            emit parentsChanged();
        }
        return DoneResult::Success;
    };

    const auto descriptionDetailsSetup = [storage] {
        if (!storage->postProcessDescription)
            return SetupResult::StopWithSuccess;
        return SetupResult::Continue;
    };

    const auto onBranchesSetup = [this, storage](Process &process) {
        storage->branches = busyMessage;
        const QString branchesFormat = QStringLiteral(
                                           "--format="
                                           "%(if:equals=refs/remotes)%(refname:rstrip=-2)%(then)"
                                             "%(refname:lstrip=1)"
                                           "%(else)"
                                             "%(refname:lstrip=2)"
                                           "%(end)"
            );
        setupCommand(process, {"branch", noColorOption, "-a", branchesFormat,
                               "--contains", m_revision});
        VcsOutputWindow::appendCommand(process);
    };
    const auto onBranchesDone = [storage, updateDescription, decorateColor, noColor](
                                    const Process &process, DoneWith result) {
        ReloadStorage *data = storage.activeStorage();
        data->branches.clear();
        if (result == DoneWith::Success) {
            const QString remotePrefix = "remotes/";
            const QString localPrefix = "<Local>";
            const int prefixLength = remotePrefix.size();
            QStringList branches;
            QString previousRemote = localPrefix;
            bool first = true;
            const QStringList branchList = process.cleanedStdOut().split('\n');
            for (const QString &branch : branchList) {
                if (branch.isEmpty())
                    continue;
                if (branch.startsWith(remotePrefix)) {
                    const int nextSlash = branch.indexOf('/', prefixLength);
                    if (nextSlash < 0)
                        continue;
                    const QString remote = branch.mid(prefixLength, nextSlash - prefixLength);
                    if (remote != previousRemote) {
                        data->branches += decorateColor + branchesDisplay(previousRemote, &branches, &first)
                                            + noColor + '\n';
                        branches.clear();
                        previousRemote = remote;
                    }
                    branches << branch.mid(nextSlash + 1);
                } else {
                    branches << branch;
                }
            }
            if (branches.isEmpty()) {
                if (previousRemote == localPrefix)
                    data->branches += decorateColor + Tr::tr("<None>") + noColor;
            } else {
                data->branches += decorateColor + branchesDisplay(previousRemote, &branches, &first)
                                    + noColor;
            }
            data->branches = data->branches.trimmed();
        }
        updateDescription(*data);
    };

    const auto onPrecedesSetup = [this, storage](Process &process) {
        storage->precedes = busyMessage;
        setupCommand(process, {"describe", "--contains", m_revision});
        VcsOutputWindow::appendCommand(process);
    };
    const auto onPrecedesDone = [storage, updateDescription](const Process &process, DoneWith result) {
        ReloadStorage *data = storage.activeStorage();
        data->precedes.clear();
        if (result == DoneWith::Success) {
            data->precedes = process.cleanedStdOut().trimmed();
            const int tilde = data->precedes.indexOf('~');
            if (tilde != -1)
                data->precedes.truncate(tilde);
            if (data->precedes.endsWith("^0"))
                data->precedes.chop(2);
        }
        updateDescription(*data);
    };

    const auto onFollowsSetup = [this, storage, updateDescription](QTaskTree &taskTree) {
        ReloadStorage *data = storage.activeStorage();
        const QStringList parents = m_parents;
        data->follows = {busyMessage};
        data->follows.resize(parents.size());

        const ListIterator iterator(parents);
        const auto onFollowSetup = [this, iterator](Process &process) {
            setupCommand(process, {"describe", "--tags", "--abbrev=0", *iterator});
            VcsOutputWindow::appendCommand(process);
        };
        const auto onFollowDone = [data, updateDescription, iterator](const Process &process) {
            data->follows[iterator.iteration()] = process.cleanedStdOut().trimmed();
            updateDescription(*data);
        };

        const auto onDone = [data, updateDescription] {
            data->follows.clear();
            updateDescription(*data);
        };

        const Group recipe = For (iterator) >> Do {
            parallel,
            continueOnSuccess,
            ProcessTask(onFollowSetup, onFollowDone, CallDoneFlag::OnSuccess),
            onGroupDone(onDone, CallDoneFlag::OnError)
        };
        taskTree.setRecipe(recipe);
    };

    const auto onDiffSetup = [this](Process &process) {
        process.setEncoding(VcsBaseEditor::getEncoding(workingDirectory(), {}));
        const QStringList arguments = m_parents.size() > 1
            ? QStringList{"diff", noColorOption, m_parents.at(m_parentIndex), m_revision, "--"}
            : QStringList{"show", "--format=format:", noColorOption, decorateOption, m_revision};
        setupCommand(process, addConfigurationArguments(arguments));
        VcsOutputWindow::appendCommand(process);
    };
    const Storage<QString> diffInputStorage;
    const auto onDiffDone = [diffInputStorage](const Process &process) {
        *diffInputStorage = process.cleanedStdOut();
    };

    const auto onRootSetup = [this, storage] {
        setStartupFile(VcsBase::source(this->document()).path());
        // Switching the merge parent changes only the diff, keep the description.
        storage->diffOnly = std::exchange(m_diffOnlyReload, false) && !m_description.isEmpty();
        if (storage->diffOnly)
            setDescription(m_description);
        else
            m_description.clear();
    };
    const auto onRootDone = [this, storage](DoneWith result) {
        if (result == DoneWith::Success && !storage->diffOnly)
            m_description = description();
    };
    const auto onDescriptionGroupSetup = [storage] {
        return storage->diffOnly ? SetupResult::StopWithSuccess : SetupResult::Continue;
    };

    const Group root {
        storage,
        onGroupSetup(onRootSetup),
        onGroupDone(onRootDone),
        ProcessTask(onRevisionSetup, onRevisionDone),
        ProcessTask(onParentRevsSetup, onParentRevsDone),
        Group {
            parallel,
            continueOnError,
            Group {
                onGroupSetup(onDescriptionGroupSetup),
                ProcessTask(onEncodingSetup, onEncodingDone),
                ProcessTask(onDescriptionSetup, onDescriptionDone, CallDoneFlag::OnSuccess),
                Group {
                    parallel,
                    finishAllAndSuccess,
                    onGroupSetup(descriptionDetailsSetup),
                    ProcessTask(onBranchesSetup, onBranchesDone),
                    ProcessTask(onPrecedesSetup, onPrecedesDone),
                    QTaskTreeTask(onFollowsSetup)
                }
            },
            Group {
                diffInputStorage,
                ProcessTask(onDiffSetup, onDiffDone, CallDoneFlag::OnSuccess),
                postProcessTask(diffInputStorage)
            }
        }
    };
    setReloadRecipe(root);
}

///////////////////////////////

class GitBlameConfig : public VcsBaseEditorConfig
{
public:
    explicit GitBlameConfig(TextEditor::TextEditorWidget *editor)
        : VcsBaseEditorConfig(editor)
    {
        auto *syntax = new QAction(Tr::tr("Syntax"), this);
        syntax->setObjectName("GitBlameSyntaxHighlighting");
        syntax->setToolTip(Tr::tr("Highlight source code syntax in the blame output."));
        syntax->setCheckable(true);
        auto &setting = settings().blameSyntaxHighlighting;
        syntax->setChecked(setting());
        connect(syntax, &QAction::triggered, syntax, [&setting](bool checked) {
            setting.setValue(checked);
            settings().writeSettings();
        });
        connect(&setting, &BaseAspect::changed, syntax, [syntax, &setting] {
            syntax->setChecked(setting());
        });
        addAction(syntax);

        mapSetting(addToggleButton(QString(), Tr::tr("Omit Path"),
                                   Tr::tr("Hide the file path of a change from the output.")),
                   &settings().omitAnnotationPath);
        mapSetting(addToggleButton(QString(), Tr::tr("Omit Author"),
                                   Tr::tr("Hide the author of a change from the output.")),
                   &settings().omitAnnotationAuthor);
        mapSetting(addToggleButton(QString(), Tr::tr("Omit Date"),
                                   Tr::tr("Hide the date of a change from the output.")),
                   &settings().omitAnnotationDate);
        mapSetting(addToggleButton("-w", Tr::tr("Ignore Whitespace"),
                                   Tr::tr("Ignore whitespace only changes.")),
                   &settings().ignoreSpaceChangesInBlame);

        const QList<ChoiceItem> logChoices = {
            ChoiceItem(Tr::tr("No Move Detection"), ""),
            ChoiceItem(Tr::tr("Detect Moves Within File"), "-M"),
            ChoiceItem(Tr::tr("Detect Moves Between Files"), "-M -C"),
            ChoiceItem(Tr::tr("Detect Moves and Copies Between Files"), "-M -C -C")
        };
        mapSetting(addChoices(Tr::tr("Move detection"), {}, logChoices),
                   &settings().blameMoveDetection);

        addReloadButton();
    }
};

class GitBaseConfig : public VcsBaseEditorConfig
{
public:
    GitBaseConfig(GitEditorWidget *editor)
        : VcsBaseEditorConfig(editor)
    {
        QAction *patienceAction = addToggleButton("--patience", Tr::tr("Patience"),
            Tr::tr("Use the patience algorithm for calculating the differences."));
        mapSetting(patienceAction, &settings().diffPatience);
        QAction *ignoreWSAction = addToggleButton("--ignore-space-change", Tr::tr("Ignore Whitespace"),
                                           Tr::tr("Ignore whitespace only changes."));
        mapSetting(ignoreWSAction, &settings().ignoreSpaceChangesInDiff);

        QAction *diffButton = addToggleButton(patchOption, Tr::tr("Diff"),
                                              Tr::tr("Show difference."));
        mapSetting(diffButton, &settings().logDiff);
        connect(diffButton, &QAction::toggled, patienceAction, &QAction::setVisible);
        connect(diffButton, &QAction::toggled, ignoreWSAction, &QAction::setVisible);
        patienceAction->setVisible(diffButton->isChecked());
        ignoreWSAction->setVisible(diffButton->isChecked());
        auto filterAction = new QAction(Tr::tr("Filter"), this);
        filterAction->setToolTip(Tr::tr("Filter commits by message or content."));
        filterAction->setCheckable(true);
        connect(filterAction, &QAction::toggled, editor, &GitEditorWidget::toggleFilters);
        addAction(filterAction);
    }
};

class GitLogConfig : public GitBaseConfig
{
public:
    GitLogConfig(bool fileRelated, GitEditorWidget *editor)
        : GitBaseConfig(editor)
    {
        QAction *allBranchesButton = addToggleButton(
            QStringList{allBranchesOption},
            Tr::tr("All", "All branches"),
            Tr::tr("Show log for all local branches."));
        mapSetting(allBranchesButton, &settings().allBranches);
        QAction *firstParentButton =
                addToggleButton({"-m", "--first-parent"},
                                Tr::tr("First Parent"),
                                Tr::tr("Follow only the first parent on merge commits."));
        mapSetting(firstParentButton, &settings().firstParent);
        QAction *graphButton = addToggleButton(graphArguments(), Tr::tr("Graph"),
                                               Tr::tr("Show textual graph log."));
        mapSetting(graphButton, &settings().graphLog);

        if (fileRelated) {
            QAction *followButton = addToggleButton(
                        followOption, Tr::tr("Follow"),
                        Tr::tr("Show log also for previous names of the file."));
            mapSetting(followButton, &settings().followRenames);
        }

        addReloadButton();
    }

    QStringList graphArguments() const
    {
        const ColorNames colors = GitClient::colorNames();
        const QString formatArg = QStringLiteral(
                    "--pretty=format:"
                    "%C(%1)%h%Creset "
                    "%C(%2)%d%Creset "
                    "%C(%3)%aN%Creset "
                    "%C(%4)%s%Creset "
                    "%C(%5)%ci%Creset"
                    ).arg(colors.hash, colors.decoration, colors.author, colors.subject, colors.date);
        return {graphOption, "--oneline", "--topo-order", formatArg};
    }
};

class GitRefLogConfig : public GitBaseConfig
{
public:
    explicit GitRefLogConfig(GitEditorWidget *editor)
        : GitBaseConfig(editor)
    {
        QAction *showDateButton =
                addToggleButton("--date=iso",
                                Tr::tr("Show Date"),
                                Tr::tr("Show date instead of sequence."));
        mapSetting(showDateButton, &settings().refLogShowDate);

        addReloadButton();
    }
};

static void handleConflictResponse(const VcsBase::CommandResult &result,
                                   const FilePath &workingDirectory,
                                   const QString &abortCommand = {})
{
    const bool success = result.result() == ProcessResult::FinishedWithSuccess;
    const QString stdOutData = success ? QString() : result.cleanedStdOut();
    const QString stdErrData = success ? QString() : result.cleanedStdErr();
    static const QRegularExpression patchFailedRE("Patch failed at ([^\\n]*)");
    static const QRegularExpression conflictedFilesRE("Merge conflict in ([^\\n]*)");
    static const QRegularExpression couldNotApplyRE("[Cc]ould not (?:apply|revert) ([^\\n]*)");
    QString commit;
    QStringList files;

    const QRegularExpressionMatch outMatch = patchFailedRE.match(stdOutData);
    if (outMatch.hasMatch())
        commit = outMatch.captured(1);
    QRegularExpressionMatchIterator it = conflictedFilesRE.globalMatch(stdOutData);
    while (it.hasNext())
        files.append(it.next().captured(1));
    const QRegularExpressionMatch errMatch = couldNotApplyRE.match(stdErrData);
    if (errMatch.hasMatch())
        commit = errMatch.captured(1);

    if (commit.isEmpty() && files.isEmpty()) {
        if (gitClient().checkCommandInProgress(workingDirectory) == GitClient::NoCommand)
            gitClient().endStashScope(workingDirectory);
    } else {
        gitClient().handleMergeConflicts(workingDirectory, commit, files, abortCommand);
    }
}

class GitProgressParser
{
public:
    void operator()(QFutureInterface<void> &fi, const QString &inputText) const {
        const QRegularExpressionMatch match = m_progressExp.match(inputText);
        if (match.hasMatch()) {
            fi.setProgressRange(0, match.captured(2).toInt());
            fi.setProgressValue(match.captured(1).toInt());
        }
    }

private:
    const QRegularExpression m_progressExp{"\\((\\d+)/(\\d+)\\)"}; // e.g. Rebasing (7/42)
};

static inline QString msgRepositoryNotFound(const FilePath &dir)
{
    return Tr::tr("Cannot determine the repository for \"%1\".").arg(dir.toUserOutput());
}

static inline QString msgParseFilesFailed()
{
    return  Tr::tr("Cannot parse the file output.");
}

static QString msgCannotLaunch(const FilePath &binary)
{
    return Tr::tr("Cannot launch \"%1\".").arg(binary.toUserOutput());
}

static inline void msgCannotRun(const FilePath &workingDirectory, const QString &message,
                                QString *errorMessage)
{
    if (errorMessage)
        *errorMessage = message;
    else
        VcsOutputWindow::appendError(workingDirectory, message);
}

static inline void msgCannotRun(const QStringList &args, const FilePath &workingDirectory,
                                const QString &error, QString *errorMessage)
{
    const QString message = Tr::tr("Cannot run \"%1\" in \"%2\": %3")
            .arg("git " + args.join(' '),
                 workingDirectory.toUserOutput(),
                 error);

    msgCannotRun(workingDirectory, message, errorMessage);
}

// ---------------- GitClient

GitClient &gitClient()
{
    static GuardedObject<GitClient> client;
    return client;
}

GitClient::GitClient()
    : VcsBase::VcsBaseClientImpl(&Internal::settings())
{
    m_gitQtcEditor = QString::fromLatin1("\"%1\" -client -block -pid %2")
            .arg(QCoreApplication::applicationFilePath())
            .arg(QCoreApplication::applicationPid());

    connect(&m_timer, &QTimer::timeout, this, &GitClient::updateModificationInfos);

    auto setInterval = [this] {
        const int seconds = VcsBase::Internal::commonSettings().vcsShowStatusInterval();
        m_timer.setInterval(std::chrono::seconds(seconds));
    };

    setInterval();
    m_timer.setSingleShot(true);

    if (VcsBase::Internal::commonSettings().vcsShowStatus())
        m_timer.start();

    connect(&VcsBase::Internal::commonSettings().vcsShowStatus, &Utils::BaseAspect::changed,
            this, [this] {
        if (VcsBase::Internal::commonSettings().vcsShowStatus())
            m_timer.start();
        else
            m_timer.stop();

        for (const FilePath &path : std::as_const(m_monitoredPaths))
            VcsManager::emitClearFileState(path);
    });
    connect(&VcsBase::Internal::commonSettings().vcsShowStatusInterval, &Utils::BaseAspect::changed,
            this, setInterval);
    connect(qApp, &QApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (!VcsBase::Internal::commonSettings().vcsShowStatus())
            return;

        if (state == Qt::ApplicationActive)
            updateModificationInfos();
    });
}

GitClient::~GitClient() = default;

/**
 * Returns a list with old and new name from \a pattern in git move format "foo -> bar".
 *
 * @return A two element QStringList containing old and new name.
 * In case of error, the list contains only one element.
 */
QStringList GitClient::splitRenamedFilePattern(const QString &pattern) const
{
    return pattern.split(" -> ");
}

GitSettings &GitClient::settings()
{
    return Internal::settings();
}

FilePath GitClient::findRepositoryForDirectory(const FilePath &directory) const
{
    return VcsManager::findRepositoryForFiles(directory, {".git", ".git/config"});
}

FilePath GitClient::findGitDirForRepository(const FilePath &repositoryDir) const
{
    static QHash<FilePath, FilePath> repoDirCache;
    FilePath &res = repoDirCache[repositoryDir];
    if (!res.isEmpty())
        return res;

    QString output;
    synchronousRevParseCmd(repositoryDir, "--git-dir", &output);

    res = repositoryDir.resolvePath(output);
    return res;
}

FilePath GitClient::workingDirectoryForShow(const FilePath &workingDirectory) const
{
    // A rebase todo may be outside the work tree, for example in a submodule.
    // Do not let VcsManager resolve it to an enclosing superproject.
    const bool isRebaseDirectory = workingDirectory.fileName() == "rebase-apply"
                                   || workingDirectory.fileName() == "rebase-merge";
    if (isRebaseDirectory) {
        QString toplevel;
        QString ignored;
        if (synchronousRevParseCmd(workingDirectory, "--show-toplevel", &toplevel, &ignored))
            return workingDirectory.withNewPath(toplevel);

        // Android's repo tool stores Git metadata in <super>/.repo/projects/foo/bar.git
        // while the corresponding work tree is in <super>/foo/bar
        const QString repoProjects = "/.repo/projects/";
        const FilePath gitDirectory = workingDirectory.parentDir();
        QString path = gitDirectory.path();
        const qsizetype repoProjectsIndex = path.indexOf(repoProjects);
        if (repoProjectsIndex >= 0 && path.endsWith(".git")) {
            path.replace(repoProjectsIndex, repoProjects.size(), '/');
            path.chop(4);

            return gitDirectory.withNewPath(path);
        }
    }

    const FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    return repoDirectory.isEmpty() ? workingDirectory : repoDirectory;
}

bool GitClient::managesFile(const FilePath &workingDirectory, const QString &fileName) const
{
    const CommandResult result = vcsSynchronousExec(workingDirectory,
                                 {"ls-files", "--error-unmatch", fileName}, RunFlag::NoOutput);
    return result.result() == ProcessResult::FinishedWithSuccess;
}

FilePaths GitClient::unmanagedFiles(const FilePaths &filePaths) const
{
    QMap<FilePath, QStringList> filesForDir;
    for (const FilePath &fp : filePaths) {
        filesForDir[fp.parentDir()] << fp.fileName();
    }
    FilePaths res;
    for (auto it = filesForDir.begin(), end = filesForDir.end(); it != end; ++it) {
        const FilePath &dir = it.key();
        QStringList args({"ls-files", "-z"});
        args << it.value();
        const CommandResult result = vcsSynchronousExec(dir, args, RunFlag::NoOutput);
        if (result.result() != ProcessResult::FinishedWithSuccess)
            return filePaths;
        const auto toFullPath = [&dir](const QString &fileName) { return dir.pathAppended(fileName); };
        const QSet<FilePath> managedFilePaths = Utils::toSet(
            Utils::transform(result.cleanedStdOut().split(QChar('\0'), Qt::SkipEmptyParts), toFullPath));
        const FilePaths fullPaths = Utils::transform(it.value(), toFullPath);
        const FilePaths filtered = Utils::filtered(fullPaths, [&managedFilePaths](const FilePath &fp) {
            return !managedFilePaths.contains(fp);
        });
        res += filtered;
    }
    return res;
}

FilePaths GitClient::monitorDirectory(const Utils::FilePath &path, bool monitor)
{
    const FilePath directory = gitClient().findRepositoryForDirectory(path);
    if (directory.isEmpty())
        return {};

    FilePaths result;
    const bool monitored = m_monitoredPaths.contains(directory);
    if (monitor && !monitored) {
        m_monitoredPaths.insert(directory);
        result.append(directory);
    } else if (!monitor && monitored) {
        m_monitoredPaths.remove(directory);
        result.append(directory);
    } else {
        return {};
    }

    // Submodule management
    const FilePaths subPaths = submodulePaths(directory);
    for (const FilePath &subModule : subPaths) {
        result.append(subModule);
        if (monitor && !monitored)
            m_monitoredPaths.insert(subModule);
        else
            m_monitoredPaths.remove(subModule);
    }

    if (m_monitoredPaths.isEmpty())
        m_timer.stop();
    else if (VcsBase::Internal::commonSettings().vcsShowStatus())
        updateModificationInfos();

    return result;
}

void GitClient::updateModificationInfos()
{
    for (const FilePath &path : std::as_const(m_monitoredPaths))
        m_statusUpdateQueue.append(path);

    updateNextModificationInfo();
}

void GitClient::requestModificationUpdate(const Utils::FilePath &repository)
{
    if (repository.isEmpty())
        return;
    if (!m_statusUpdateQueue.contains(repository))
        m_statusUpdateQueue.append(repository);
    updateNextModificationInfo();
}

ParsedRepoStatus parsePorcelainStatus(const QString &output)
{
    using FileState = Core::VcsFileState;
    using Section = VcsBase::VcsFileStatus::Section;

    ParsedRepoStatus status;
    const QStringList res = output.split("\n", Qt::SkipEmptyParts);
    for (const QString &line : res) {
        if (line.size() <= 3)
            continue;

        static const QHash<QChar, FileState> gitStates {
                                                  {'M', FileState::Modified},
                                                  {'?', FileState::Untracked},
                                                  {'A', FileState::Added},
                                                  {'R', FileState::Renamed},
                                                  {'D', FileState::Deleted},
                                                  {'U', FileState::Unmerged},
                                                  };

        const QChar x = line.at(0);
        const QChar y = line.at(1);
        const FileState modification = std::max(gitStates.value(x, FileState::Unknown),
                                                gitStates.value(y, FileState::Unknown));

        if (modification == FileState::Unknown)
            continue;

        const QString filePath = line.mid(3).trimmed();

        // For renames ("R  old -> new") the file of interest is the new name.
        QString target = filePath;
        const int arrow = target.indexOf(" -> ");
        if (arrow != -1)
            target = target.mid(arrow + 4);
        if (target.size() >= 2 && target.startsWith('"') && target.endsWith('"'))
            target = target.mid(1, target.size() - 2);

        if (modification == FileState::Renamed)
            status.modifiedFiles.insert(target, modification);
        else
            status.modifiedFiles.insert(filePath, modification);

        if (x == '?') {
            status.fileStatus.append({target, FileState::Untracked, Section::Changed});
        } else if (x == 'U' || y == 'U' || (x == y && (x == 'A' || x == 'D'))) {
            status.fileStatus.append({target, FileState::Unmerged, Section::Conflicted});
        } else {
            const FileState stagedState = gitStates.value(x, FileState::Unknown);
            if (x != ' ' && stagedState != FileState::Unknown)
                status.fileStatus.append({target, stagedState, Section::Staged});
            const FileState unstagedState = gitStates.value(y, FileState::Unknown);
            if (y != ' ' && unstagedState != FileState::Unknown)
                status.fileStatus.append({target, unstagedState, Section::Changed});
        }
    }
    return status;
}

void GitClient::updateNextModificationInfo()
{
    if (qApp->applicationState() != Qt::ApplicationActive)
        return;

    if (m_statusUpdateQueue.isEmpty()) {
        if (VcsBase::Internal::commonSettings().vcsShowStatus())
            m_timer.start();
        return;
    }

    const FilePath path = m_statusUpdateQueue.dequeue();

    const auto command = [path, this](const CommandResult &result) {
        updateNextModificationInfo();

        // Do not overwrite the cached status on transient failures.
        if (result.result() != ProcessResult::FinishedWithSuccess)
            return;

        const ParsedRepoStatus parsed = parsePorcelainStatus(result.cleanedStdOut());

        // Only feed the file decoration registry for monitored repositories while
        // "Show VCS file status" is enabled; on-demand requests from the Changes
        // view must not start decorating files when the setting is off.
        if (m_monitoredPaths.contains(path)
            && VcsBase::Internal::commonSettings().vcsShowStatus()) {
            VcsManager::updateModifiedFiles(path, parsed.modifiedFiles);
        }
        updateRepositoryStatus(path, parsed.fileStatus);
    };
    // "=dirty" keeps content-dirty submodules out of the list (they appear as
    // nested repositories in the Changes view), but shows moved submodule
    // pointers, which are commit-relevant in this repository.
    enqueueCommand({path, {"status", "-s", "--porcelain", "--ignore-submodules=dirty"},
                    RunFlag::NoOutput, {}, {}, command});
}

TextEncoding GitClient::defaultCommitEncoding() const
{
    // Set default commit encoding to 'UTF-8', when it's not set,
    // to solve displaying error of commit log with non-latin characters.
    return TextEncoding::Utf8;
}

TextEncoding GitClient::encoding(GitClient::EncodingType encodingType, const FilePath &source) const
{
    auto encoding = [this](const FilePath &workingDirectory, const QString &configVar) {
        const QString codecName = readConfigValue(workingDirectory, configVar).trimmed();
        if (codecName.isEmpty())
            return defaultCommitEncoding();
        return TextEncoding(codecName.toUtf8());
    };

    switch (encodingType) {
    case EncodingSource:
        return source.isFile() ? VcsBaseEditor::getEncoding(source) : encoding(source, gitGuiEncoding);
    case EncodingLogOutput:
        return encoding(source, gitLogOutputEncoding);
    case EncodingCommit:
        return encoding(source, gitCommitEncoding);
    default:
        return {};
    }
}

void GitClient::requestReload(const QString &documentId, const FilePath &source,
                              const QString &title, const FilePath &workingDirectory,
                              std::function<GitBaseDiffEditorController *(IDocument *)> factory) const
{
    // Creating document might change the referenced source. Store a copy and use it.
    const FilePath sourceCopy = source;

    IDocument *document = DiffEditorController::findOrCreateDocument(documentId, title);
    QTC_ASSERT(document, return);
    GitBaseDiffEditorController *controller = factory(document);
    QTC_ASSERT(controller, return);
    controller->setVcsBinary(vcsBinary(workingDirectory));
    controller->setProcessEnvironment(processEnvironment(workingDirectory));
    controller->setWorkingDirectory(workingDirectory);

    VcsBase::setSource(document, sourceCopy);
    EditorManager::activateEditorForDocument(document);
    controller->requestReload();
}

/**
 * Returns \c true if \a filePath has all merge conflicts resolved.
 *
 * If the \a filePath still contains conflict markers, \c false is returned.
 */
bool GitClient::isConflictFree(const Utils::FilePath &workingDirectory,
                               const Utils::FilePath &filePath,
                               DiffMode diffMode) const
{
    QStringList args = {"-c", "core.whitespace=nowarn", "diff", "--check"};
    if (diffMode == GitClient::Staged)
        args.append("--cached");
    args.append(filePath.path());

    RunFlags flags = RunFlag::ShowStdOut;

    const CommandResult result = vcsSynchronousExec(workingDirectory, args, flags, vcsTimeoutS(),
                                                    encoding(EncodingLogOutput, workingDirectory));
    return result.result() == ProcessResult::FinishedWithSuccess;
}

static QString gitDocumentId(const QString &id, const Utils::FilePath &path = {})
{
    QString result = QLatin1String(Constants::GIT_PLUGIN) + id;
    if (!path.isEmpty())
        result += path.toUrlishString();
    return result;
}

void GitClient::diffFiles(const FilePath &workingDirectory,
                          const QStringList &unstagedFileNames,
                          const QStringList &stagedFileNames) const
{
    const QString documentId = gitDocumentId(".DiffFiles.", workingDirectory);
    requestReload(documentId,
                  workingDirectory, Tr::tr("Git Diff Files"), workingDirectory,
                  [stagedFileNames, unstagedFileNames](IDocument *doc) {
                      return new FileListDiffController(doc, stagedFileNames, unstagedFileNames);
                  });
}

// Use the first parent for merges and the repository's empty tree for root commits.
static Result<QString> amendBase(const FilePath &repository, const QString &commit)
{
    const CommandResult result = gitClient().vcsSynchronousExec(
        repository, {"cat-file", "commit", commit}, RunFlag::NoOutput);
    if (result.result() != ProcessResult::FinishedWithSuccess)
        return ResultError(result.cleanedStdErr());
    // Read the stored parent, even when a shallow boundary hides it from rev-list.
    const QByteArray header = result.rawStdOut();
    const qsizetype start = header.indexOf('\n') + 1;
    const QByteArrayView firstParent = QByteArrayView(header).sliced(start);
    const qsizetype end = firstParent.indexOf('\n');
    if (firstParent.startsWith("parent ") && end > 7)
        return QString::fromLatin1(firstParent.sliced(7, end - 7));

    return gitClient().emptyTreeId(repository);
}

Result<QString> GitClient::emptyTreeId(const FilePath &repository) const
{
    const CommandResult format = vcsSynchronousExec(
        repository, {"rev-parse", "--show-object-format"}, RunFlag::NoOutput);
    if (format.result() != ProcessResult::FinishedWithSuccess)
        return ResultError(format.cleanedStdErr());
    if (format.cleanedStdOut().trimmed() == "sha256")
        return QString("6ef19b41225c5369f1c104d45d8d85efa9b057b53b14b4b9b939dd74decc5321");
    return QString("4b825dc642cb6eb9a060e54bf8d69288fbee4904");
}

CommandResult GitClient::runWithIndex(const FilePath &repository, const FilePath &index,
                                      const QStringList &arguments) const
{
    auto environment = processEnvironment(repository);
    environment.set("GIT_INDEX_FILE", index.nativePath());
    return vcsRunBlocking({
        .runData = {{vcsBinary(repository), arguments}, repository, environment},
        .flags = RunFlag::NoOutput
    }, std::chrono::seconds(vcsTimeoutS()));
}

Result<AmendIndex> GitClient::createAmendIndex(const FilePath &repository, const QString &commit,
                                               const FilePath &index) const
{
    const Result<QString> base = amendBase(repository, commit);
    if (!base)
        return ResultError(base.error());
    const auto run = [&](const QStringList &args) {
        return vcsSynchronousExec(repository, args, RunFlag::NoOutput);
    };
    if (run({"cat-file", "-e", *base + "^{tree}"}).result() != ProcessResult::FinishedWithSuccess)
        return ResultError(Tr::tr("The parent tree is unavailable. Fetch more history to edit it."));
    if (run({"rev-parse", "--verify", HEAD}).cleanedStdOut().trimmed() != commit)
        return ResultError(Tr::tr("HEAD moved. Reopen the amend editor and try again."));

    const auto real = run({"rev-parse", "--git-path", "index"});
    if (real.result() != ProcessResult::FinishedWithSuccess)
        return ResultError(real.cleanedStdErr());
    QString name = real.cleanedStdOut();
    if (name.endsWith('\n'))
        name.chop(1);
    const FilePath realPath = repository.resolvePath(name);
    const auto contents = realPath.fileContents();
    if (!contents)
        return ResultError(contents.error());
    if (const auto written = index.writeFileContents(*contents); !written)
        return ResultError(written.error());
    const CommandResult entries = runWithIndex(repository, index, {"ls-files", "--stage", "-v", "-z"});
    if (entries.result() != ProcessResult::FinishedWithSuccess)
        return ResultError(entries.cleanedStdErr());
    const QString headRef = run({"symbolic-ref", "-q", HEAD}).cleanedStdOut().trimmed();
    return AmendIndex{index, realPath, entries.rawStdOut(), *base, headRef};
}

void GitClient::diffAmendFiles(const FilePath &repository, const AmendIndex &index,
                              const QStringList &files, DiffMode mode, QObject *context,
                              const std::function<void()> &onIndexChanged) const
{
    if (files.isEmpty())
        return;

    QStringList args = {"--no-renames"};
    if (mode == Staged)
        args << "--cached" << "--ita-invisible-in-index";
    args << "--";
    for (const QString &file : files)
        args << (":(literal)" + file);

    const QString id = gitDocumentId(".AmendDiff.", index.path) + QString::number(mode);
    auto *document = DiffEditorController::findOrCreateDocument(id, Tr::tr("Git Amend Diff"));
    QTC_ASSERT(document, return);
    auto *controller = new GitDiffEditorController(
        document, mode == Staged ? index.base : QString(), {}, args);
    controller->setAmendIndex(index.path, mode);
    connect(controller, &GitBaseDiffEditorController::amendIndexChanged, context, onIndexChanged);
    auto environment = processEnvironment(repository);
    environment.set("GIT_INDEX_FILE", index.path.nativePath());
    controller->setProcessEnvironment(environment);
    controller->setWorkingDirectory(repository);
    controller->setVcsBinary(vcsBinary(repository));
    VcsBase::setSource(document, repository);
    EditorManager::activateEditorForDocument(document);
    controller->requestReload();
}

static QStringList diffModeArguments(GitClient::DiffMode diffMode, QStringList args = {})
{
    if (diffMode == GitClient::Staged)
        args.prepend("--cached");
    return args;
}

void GitClient::diffPath(const FilePath &workingDirectory, const QString &relativePath,
                         DiffMode diffMode, QString title) const
{
    if (title.isEmpty()) {
        title = (diffMode == Staged) ? Tr::tr("Git Diff Staged \"%1\"").arg(relativePath)
                                     : Tr::tr("Git Diff \"%1\"").arg(relativePath);
    }
    const QString documentId = gitDocumentId(".DiffPath.", workingDirectory.pathAppended(relativePath));
    const QStringList args = diffModeArguments(diffMode, {"--", relativePath});
    requestReload(documentId,
                  workingDirectory, title, workingDirectory,
                  [&args](IDocument *doc) {
                      return new GitDiffEditorController(doc, {}, {}, args);
                  });
}

void GitClient::diffProject(const FilePath &workingDirectory, const QString &projectDirectory,
                            DiffMode diffMode) const
{
    const QString title = (diffMode == Staged)
        ? Tr::tr("Git Diff Staged Project Changes")
        : Tr::tr("Git Diff Project");
    diffPath(workingDirectory, projectDirectory, diffMode, title);
}

void GitClient::diffRepository(const FilePath &workingDirectory,
                               const QString &leftCommit,
                               const QString &rightCommit,
                               DiffMode diffMode) const
{
    const QString title = (diffMode == Staged)
        ? Tr::tr("Git Diff Staged Repository Changes")
        : Tr::tr("Git Diff Repository");
    const QString documentId = gitDocumentId(".DiffRepository.", workingDirectory);
    const QStringList args = diffModeArguments(diffMode);
    requestReload(documentId, workingDirectory, title, workingDirectory,
                  [&leftCommit, &rightCommit, &args](IDocument *doc) {
        return new GitDiffEditorController(doc, leftCommit, rightCommit, args);
    });
}

void GitClient::diffIncoming(const Utils::FilePath &workingDirectory, const QString &fileName) const
{
    const QString title = Tr::tr("Git Diff Incoming \"%1\" Changes").arg(fileName);
    const FilePath sourceFile = VcsBaseEditor::getSource(workingDirectory, fileName);
    const QString documentId = gitDocumentId(".DiffFile.", sourceFile);
    const QStringList args = {"--", fileName};
    const CommandInProgress command = checkCommandInProgress(workingDirectory);
    QString left;
    QString right;

    if (command == GitClient::Revert) {
        left = "REVERT_HEAD";
        right = "REVERT_HEAD^";
    } else if (command == GitClient::CherryPick) {
        left = "CHERRY_PICK_HEAD^";
        right = "CHERRY_PICK_HEAD";
    } else if (command == GitClient::Rebase || command == GitClient::RebaseMerge) {
        right = "...REBASE_HEAD";
    } else {
        right = "...MERGE_HEAD";
    }

    requestReload(documentId, sourceFile, title, workingDirectory,
                  [&left, &right, &args](IDocument *doc) {
        return new GitDiffEditorController(doc, left, right, args);
    });
}

void GitClient::diffFile(const FilePath &workingDirectory, const QString &fileName,
                         DiffMode diffMode) const
{
    const QString title = (diffMode == Staged)
        ? Tr::tr("Git Diff Staged \"%1\" Changes").arg(fileName)
        : Tr::tr("Git Diff \"%1\"").arg(fileName);
    const FilePath sourceFile = VcsBaseEditor::getSource(workingDirectory, fileName);
    const QString documentId = gitDocumentId(".DiffFile.", sourceFile);
    const QStringList args = diffModeArguments(diffMode, {"--", fileName});
    requestReload(documentId, sourceFile, title, workingDirectory,
                  [&args](IDocument *doc) {
        return new GitDiffEditorController(doc, {}, {}, args);
    });
}

// Opens filePath in a text editor and attaches the inline diff, going to
// line; without one the diff editor goes to the first change. Returns
// nullptr if the file cannot be shown in a text editor (e.g. designer or
// binary files) or is too large for live diffing.
static IEditor *openInlineDiff(const FilePath &topLevel,
                               const FilePath &filePath,
                               const DiffEditor::InlineDiffBaseline &baseline,
                               const QString &title,
                               int line = -1)
{
    // Open the main editor, but in the background, so when closing the inline diff
    // it switches back to the editor that the user had open
    auto textEditor = qobject_cast<TextEditor::BaseTextEditor *>(EditorManager::openEditor(
        filePath, {}, EditorManager::DoNotChangeCurrentEditor | EditorManager::DoNotMakeVisible));
    if (!textEditor || !textEditor->editorWidget())
        return nullptr;
    IEditor *diffEditor = DiffEditor::openInlineDiffEditor(
        textEditor->editorWidget()->textDocumentPtr(), baseline, title);
    if (diffEditor) {
        // Instant blame does not attach to the inline diff editor (its widget
        // is not the current text editor), so annotate the editable working
        // file view directly, like the baseline view does. Reopening reuses
        // the editor, so do not stack blame helpers on the same widget.
        if (TextEditor::TextEditorWidget *widget = DiffEditor::inlineDiffEditorWidget(diffEditor);
            widget && !widget->findChild<BaselineBlame *>()) {
            new BaselineBlame(widget, topLevel, /*ref=*/{},
                              filePath.relativeChildPath(topLevel).path(), filePath);
        }
        if (line > 0)
            diffEditor->gotoLine(line);
    }
    return diffEditor;
}

static bool isMissingMergeStage(const QString &error)
{
    return error.contains("does not exist")
           || error.contains("not at stage")
           || error.contains("exists on disk, but not in");
}

static void fetchMergeBlob(const FilePath &workingDirectory, const FilePath &sourceFile,
                           const QString &blob, const QString &displayName,
                           const DiffEditor::MergeInput::SnapshotCallback &callback,
                           const QString &revision = {})
{
    const TextEncoding encoding = gitClient().encoding(GitClient::EncodingSource, sourceFile);
    gitClient().enqueueCommand(
        {workingDirectory,
         {"show", blob},
         RunFlag::NoOutput | RunFlag::ForceCLocale,
         {},
         gitClient().encoding(GitClient::EncodingSource, sourceFile),
         [callback, displayName, encoding, workingDirectory, sourceFile,
          revision](const CommandResult &result) {
             if (result.result() == ProcessResult::FinishedWithSuccess) {
                 TextFileFormat format;
                 format.setEncoding(encoding);
                 format.detectFromData(result.rawStdOut());
                 QString text;
                 if (!format.decode(result.rawStdOut(), &text) || text.contains(QChar::Null)) {
                     callback(Utils::ResultError(Tr::tr("The merge input is not valid text.")));
                     return;
                 }
                 DiffEditor::MergeSnapshot snapshot = {true, text, displayName};
                 if (!revision.isEmpty()) {
                     snapshot.setupView = [workingDirectory, sourceFile, revision](
                                              TextEditor::TextEditorWidget *widget) {
                         auto blame = new BaselineBlame(
                             widget, workingDirectory, revision,
                             sourceFile.relativeChildPath(workingDirectory).path(), sourceFile,
                             BlameContext::Merge);
                         return [guard = QPointer<BaselineBlame>(blame)](bool active) {
                             if (guard)
                                 guard->setActive(active);
                         };
                     };
                     snapshot.annotationsEnabled = [] { return settings().instantBlame(); };
                     snapshot.watchAnnotationSettings = [](
                         QObject *context, const std::function<void()> &refresh) {
                         for (BaseAspect *aspect : {&settings().instantBlame,
                                                   &settings().instantBlameIgnoreSpaceChanges,
                                                   &settings().instantBlameIgnoreLineMoves,
                                                   &settings().instantBlameShowSubject}) {
                             QObject::connect(aspect, &BaseAspect::changed, context, refresh);
                         }
                     };
                     snapshot.requestAnnotation = [workingDirectory, sourceFile, revision](
                         int line, const DiffEditor::AnnotationCallback &done) {
                         if (!settings().instantBlame()) {
                             done({});
                             return;
                         }
                         const QString path = sourceFile.relativeChildPath(workingDirectory).path();
                         gitClient().enqueueCommand(
                             {workingDirectory,
                              instantBlameArguments(path, revision, line),
                              RunFlag::NoOutput,
                              {}, {},
                              [workingDirectory, sourceFile, line, done](const CommandResult &result) {
                                  if (settings().instantBlame()
                                      && result.result() == ProcessResult::FinishedWithSuccess) {
                                      done(instantBlameAnnotation(result.cleanedStdOut(),
                                                               workingDirectory, sourceFile, line,
                                                                   BlameContext::Merge));
                                  } else {
                                      done({});
                                  }
                              }});
                     };
                 }
                 callback(snapshot);
                 return;
             }
             const QString error = result.cleanedStdErr();
             if (isMissingMergeStage(error)) {
                 callback(DiffEditor::MergeSnapshot{false, {}, displayName});
                 return;
             }
             callback(Utils::ResultError(error));
         }});
}

static void fetchMergeStage(const FilePath &workingDirectory, const QString &relativeFile,
                            const FilePath &sourceFile, int stage, const QString &displayName,
                            const DiffEditor::MergeInput::SnapshotCallback &callback,
                            const QString &reference = {})
{
    const QString stageBlob = QString(":%1:%2").arg(stage).arg(relativeFile);
    if (reference.isEmpty()) {
        fetchMergeBlob(workingDirectory, sourceFile, stageBlob, displayName, callback);
        return;
    }

    gitClient().enqueueCommand(
        {workingDirectory,
         {"log", "--no-show-signature", "--decorate=short", "-1",
          "--format=%H%n%h%d: %s", reference, "--"},
         RunFlag::NoOutput | RunFlag::ForceCLocale,
         {}, {},
         [workingDirectory, relativeFile, sourceFile, stageBlob, displayName,
          callback, reference](const CommandResult &result) {
             if (result.result() != ProcessResult::FinishedWithSuccess) {
                 fetchMergeBlob(workingDirectory, sourceFile, stageBlob,
                                reference + " - " + displayName, callback);
                 return;
             }
             const QString output = result.cleanedStdOut().trimmed();
             const QString revision = output.section('\n', 0, 0);
             const QString title = output.section('\n', 1) + " - " + displayName;
             // A rename or a recursive merge can leave stage contents that differ
             // from this path in the commit. Only blame a verified snapshot.
             gitClient().enqueueCommand(
                 {workingDirectory,
                  {"rev-parse", revision + ":" + relativeFile, stageBlob},
                  RunFlag::NoOutput | RunFlag::ForceCLocale,
                  {}, {},
                  [workingDirectory, sourceFile, stageBlob, title, callback,
                   revision](const CommandResult &result) {
                      const QStringList objects = result.cleanedStdOut().trimmed().split('\n');
                      if (result.result() == ProcessResult::FinishedWithSuccess
                          && objects.size() == 2 && objects.first() == objects.last()) {
                          fetchMergeBlob(workingDirectory, sourceFile, objects.first(), title,
                                         callback, revision);
                      } else {
                          fetchMergeBlob(workingDirectory, sourceFile, stageBlob, title, callback);
                      }
                  }});
         }});
}

static constexpr char mergeEditorInfoId[] = "Git.MergeEditor";

static IEditor *openInternalMergeEditor(const FilePath &topLevel, const FilePath &filePath)
{
    auto textEditor = qobject_cast<TextEditor::BaseTextEditor *>(EditorManager::openEditor(
        filePath, {}, EditorManager::DoNotChangeCurrentEditor | EditorManager::DoNotMakeVisible));
    if (!textEditor || !textEditor->editorWidget())
        return nullptr;

    const QString relativeFile = filePath.relativeChildPath(topLevel).path();
    const QString title = Tr::tr("%1 (Merge)").arg(filePath.fileName());
    DiffEditor::MergeInput input;
    input.id = "git-merge:" + topLevel.path() + ":" + relativeFile;
    input.title = title;
    input.resultDocument = textEditor->editorWidget()->textDocumentPtr();
    const GitClient::CommandInProgress operation = gitClient().checkCommandInProgress(topLevel);
    QString oursRole = Tr::tr("HEAD");
    QString theirsRole = Tr::tr("MERGE_HEAD");
    QString theirsReference = "MERGE_HEAD";
    if (operation == GitClient::Rebase || operation == GitClient::RebaseMerge) {
        oursRole = Tr::tr("HEAD: upstream and commits already replayed");
        theirsRole = Tr::tr("REBASE_HEAD: commit being replayed");
        theirsReference = "REBASE_HEAD";
    } else if (operation == GitClient::CherryPick) {
        theirsRole = Tr::tr("CHERRY_PICK_HEAD: commit being applied");
        theirsReference = "CHERRY_PICK_HEAD";
    } else if (operation == GitClient::Revert) {
        theirsRole = Tr::tr("Parent of the commit being reverted");
        theirsReference = "REVERT_HEAD^";
    }
    input.fetchBase = [topLevel, relativeFile, filePath, operation, theirsReference](
                          const DiffEditor::MergeInput::SnapshotCallback &callback) {
        const QString label = Tr::tr("BASE");
        if (operation == GitClient::Revert) {
            fetchMergeStage(topLevel, relativeFile, filePath, 1, label, callback, "REVERT_HEAD");
        } else if (theirsReference != "MERGE_HEAD") {
            fetchMergeStage(topLevel, relativeFile, filePath, 1, label, callback,
                            theirsReference + "^");
        } else {
            gitClient().enqueueCommand(
                {topLevel,
                 {"merge-base", "--all", "HEAD", theirsReference},
                 RunFlag::NoOutput,
                 {}, {},
                 [topLevel, relativeFile, filePath, label, callback](const CommandResult &result) {
                     const QString base = result.cleanedStdOut().trimmed();
                     const bool uniqueBase = result.result() == ProcessResult::FinishedWithSuccess
                                             && !base.contains('\n');
                     fetchMergeStage(topLevel, relativeFile, filePath, 1, label, callback,
                                     uniqueBase ? base : QString());
                 }});
        }
    };
    input.fetchOurs = [topLevel, relativeFile, filePath, oursRole](
                         const DiffEditor::MergeInput::SnapshotCallback &callback) {
        fetchMergeStage(topLevel, relativeFile, filePath, 2, oursRole, callback, "HEAD");
    };
    input.fetchTheirs = [topLevel, relativeFile, filePath, theirsRole, theirsReference](
                           const DiffEditor::MergeInput::SnapshotCallback &callback) {
        fetchMergeStage(topLevel, relativeFile, filePath, 3, theirsRole, callback, theirsReference);
    };
    input.checkConflictFree = [topLevel, relativeFile](
                                  const DiffEditor::MergeInput::ConflictFreeCallback &callback) {
        gitClient().enqueueCommand(
            {topLevel,
             {"--literal-pathspecs", "diff", "--check", "--no-ext-diff", "--", relativeFile},
             RunFlag::NoOutput | RunFlag::ForceCLocale,
             {},
             {},
             [callback](const CommandResult &result) {
                 if (result.result() == ProcessResult::FinishedWithSuccess) {
                     callback(true);
                     return;
                 }
                 static const QRegularExpression marker(
                     R"(:[0-9]+: leftover conflict marker\.$)",
                     QRegularExpression::MultilineOption);
                 // Git exits with 2 for both whitespace errors and conflict markers.
                 const QString output = result.cleanedStdOut();
                 callback(result.result() == ProcessResult::FinishedWithError
                          && result.exitCode() == 2 && result.cleanedStdErr().isEmpty()
                          && !output.isEmpty() && !marker.match(output).hasMatch());
             }});
    };
    input.markResolved = [topLevel, relativeFile](
                             const QByteArray &contents,
                             const DiffEditor::MergeInput::MarkResolvedCallback &callback) {
        QElapsedTimer timer;
        timer.start();
        const auto finish = [topLevel, relativeFile, callback, timer](
                                bool success, const QString &detail = {}) {
            if (success) {
                VcsOutputWindow::appendMessage(
                    topLevel,
                    Tr::tr("%1 Marked \"%2\" as resolved. [%3 ms]")
                        .arg(QTime::currentTime().toString("HH:mm:ss"), relativeFile)
                        .arg(timer.elapsed()));
            } else {
                QString message = Tr::tr("Could not mark \"%1\" as resolved.").arg(relativeFile);
                if (!detail.isEmpty())
                    message += '\n' + detail;
                VcsOutputWindow::appendError(topLevel, message);
            }
            callback(success);
        };
        const auto failureDetail = [](const CommandResult &result) {
            const QString error = result.cleanedStdErr().trimmed();
            return error.isEmpty() ? result.exitMessage() : error;
        };
        auto &client = gitClient();
        client.enqueueCommand(
            {topLevel,
             {"hash-object", "-w", "--path=" + relativeFile, "--stdin"},
             RunFlag::NoOutput,
             {},
             {},
             [topLevel, relativeFile, finish, failureDetail](const CommandResult &hashResult) {
                 if (hashResult.result() != ProcessResult::FinishedWithSuccess) {
                     finish(false, failureDetail(hashResult));
                     return;
                 }
                 const QString object = hashResult.cleanedStdOut().trimmed();
                 if (object.isEmpty()) {
                     finish(false, Tr::tr("Git did not return a blob ID."));
                     return;
                 }
                 gitClient().enqueueCommand(
                     {topLevel,
                      {"--literal-pathspecs", "ls-files", "--stage", "--", relativeFile},
                      RunFlag::NoOutput,
                      {},
                      {},
                      [topLevel, relativeFile, object, finish, failureDetail](const CommandResult &indexResult) {
                          if (indexResult.result() != ProcessResult::FinishedWithSuccess) {
                              finish(false, failureDetail(indexResult));
                              return;
                          }
                          QString modes[4];
                          for (const QString &entry : indexResult.cleanedStdOut().split('\n')) {
                              const QStringList fields = entry.section('\t', 0, 0).split(' ');
                              if (fields.size() != 3)
                                  continue;
                              const int stage = fields.at(2).toInt();
                              if (stage >= 0 && stage <= 3)
                                  modes[stage] = fields.first();
                          }
                          const QString &base = modes[1];
                          const QString &ours = modes[2];
                          const QString &theirs = modes[3];
                          QString mode;
                          if (!ours.isEmpty() && !theirs.isEmpty()) {
                              if (ours == theirs || theirs == base)
                                  mode = ours;
                              else if (ours == base)
                                  mode = theirs;
                          } else if (ours.isEmpty() && theirs.isEmpty() && base.isEmpty()) {
                              mode = modes[0];
                          }
                          if (mode != "100644" && mode != "100755" && mode != "120000") {
                              finish(false, mode.isEmpty()
                                                ? Tr::tr("Could not determine a file mode from the merge stages.")
                                                : Tr::tr("Unsupported file mode %1.").arg(mode));
                              return;
                          }
                          gitClient().enqueueCommand(
                              {topLevel,
                               {"update-index", "--add", "--cacheinfo",
                                mode + "," + object + "," + relativeFile},
                               RunFlag::NoOutput,
                               {},
                               {},
                               [finish, failureDetail](const CommandResult &stageResult) {
                                   if (stageResult.result() == ProcessResult::FinishedWithSuccess)
                                       finish(true, {});
                                   else
                                       finish(false, failureDetail(stageResult));
                               }});
                      }});
             },
             contents});
    };
    input.refresh = [topLevel] { gitClient().requestModificationUpdate(topLevel); };
    input.openTextEditor = [topLevel, filePath, relativeFile](
                               int line, const QString &originalText,
                               const QString &resultText) {
        if (IEditor *editor = EditorManager::openEditor(filePath)) {
            auto textDocument = qobject_cast<TextEditor::TextDocument *>(editor->document());
            if (!textDocument)
                return false;
            if (textDocument->plainText() != resultText) {
                if (textDocument->plainText() != originalText)
                    return false;
                textDocument->setPlainText(resultText);
                textDocument->document()->setModified(true);
            }
            Utils::InfoBar *infoBar = editor->document()->infoBar();
            if (!infoBar->containsInfo(mergeEditorInfoId)) {
                Utils::InfoBarEntry entry(mergeEditorInfoId, Tr::tr("Editing a merge result."));
                entry.setInfoType(Utils::InfoLabelType::Information);
                entry.addCustomButton(Tr::tr("Open in Merge Editor"), [topLevel, relativeFile] {
                    gitClient().openMergeEditor(topLevel, relativeFile);
                });
                infoBar->addInfo(entry);
            }
            editor->gotoLine(line);
            return true;
        }
        return false;
    };
    textEditor->document()->infoBar()->removeInfo(mergeEditorInfoId);
    return DiffEditor::openMergeEditor(input, title);
}

void GitClient::inlineDiffFile(const FilePath &workingDirectory, const QString &fileName)
{
    if (!settings().useInlineDiffEditor()) {
        diffFile(workingDirectory, fileName, Unstaged);
        return;
    }
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(workingDirectory);
    QTC_ASSERT(!topLevel.isEmpty(), return);
    const FilePath filePath = workingDirectory.resolvePath(fileName);
    const QString relativeFile = filePath.relativeChildPath(topLevel).path();

    // deleted files cannot be opened in an editor (and would report that);
    // the classic diff view shows the deletion
    if (!filePath.exists()
        || !openInlineDiff(topLevel, filePath, indexBaseline(topLevel, relativeFile),
                           Tr::tr("%1 (Unstaged)").arg(filePath.fileName()))) {
        diffFile(workingDirectory, fileName, Unstaged);
    }
}

void GitClient::inlineDiffFileAgainst(const FilePath &workingDirectory, const QString &fileName,
                                      const QString &ref, const QString &refFileName, int line)
{
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(workingDirectory);
    QTC_ASSERT(!topLevel.isEmpty(), return);
    QTC_ASSERT(!ref.isEmpty(), return);
    const FilePath filePath = workingDirectory.resolvePath(fileName);
    const QString relativeFile = filePath.relativeChildPath(topLevel).path();
    const QString baselineFile = refFileName.isEmpty() ? relativeFile : refFileName;

    DiffEditor::InlineDiffBaseline baseline = revisionBaseline(topLevel, ref, baselineFile);
    baseline.stageHunk = stageHunkCallback(topLevel, relativeFile);
    baseline.fetchActionableLines =
        [topLevel, relativeFile](
            const QString &editorText,
            const std::function<void(const DiffEditor::InlineDiffLineRanges &)> &callback) {
            gitClient().fetchUnstagedLines(topLevel, relativeFile, editorText, callback);
        };
    if (!settings().useInlineDiffEditor()
        || !openInlineDiff(topLevel, filePath, baseline,
                           Tr::tr("%1 (Unstaged vs. %2)").arg(filePath.fileName(), ref),
                           line)) {
        // classic diff of the working tree file against the revision
        const QString title = Tr::tr("Git Diff \"%1\" vs. \"%2\"").arg(relativeFile, ref);
        const QString documentId = gitDocumentId(".DiffFile.", filePath) + "." + ref;
        requestReload(documentId, filePath, title, topLevel,
                      [ref, relativeFile](IDocument *doc) {
            return new GitDiffEditorController(doc, ref, {}, {"--", relativeFile});
        });
    }
}

DiffEditor::InlineDiffBaseline GitClient::indexBaseline(const FilePath &workingDirectory,
                                                        const QString &relativeFile)
{
    DiffEditor::InlineDiffBaseline baseline = revisionBaseline(workingDirectory, {},
                                                               relativeFile);
    baseline.stageHunk = stageHunkCallback(workingDirectory, relativeFile);
    return baseline;
}

// Working tree views can stage blocks of changes, independently of which
// baseline they display.
std::function<void(const DiffEditor::InlineDiffChunk &, const QString &)>
GitClient::stageHunkCallback(const FilePath &workingDirectory, const QString &relativeFile)
{
    return [workingDirectory, relativeFile](const DiffEditor::InlineDiffChunk &hunk,
                                            const QString &editorText) {
        gitClient().stageHunk(workingDirectory, relativeFile, hunk, editorText);
    };
}

DiffEditor::ChunkData diffChunkAgainstEditorText(
    const QString &baseText, const QString &editorText,
    const std::optional<QFuture<void>> &future)
{
    Utils::Differ differ(future);
    const QList<Utils::Diff> diffList
        = Utils::Differ::cleanupLineDiffSemantics(differ.diff(baseText, editorText));
    QList<Utils::Diff> leftDiffList;
    QList<Utils::Diff> rightDiffList;
    Utils::Differ::splitDiffList(diffList, &leftDiffList, &rightDiffList);
    return DiffEditor::DiffUtils::calculateOriginalData(leftDiffList, rightDiffList);
}

static DiffEditor::InlineDiffRenderModel diffAgainstEditorText(const QString &baseText,
                                                               const QString &editorText)
{
    return DiffEditor::mapChunkToRenderModel(
        diffChunkAgainstEditorText(baseText, editorText),
        baseText.endsWith('\n'), editorText.endsWith('\n'));
}

// Fetches the index contents of relativeFile and reports the in-process diff
// against editorText, together with the index text the diff is based on.
void GitClient::withIndexDiff(
    const FilePath &workingDirectory, const QString &relativeFile, const QString &editorText,
    const std::function<void(const Utils::Result<DiffEditor::InlineDiffRenderModel> &,
                             const QString &indexText)> &handler)
{
    enqueueCommand(
        {workingDirectory,
         {"show", ":" + relativeFile},
         RunFlag::NoOutput | RunFlag::ForceCLocale,
         {},
         encoding(EncodingSource, workingDirectory.resolvePath(relativeFile)),
         [editorText, handler](const CommandResult &result) {
             if (result.result() != ProcessResult::FinishedWithSuccess) {
                 handler(Utils::ResultError(result.cleanedStdErr()), {});
                 return;
             }
             QString indexText = result.cleanedStdOut();
             indexText.replace("\r\n", "\n");
             handler(diffAgainstEditorText(indexText, editorText), indexText);
         }});
}

// Reports the editor lines of relativeFile that differ from the index, so
// that working tree views displaying other baselines can restrict their hunk
// actions to blocks that actually contain unstaged changes.
void GitClient::fetchUnstagedLines(
    const FilePath &workingDirectory, const QString &relativeFile, const QString &editorText,
    const std::function<void(const DiffEditor::InlineDiffLineRanges &)> &callback)
{
    withIndexDiff(workingDirectory, relativeFile, editorText,
                  [editorText, callback](
                      const Utils::Result<DiffEditor::InlineDiffRenderModel> &model,
                      const QString &) {
        if (!model) {
            // not in the index (or unreadable): everything is unstaged
            callback({{1, int(editorText.count('\n')) + 1}});
            return;
        }
        DiffEditor::InlineDiffLineRanges ranges;
        for (const DiffEditor::InlineDiffChunk &hunk : model->hunks) {
            ranges.append({hunk.editorStartLine,
                           hunk.editorStartLine + qMax(hunk.editorLineCount, 1) - 1});
        }
        callback(ranges);
    });
}

void GitClient::stageHunk(const FilePath &workingDirectory, const QString &relativeFile,
                          const DiffEditor::InlineDiffChunk &hunk, const QString &editorText)
{
    // Stage what the editor shows for the hunk's lines. The displayed
    // baseline is not necessarily the index (e.g. diffs against HEAD), so
    // fetch the index contents, diff them against the editor text, and apply
    // the blocks overlapping the hunk as a zero context patch.
    const int requestedStart = hunk.editorStartLine;
    const int requestedEnd = hunk.editorStartLine + qMax(hunk.editorLineCount, 1) - 1;
    withIndexDiff(
        workingDirectory, relativeFile, editorText,
        [this, workingDirectory, relativeFile, requestedStart, requestedEnd, editorText](
            const Utils::Result<DiffEditor::InlineDiffRenderModel> &model,
            const QString &indexText) {
             if (!model) {
                 VcsOutputWindow::appendError(workingDirectory, model.error());
                 return;
             }

             const QStringList editorLines = editorText.split('\n');
             const char noNewline[] = "\\ No newline at end of file\n";
             // the number of the last real line of each side, for the "no
             // newline at end of file" markers below
             const int indexLastLine = model->baselineEndsWithNewline
                                           ? -1 : int(indexText.count('\n')) + 1;
             const int editorLastLine = model->editorEndsWithNewline
                                            ? -1 : int(editorText.count('\n')) + 1;
             QString patchBody;
             for (const DiffEditor::InlineDiffChunk &indexHunk : model->hunks) {
                 const int start = indexHunk.editorStartLine;
                 const int end = indexHunk.editorStartLine
                                 + qMax(indexHunk.editorLineCount, 1) - 1;
                 if (end < requestedStart || start > requestedEnd)
                     continue;
                 const int oldCount = int(indexHunk.baselineLines.size());
                 const int newCount = indexHunk.editorLineCount;
                 const int oldStart = oldCount == 0 ? indexHunk.baselineStartLine - 1
                                                    : indexHunk.baselineStartLine;
                 const int newStart = newCount == 0 ? indexHunk.editorStartLine - 1
                                                    : indexHunk.editorStartLine;
                 patchBody += QString("@@ -%1,%2 +%3,%4 @@\n").arg(oldStart).arg(oldCount)
                                  .arg(newStart).arg(newCount);
                 for (const QString &line : indexHunk.baselineLines)
                     patchBody += '-' + line + '\n';
                 if (oldCount > 0 && indexHunk.baselineStartLine + oldCount - 1 == indexLastLine)
                     patchBody += noNewline;
                 for (int i = 0; i < newCount; ++i)
                     patchBody += '+' + editorLines.value(indexHunk.editorStartLine - 1 + i)
                                  + '\n';
                 if (newCount > 0 && indexHunk.editorStartLine + newCount - 1 == editorLastLine)
                     patchBody += noNewline;
             }
             if (patchBody.isEmpty()) {
                 VcsOutputWindow::appendMessage(
                     workingDirectory,
                     Tr::tr("The selected block of \"%1\" contains no unstaged changes.")
                         .arg(relativeFile));
                 return;
             }

             const QString patch = "--- a/" + relativeFile + "\n+++ b/" + relativeFile + "\n"
                                   + patchBody;
             TemporaryPatchFile patchFile(patch);
             // no --whitespace=fix here: staging must put exactly the
             // editor's contents into the index, not a cleaned up variant
             // that would leave the block looking unstaged
             const CommandResult applyResult = vcsSynchronousExec(
                 workingDirectory,
                 {"apply", "--cached", "--unidiff-zero", "--whitespace=nowarn",
                  patchFile.filePath().path()});
             if (applyResult.result() == ProcessResult::FinishedWithSuccess) {
                 VcsOutputWindow::appendMessage(
                     workingDirectory,
                     Tr::tr("Staged the selected block of \"%1\".").arg(relativeFile));
                 VcsManager::emitRepositoryChanged(workingDirectory);
             } else {
                 VcsOutputWindow::appendError(
                     workingDirectory,
                     Tr::tr("Cannot stage the selected block of \"%1\": %2")
                         .arg(relativeFile, applyResult.cleanedStdErr()));
             }
         });
}

static QString shortRefLabel(const QString &ref)
{
    // shorten full hashes, keep suffixes like "^" readable
    static const QRegularExpression hashRe("^[0-9a-f]{40}");
    if (hashRe.match(ref).hasMatch())
        return ref.left(8) + ref.mid(40);
    return ref;
}

static QHash<QString, QPointer<Core::IEditor>> &snapshotDiffEditors()
{
    static QHash<QString, QPointer<Core::IEditor>> editors;
    return editors;
}

void GitClient::openSnapshotInlineDiff(const FilePath &topLevel, const FilePath &filePath,
                                       const QString &showSpec, const QString &blameRev,
                                       const QString &snapshotFileName,
                                       const DiffEditor::InlineDiffBaseline &baseline,
                                       const QString &title, int line,
                                       const std::function<void()> &classicFallback)
{
    // the snapshot document has no file of its own, so a patch copied out of
    // the diff takes the file name from here
    DiffEditor::InlineDiffBaseline snapshotBaseline = baseline;
    snapshotBaseline.sourceFileName = snapshotFileName;

    // fetch the newer contents, then show them read only with the older
    // revision as the baseline
    enqueueCommand(
        {topLevel,
         {"show", showSpec},
         RunFlag::NoOutput | RunFlag::ForceCLocale,
         {},
         encoding(EncodingSource, filePath),
         [topLevel, filePath, showSpec, blameRev, snapshotFileName, snapshotBaseline, title, line,
          classicFallback](const CommandResult &result) {
             if (result.result() != ProcessResult::FinishedWithSuccess) {
                 // e.g. a staged deletion: the newer side does not exist, but
                 // the classic diff view can still show the change
                 VcsOutputWindow::appendError(topLevel, result.cleanedStdErr());
                 if (classicFallback)
                     classicFallback();
                 return;
             }
             // the snapshot contents are fetched anew on every invocation,
             // so replace a previously opened editor for the same diff
             const QString editorKey = topLevel.toUrlishString() + '\n' + showSpec + '\n'
                                       + snapshotBaseline.id;
             if (Core::IEditor *previous = snapshotDiffEditors().value(editorKey))
                 EditorManager::closeEditors({previous}, false);
             // the registry outlives its editors; drop dead entries
             snapshotDiffEditors().removeIf([](const auto &it) { return it.value().isNull(); });

             const TextEditor::TextDocumentPtr snapshot(new TextEditor::TextDocument);
             snapshot->setMimeType(Utils::mimeTypeForFile(filePath).name());
             snapshot->document()->setPlainText(result.cleanedStdOut());
             snapshot->document()->setModified(false);

             Core::IEditor *diffEditor = DiffEditor::openInlineDiffEditor(
                 snapshot, snapshotBaseline, title, /*readOnlySource=*/true);
             if (!diffEditor) {
                 classicFallback();
                 return;
             }
             snapshotDiffEditors().insert(editorKey, diffEditor);
             if (line > 0)
                 diffEditor->gotoLine(line);
             // annotate the snapshot side with the blame at its revision (or
             // the working tree for the staged index snapshot, blameRev being
             // empty), so that the history can be followed from both sides
             if (TextEditor::TextEditorWidget *widget
                 = DiffEditor::inlineDiffEditorWidget(diffEditor)) {
                 new BaselineBlame(widget, topLevel, blameRev, snapshotFileName, filePath);
             }
         }});
}

void GitClient::inlineDiffRevisions(const FilePath &workingDirectory, const FilePath &filePath,
                                    const QString &rightRef, const QString &rightFileName,
                                    const QString &leftRef, const QString &leftFileName, int line)
{
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(workingDirectory);
    QTC_ASSERT(!topLevel.isEmpty(), return);
    QTC_ASSERT(!rightRef.isEmpty() && !leftRef.isEmpty(), return);

    const QString title = Tr::tr("%1 (%2 vs. %3)").arg(
        filePath.fileName(), shortRefLabel(rightRef), shortRefLabel(leftRef));
    const auto classicFallback = [this, topLevel, filePath, rightRef, rightFileName, leftRef] {
        const QString classicTitle = Tr::tr("Git Diff \"%1\" %2 vs. %3")
            .arg(rightFileName, shortRefLabel(rightRef), shortRefLabel(leftRef));
        const QString documentId = gitDocumentId(".DiffRevs.", filePath)
            + "." + leftRef + "." + rightRef;
        requestReload(documentId, filePath, classicTitle, topLevel,
                      [leftRef, rightRef, rightFileName](IDocument *doc) {
            return new GitDiffEditorController(doc, leftRef, rightRef, {"--", rightFileName});
        });
    };
    if (!settings().useInlineDiffEditor()) {
        classicFallback();
        return;
    }
    openSnapshotInlineDiff(topLevel, filePath, rightRef + ":" + rightFileName, rightRef,
                           rightFileName, revisionBaseline(topLevel, leftRef, leftFileName),
                           title, line, classicFallback);
}

void GitClient::inlineDiffStagedFile(const FilePath &workingDirectory, const QString &fileName)
{
    if (!settings().useInlineDiffEditor()) {
        diffFile(workingDirectory, fileName, Staged);
        return;
    }
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(workingDirectory);
    QTC_ASSERT(!topLevel.isEmpty(), return);
    const FilePath filePath = workingDirectory.resolvePath(fileName);
    const QString relativeFile = filePath.relativeChildPath(topLevel).path();

    // the staged changes compare the index against HEAD; the index contents
    // are shown in a read only snapshot
    const QString title = Tr::tr("%1 (Staged)").arg(filePath.fileName());
    const auto classicFallback = [this, workingDirectory, fileName] {
        diffFile(workingDirectory, fileName, Staged);
    };
    openSnapshotInlineDiff(topLevel, filePath, ":" + relativeFile, /*blameRev=*/{},
                           relativeFile, revisionBaseline(topLevel, "HEAD", relativeFile),
                           title, -1, classicFallback);
}

DiffEditor::InlineDiffBaseline GitClient::revisionBaseline(const FilePath &workingDirectory,
                                                           const QString &ref,
                                                           const QString &relativeFile)
{
    DiffEditor::InlineDiffBaseline baseline;
    baseline.id = ref.isEmpty() ? QString("git-index") : QString("git-rev:" + ref);
    baseline.displayName = ref.isEmpty() ? Tr::tr("Index") : ref;
    baseline.contextDirectory = workingDirectory;
    const FilePath sourceFile = workingDirectory.pathAppended(relativeFile);
    // an empty ref denotes the index version, "git show :<file>"
    baseline.fetchText = [workingDirectory, ref, relativeFile, sourceFile](
                             const DiffEditor::InlineDiffBaseline::TextCallback &callback) {
        gitClient().enqueueCommand(
            {workingDirectory,
             {"show", ref + ":" + relativeFile},
             RunFlag::NoOutput | RunFlag::ForceCLocale,
             {},
             gitClient().encoding(EncodingSource, sourceFile),
             [workingDirectory, ref, relativeFile, sourceFile,
              callback](const CommandResult &result) {
                 if (result.result() == ProcessResult::FinishedWithSuccess) {
                     callback(result.cleanedStdOut());
                     return;
                 }
                 // a file that does not exist in the baseline revision (e.g.
                 // untracked, or newly added when comparing against HEAD) is
                 // all additions, not an error
                 const QString error = result.cleanedStdErr();
                 if (error.contains("does not exist in")
                     || error.contains("exists on disk, but not in")) {
                     callback(QString());
                     return;
                 }
                 // an unmerged path has no stage 0 in the index; compare
                 // against "ours" (stage 2), which is what the working tree
                 // is being resolved against
                 if (ref.isEmpty() && error.contains("not at stage 0")) {
                     gitClient().enqueueCommand(
                         {workingDirectory,
                          {"show", ":2:" + relativeFile},
                          RunFlag::NoOutput | RunFlag::ForceCLocale,
                          {},
                          gitClient().encoding(EncodingSource, sourceFile),
                          [callback](const CommandResult &oursResult) {
                              if (oursResult.result() == ProcessResult::FinishedWithSuccess)
                                  callback(oursResult.cleanedStdOut());
                              else
                                  callback(Utils::ResultError(oursResult.cleanedStdErr()));
                          }});
                     return;
                 }
                 callback(Utils::ResultError(error));
             }});
    };
    // let the read only baseline view annotate its lines with the blame at
    // the baseline revision, so that history can be followed further. The
    // index (empty ref) has no revision of its own, so blame its committed
    // state (HEAD), which matches the index unless there are staged changes.
    const QString blameRef = ref.isEmpty() ? QString("HEAD") : ref;
    baseline.setupBaselineView = [workingDirectory, blameRef, relativeFile,
                                  sourceFile](TextEditor::TextEditorWidget *widget) {
        new BaselineBlame(widget, workingDirectory, blameRef, relativeFile, sourceFile);
    };
    return baseline;
}

void GitClient::diffBranch(const FilePath &workingDirectory, const QString &branchName) const
{
    const QString title = Tr::tr("Git Diff Branch \"%1\"").arg(branchName);
    const QString documentId = gitDocumentId(".DiffBranch.") + branchName;
    requestReload(documentId, workingDirectory, title, workingDirectory,
                  [branchName](IDocument *doc) {
        return new GitDiffEditorController(doc, branchName, {}, {});
    });
}

void GitClient::openMergeEditor(const FilePath &workingDirectory, const QString &fileName)
{
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(workingDirectory);
    const FilePath filePath = workingDirectory.resolvePath(fileName);
    if (!openInternalMergeEditor(topLevel, filePath))
        EditorManager::openEditor(filePath);
}

void GitClient::merge(const FilePath &workingDirectory, const QStringList &unmergedFileNames)
{
    if (settings().useInternalMergeTool()) {
        QStringList files = unmergedFileNames;
        if (files.isEmpty()) {
            QString statusOutput;
            if (gitStatus(workingDirectory, ShowAll, &statusOutput) != StatusResult::Failed) {
                const ParsedRepoStatus status = parsePorcelainStatus(statusOutput);
                const VcsFileStatusList conflictedFiles = Utils::filtered(
                    status.fileStatus, [](const VcsFileStatus &file) {
                        return file.section == VcsFileStatus::Section::Conflicted;
                    });
                files = Utils::transform(conflictedFiles, [](const VcsFileStatus &file) {
                    return file.relativePath;
                });
            }
        }

        for (const QString &file : std::as_const(files))
            openMergeEditor(workingDirectory, file);
        return;
    }

    startMergeTool(workingDirectory, unmergedFileNames);
}

void GitClient::status(const FilePath &workingDirectory)
{
    QString output;
    QString errorMessage;
    if (gitStatus(workingDirectory, ShowAll, &output, &errorMessage) == StatusResult::Failed) {
        VcsOutputWindow::appendError(workingDirectory, errorMessage);
        return;
    }

    const ParsedRepoStatus status = parsePorcelainStatus(output);
    VcsOutputWindow::appendText(workingDirectory, Tr::tr("Git status"));
    const QString branchLine = output.section('\n', 0, 0);
    if (branchLine.startsWith("## "))
        VcsOutputWindow::appendSilently(workingDirectory,
                                        Tr::tr("On branch %1").arg(branchLine.mid(3)));

    using FileState = Core::VcsFileState;
    const auto stateText = [](FileState state) {
        switch (state) {
        case FileState::Untracked: return Tr::tr("Untracked");
        case FileState::Added: return Tr::tr("Added");
        case FileState::Modified: return Tr::tr("Modified");
        case FileState::Deleted: return Tr::tr("Deleted");
        case FileState::Renamed: return Tr::tr("Renamed");
        case FileState::Unmerged: return Tr::tr("Unmerged");
        case FileState::Unknown: break;
        }
        return Tr::tr("Unknown");
    };
    const auto stateColor = [](FileState state) {
        switch (state) {
        case FileState::Untracked: return creatorColor(Theme::VcsBase_FileUntracked_TextColor);
        case FileState::Added: return creatorColor(Theme::VcsBase_FileAdded_TextColor);
        case FileState::Modified: return creatorColor(Theme::VcsBase_FileModified_TextColor);
        case FileState::Deleted: return creatorColor(Theme::VcsBase_FileDeleted_TextColor);
        case FileState::Renamed: return creatorColor(Theme::VcsBase_FileRenamed_TextColor);
        case FileState::Unmerged: return creatorColor(Theme::VcsBase_FileUnmerged_TextColor);
        case FileState::Unknown: break;
        }
        return creatorColor(Theme::VcsBase_FileStatusUnknown_TextColor);
    };

    QStringList files = status.modifiedFiles.keys();
    files.sort();
    QHash<FileState, int> summary;
    for (const QString &file : std::as_const(files)) {
        const FileState state = status.modifiedFiles.value(file);
        ++summary[state];
        const QString color = AnsiEscapeCodeHandler::ansiFromColor(stateColor(state));
        VcsOutputWindow::appendSilently(
            workingDirectory,
            color + stateText(state) + ": " + file + AnsiEscapeCodeHandler::noColor());
    }

    QStringList summaryItems;
    for (FileState state : {FileState::Modified, FileState::Added, FileState::Renamed,
                            FileState::Deleted, FileState::Unmerged, FileState::Untracked}) {
        const int count = summary.value(state);
        if (!count)
            continue;
        switch (state) {
        case FileState::Modified: summaryItems.append(Tr::tr("%1 modified").arg(count)); break;
        case FileState::Added: summaryItems.append(Tr::tr("%1 added").arg(count)); break;
        case FileState::Renamed: summaryItems.append(Tr::tr("%1 renamed").arg(count)); break;
        case FileState::Deleted: summaryItems.append(Tr::tr("%1 deleted").arg(count)); break;
        case FileState::Unmerged: summaryItems.append(Tr::tr("%1 unmerged").arg(count)); break;
        case FileState::Untracked: summaryItems.append(Tr::tr("%1 untracked").arg(count)); break;
        case FileState::Unknown: break;
        }
    }
    const QString summaryText = summaryItems.isEmpty()
                                    ? Tr::tr("No changes")
                                    : Tr::tr("Summary: %1").arg(summaryItems.join(", "));
    VcsOutputWindow::appendSilently(workingDirectory, summaryText);
}

void GitClient::fullStatus(const FilePath &workingDirectory)
{
    enqueueCommand({workingDirectory, {"status", "-u"}, RunFlag::ShowStdOut});
}

static QStringList normalLogArguments()
{
    const ColorNames colors = GitClient::colorNames();
    const QString logArgs = QStringLiteral(
                "--pretty=format:"
                "commit %C(%1)%H%Creset%C(%2)% d%Creset%n"
                "Author: %C(%3)%aN <%aE>%Creset%n"
                "Date:   %C(%4)%cD%Creset%n%n"
                "%C(%5)%w(0,4,4)%s%Creset%n%n%b"
                ).arg(colors.hash, colors.decoration, colors.author, colors.date, colors.subject);
    return {logArgs};
}

void GitClient::log(const FilePath &workingDirectory, const QString &fileName,
                    bool enableAnnotationContextMenu, const QStringList &args)
{
    QString msgArg;
    if (!fileName.isEmpty())
        msgArg = fileName;
    else if (!args.isEmpty() && !args.first().startsWith('-'))
        msgArg = args.first();
    else
        msgArg = workingDirectory.toUrlishString();
    // Creating document might change the referenced workingDirectory. Store a copy and use it.
    const FilePath workingDir = workingDirectory;
    const QString title = Tr::tr("Git Log \"%1\"").arg(msgArg);
    const Id editorId = Git::Constants::GIT_LOG_EDITOR_ID;
    const FilePath sourceFile = VcsBaseEditor::getSource(workingDir, fileName);
    GitEditorWidget *editor = static_cast<GitEditorWidget *>(createVcsEditor(
        editorId, title, sourceFile, encoding(EncodingLogOutput, sourceFile), "logTitle", msgArg));
    VcsBaseEditorConfig *argWidget = editor->editorConfig();
    if (!argWidget) {
        argWidget = new GitLogConfig(!fileName.isEmpty(), editor);
        argWidget->setBaseArguments(args);
        connect(argWidget, &VcsBaseEditorConfig::commandExecutionRequested, this,
                [this, workingDir, fileName, enableAnnotationContextMenu, args] {
            log(workingDir, fileName, enableAnnotationContextMenu, args);
        });
        editor->setEditorConfig(argWidget);
    }
    editor->setFileLogAnnotateEnabled(enableAnnotationContextMenu);
    editor->setWorkingDirectory(workingDir);

    QStringList arguments = {"log", decorateOption, colorOption};
    int logCount = settings().logCount();
    if (logCount > 0)
        arguments << "-n" << QString::number(logCount);

    arguments << argWidget->arguments();
    if (arguments.contains(patchOption)) {
        arguments.removeAll(colorOption);
        editor->setHighlightingEnabled(true);
    } else {
        editor->setHighlightingEnabled(false);
    }

    // remove conflicting "all branches" and "follow" options when "log for line" is requested
    const bool isLogForLine =
        Utils::anyOf(arguments, [](const QString &arg) { return arg.startsWith("-L "); });
    if (isLogForLine) {
        arguments.removeAll(allBranchesOption);
        arguments.removeAll(followOption);
    }

    if (!arguments.contains(graphOption) && !arguments.contains(patchOption))
        arguments << normalLogArguments();

    const QString authorValue = editor->authorValue();
    if (!authorValue.isEmpty())
        arguments << "--author=" + ProcessArgs::quoteArg(authorValue);

    const QString grepValue = editor->grepValue();
    if (!grepValue.isEmpty())
        arguments << "--grep=" + ProcessArgs::quoteArg(grepValue);

    const QString pickaxeValue = editor->pickaxeValue();
    if (!pickaxeValue.isEmpty())
        arguments << "-S" << ProcessArgs::quoteArg(pickaxeValue);

    if (!editor->caseSensitive())
        arguments << "-i";

    if (!fileName.isEmpty() && !isLogForLine)
        arguments << "--" << fileName;

    executeInEditor(workingDir, arguments, editor);
}

void GitClient::reflog(const FilePath &workingDirectory, const QString &ref)
{
    const QString title = Tr::tr("Git Reflog \"%1\"").arg(workingDirectory.toUserOutput());
    const Id editorId = Git::Constants::GIT_REFLOG_EDITOR_ID;
    // Creating document might change the referenced workingDirectory. Store a copy and use it.
    const FilePath workingDir = workingDirectory;
    GitEditorWidget *editor = static_cast<GitEditorWidget *>(
                createVcsEditor(editorId, title, workingDir, encoding(EncodingLogOutput),
                                "reflogRepository", workingDir.toUrlishString()));
    VcsBaseEditorConfig *argWidget = editor->editorConfig();
    if (!argWidget) {
        argWidget = new GitRefLogConfig(editor);
        if (!ref.isEmpty())
            argWidget->setBaseArguments({ref});
        connect(argWidget, &VcsBaseEditorConfig::commandExecutionRequested, this,
                [this, workingDir, ref] { reflog(workingDir, ref); });
        editor->setEditorConfig(argWidget);
    }
    editor->setWorkingDirectory(workingDir);

    QStringList arguments = {"reflog", noColorOption, decorateOption};
    arguments << argWidget->arguments();
    int logCount = settings().logCount();
    if (logCount > 0)
        arguments << "-n" << QString::number(logCount);

    executeInEditor(workingDir, arguments, editor);
}

static inline QString msgCannotShow(const QString &hash)
{
    return Tr::tr("Cannot describe \"%1\".").arg(hash);
}

void GitClient::show(const FilePath &source, const QString &id, const QString &name)
{
    FilePath workingDirectory = source.isDir() ? source.absoluteFilePath() : source.absolutePath();

    if (!isValidRevision(id)) {
        VcsOutputWindow::appendError(workingDirectory, msgCannotShow(id));
        return;
    }

    const QString title = Tr::tr("Git Show \"%1\"").arg(name.isEmpty() ? id : name);
    workingDirectory = workingDirectoryForShow(workingDirectory);
    const QString documentId = gitDocumentId(".Show.") + id;
    requestReload(documentId, source, title, workingDirectory,
                  [id](IDocument *doc) { return new ShowController(doc, id); });
}

void GitClient::archive(const FilePath &workingDirectory, QString commit)
{
    FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    if (repoDirectory.isEmpty())
        repoDirectory = workingDirectory;
    const QString repoName = repoDirectory.fileName();

    QHash<QString, QString> filters;
    QString selectedFilter;
    auto appendFilter = [&filters, &selectedFilter](const QString &name, bool isSelected){
        const auto mimeType = Utils::mimeTypeForName(name);
        const auto filterString = mimeType.filterString();
        filters.insert(filterString, "." + mimeType.preferredSuffix());
        if (isSelected)
            selectedFilter = filterString;
    };

    bool windows = HostOsInfo::isWindowsHost();
    appendFilter("application/zip", windows);
    appendFilter("application/x-compressed-tar", !windows);

    QString output;
    if (synchronousRevParseCmd(repoDirectory, commit, &output))
        commit = output.trimmed();

    FilePath archiveName = FileUtils::getSaveFilePath(
                Tr::tr("Generate %1 archive").arg(repoName),
                repoDirectory.pathAppended(QString("../%1-%2").arg(repoName, commit.left(8))),
                filters.keys().join(";;"),
                &selectedFilter);
    if (archiveName.isEmpty())
        return;
    const QString extension = filters.value(selectedFilter);
    FilePath archive = archiveName;
    if (extension != "." + archive.completeSuffix())
        archive = archive.stringAppended(extension);

    if (archive.exists()) {
        if (QMessageBox::warning(ICore::dialogParent(), Tr::tr("Overwrite?"),
            Tr::tr("An item named \"%1\" already exists at this location. "
               "Do you want to overwrite it?").arg(archive.toUserOutput()),
            QMessageBox::Yes | QMessageBox::No) == QMessageBox::No) {
            return;
        }
    }

    enqueueCommand({workingDirectory, {"archive", commit, "-o", archive.path()},
                    RunFlag::ShowStdOut});
}

void GitClient::annotate(const Utils::FilePath &workingDir, const QString &file, int lineNumber,
                         const QString &revision, const QStringList &extraOptions, int firstLine)
{
    const Id editorId = Git::Constants::GIT_BLAME_EDITOR_ID;
    const QString id = VcsBaseEditor::getTitleId(workingDir, {file}, revision);
    const QString title = Tr::tr("Git Blame \"%1\"").arg(id);
    const FilePath sourceFile = VcsBaseEditor::getSource(workingDir, file);

    VcsBaseEditorWidget *editor = createVcsEditor(editorId, title, sourceFile,
            encoding(EncodingSource, sourceFile), "blameFileName", id);
    VcsBaseEditorConfig *argWidget = editor->editorConfig();
    if (!argWidget) {
        argWidget = new GitBlameConfig(editor);
        argWidget->setBaseArguments(extraOptions);
        connect(argWidget, &VcsBaseEditorConfig::commandExecutionRequested, this,
                [this, workingDir, file, revision, extraOptions] {
            const int line = VcsBaseEditor::lineNumberOfCurrentEditor();
            annotate(workingDir, file, line, revision, extraOptions);
        });
        editor->setEditorConfig(argWidget);
    }

    editor->setWorkingDirectory(workingDir);
    QStringList arguments = {"blame", "--root", "--show-name", "--show-number"};
    arguments << argWidget->arguments();
    if (!revision.isEmpty())
        arguments << revision;
    arguments << "--" << file;
    editor->setDefaultLineNumber(lineNumber);
    if (firstLine > 0)
        editor->setFirstLineNumber(firstLine);
    executeInEditor(workingDir, arguments, editor);
}

void GitClient::checkout(const FilePath &workingDirectory, const QString &ref, StashMode stashMode,
                         const CommandHandler &handler)
{
    if (stashMode == StashMode::TryStash && !beginStashScope(workingDirectory, "Checkout"))
        return;

    const QStringList arguments = setupCheckoutArguments(workingDirectory, ref);
    const auto commandHandler = [this, stashMode, workingDirectory, handler](const CommandResult &result) {
        if (stashMode == StashMode::TryStash)
            endStashScope(workingDirectory);
        if (result.result() == ProcessResult::FinishedWithSuccess)
            updateSubmodulesIfNeeded(workingDirectory, true);
        if (handler)
            handler(result);
    };
    enqueueCommand({workingDirectory, arguments,
                    RunFlag::ShowStdOut | RunFlag::ExpectRepoChanges | RunFlag::ShowSuccessMessage,
                    {}, {}, commandHandler});
}

/* method used to setup arguments for checkout, in case user wants to create local branch */
QStringList GitClient::setupCheckoutArguments(const FilePath &workingDirectory,
                                              const QString &ref)
{
    QStringList arguments = {"checkout", ref};

    QStringList localBranches = synchronousRepositoryBranches(workingDirectory.path());
    if (localBranches.contains(ref))
        return arguments;

    if (Utils::CheckableMessageBox::question(
            Tr::tr("Create Local Branch") /*title*/,
            Tr::tr("Would you like to create a local branch?") /*message*/,
            Key("Git.CreateLocalBranchOnCheckout"), /* decider */
            QMessageBox::Yes | QMessageBox::No /*buttons*/,
            QMessageBox::No /*default button*/,
            QMessageBox::No /*button to save*/)
        != QMessageBox::Yes) {
        return arguments;
    }

    if (synchronousCurrentLocalBranch(workingDirectory).isEmpty()) {
        if (!localBranches.isEmpty())
            localBranches.removeFirst();
    }

    QString refSha;
    if (!synchronousRevParseCmd(workingDirectory, ref, &refSha))
        return arguments;

    QString output;
    const QStringList forEachRefArgs = {"refs/remotes/", "--format=%(objectname) %(refname:short)"};
    if (!synchronousForEachRefCmd(workingDirectory, forEachRefArgs, &output))
        return arguments;

    QString remoteBranch;
    const QString head("/HEAD");

    const QStringList refs = output.split('\n');
    for (const QString &singleRef : refs) {
        if (singleRef.startsWith(refSha)) {
            // branch name might be origin/foo/HEAD
            if (!singleRef.endsWith(head) || singleRef.count('/') > 1) {
                remoteBranch = singleRef.mid(refSha.size() + 1);
                if (remoteBranch == ref)
                    break;
            }
        }
    }

    QString target = remoteBranch;
    BranchTargetType targetType = BranchTargetType::Remote;
    if (remoteBranch.isEmpty()) {
        target = ref;
        targetType = BranchTargetType::Commit;
    }
    const QString suggestedName = suggestedLocalBranchName(
                workingDirectory, localBranches, target, targetType);
    BranchAddDialog branchAddDialog(localBranches, BranchAddDialog::Type::AddBranch, ICore::dialogParent());
    branchAddDialog.setBranchName(suggestedName);
    branchAddDialog.setTrackedBranchName(remoteBranch, true);

    if (branchAddDialog.exec() != QDialog::Accepted)
        return arguments;

    arguments.removeLast();
    arguments << "-b" << branchAddDialog.branchName();
    if (branchAddDialog.track())
        arguments << "--track" << remoteBranch;
    else
        arguments << "--no-track" << ref;

    return arguments;
}

void GitClient::reset(const FilePath &workingDirectory, const QString &argument, const QString &commit)
{
    QStringList arguments = {"reset", argument};
    if (!commit.isEmpty())
        arguments << commit;

    const RunFlags flags = RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage
                           | RunFlag::ExpectRepoChanges;

    const auto isHard = [argument] { return argument == "--hard"; };

    const Storage<StatusResultData> statusResultStorage;

    const auto onStatusDone = [statusResultStorage] {
        if (statusResultStorage->result == StatusResult::Unchanged)
            return true;

        return QMessageBox::question(
                   Core::ICore::dialogParent(), Tr::tr("Reset"),
                   Tr::tr("All changes in working directory will be discarded. Are you sure?"),
                   QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };

    const Group recipe {
        If (isHard) >> Then {
            statusResultStorage,
            statusTask(workingDirectory, StatusModes(NoUntracked | NoSubmodules), statusResultStorage),
            onGroupDone(onStatusDone, CallDoneFlag::OnSuccess)
        },
        commandTask({workingDirectory, arguments, flags})
    };

    enqueueTask(recipe);
}

void GitClient::removeStaleRemoteBranches(const FilePath &workingDirectory, const QString &remote)
{
    const QStringList arguments = {"remote", "prune", remote};
    const auto commandHandler = [workingDirectory](const CommandResult &result) {
        if (result.result() == ProcessResult::FinishedWithSuccess)
            updateBranches(workingDirectory);
    };
    enqueueCommand({workingDirectory, arguments,
                    RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage, {}, {}, commandHandler});
}

void GitClient::recoverDeletedFiles(const FilePath &workingDirectory)
{
    const auto commandHandler = [this, workingDirectory](const CommandResult &result) {
        if (result.result() == ProcessResult::FinishedWithSuccess) {
            const QString stdOut = result.cleanedStdOut().trimmed();
            if (stdOut.isEmpty()) {
                VcsOutputWindow::appendError(workingDirectory, Tr::tr("Nothing to recover"));
                return;
            }
            const QStringList files = stdOut.split('\n');
            synchronousCheckoutFiles(workingDirectory, files, QString(), nullptr, false);
            VcsOutputWindow::appendMessage(workingDirectory, Tr::tr("Files recovered"));
        }
    };
    enqueueCommand({workingDirectory, {"ls-files", "--deleted"}, RunFlag::SuppressCommandLogging,
                    {}, {}, commandHandler});
}

void GitClient::addFile(const FilePath &workingDirectory, const QString &fileName,
                        const VcsBase::CommandHandler &handler)
{
    enqueueCommand({workingDirectory, {"add", "--", fileName}, RunFlag::None, {}, {}, handler});
}

Result<QString> GitClient::synchronousLog(const FilePath &workingDirectory,
                                          const QStringList &arguments,
                                          RunFlags flags)
{
    QStringList allArguments = {"log", "--no-show-signature", noColorOption};

    allArguments.append(arguments);

    const CommandResult result = vcsSynchronousExec(workingDirectory, allArguments, flags,
                        vcsTimeoutS(), encoding(EncodingLogOutput, workingDirectory));
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return result.cleanedStdOut();

    QString errorMessage;
    msgCannotRun(workingDirectory, Tr::tr("Cannot obtain log of \"%1\": %2")
                 .arg(workingDirectory.toUserOutput(), result.cleanedStdErr()), &errorMessage);
    return ResultError(errorMessage);
}

bool GitClient::synchronousAdd(const FilePath &workingDirectory,
                               const QStringList &files,
                               const QStringList &extraOptions)
{
    QStringList args{"add"};
    args += extraOptions;
    args += "--";
    args += files;
    return vcsSynchronousExec(workingDirectory, args).result()
            == ProcessResult::FinishedWithSuccess;
}

bool GitClient::synchronousDelete(const FilePath &workingDirectory,
                                  bool force,
                                  const QStringList &files)
{
    QStringList arguments = {"rm"};
    if (force)
        arguments << "--force";
    arguments << "--";
    arguments.append(files);
    return vcsSynchronousExec(workingDirectory, arguments).result()
            == ProcessResult::FinishedWithSuccess;
}

bool GitClient::synchronousMove(
    const FilePath &workingDirectory, const FilePath &from, const FilePath &to)
{
    return vcsSynchronousExec(workingDirectory, {"mv", from.path(), to.path()}).result()
            == ProcessResult::FinishedWithSuccess;
}

bool GitClient::synchronousReset(const FilePath &workingDirectory,
                                 const QStringList &files,
                                 QString *errorMessage)
{
    QStringList arguments = {"reset"};
    if (files.isEmpty())
        arguments << "--hard";
    else
        arguments << HEAD << "--" << files;

    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments,
                                                    RunFlag::ExpectRepoChanges);
    const QString stdOut = result.cleanedStdOut();
    VcsOutputWindow::appendSilently(workingDirectory, stdOut);
    // Note that git exits with 1 even if the operation is successful
    // Assume real failure if the output does not contain "foo.cpp modified"
    // or "Unstaged changes after reset" (git 1.7.0).
    if (result.result() != ProcessResult::FinishedWithSuccess
        && (!stdOut.contains("modified") && !stdOut.contains("Unstaged changes after reset"))) {
        if (files.isEmpty()) {
            msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), errorMessage);
        } else {
            msgCannotRun(workingDirectory,
                         Tr::tr("Cannot reset %n files in \"%1\": %2", nullptr, files.size())
                            .arg(workingDirectory.toUserOutput(), result.cleanedStdErr()),
                         errorMessage);
        }
        return false;
    }
    return true;
}

bool GitClient::synchronousCommit(const FilePath &workingDirectory, const QString &message)
{
    const CommandResult result = vcsSynchronousExec(
        workingDirectory,
        QStringList{"commit", "-m", message},
        RunFlag::ShowSuccessMessage | RunFlag::ExpectRepoChanges);
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    VcsOutputWindow::appendError(workingDirectory,
                                 Tr::tr("Cannot commit: %1").arg(result.cleanedStdErr()));
    return false;
}

// Initialize repository
bool GitClient::synchronousInit(const FilePath &workingDirectory)
{
    const CommandResult result = vcsSynchronousExec(workingDirectory, QStringList{"init"});
    // '[Re]Initialized...'
    VcsOutputWindow::appendSilently(workingDirectory, result.cleanedStdOut());
    if (result.result() == ProcessResult::FinishedWithSuccess) {
        resetCachedVcsInfo(workingDirectory);
        return true;
    }
    return false;
}

FilePath GitClient::findGitignoreFor(const FilePath &workingDirectory) const
{
    const FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    return repoDirectory.pathAppended(gitIgnoreFile);
}

bool GitClient::synchronousAddGitignore(const FilePath &workingDirectory, CreateGitIgnore create)
{
    const FilePath gitIgnoreDestination = workingDirectory.pathAppended(gitIgnoreFile);

    auto intentToAddGitignore = [this, workingDirectory, gitIgnoreDestination] {
        return synchronousAdd(workingDirectory, {gitIgnoreDestination.fileName()}, {"--intent-to-add"});
    };

    if (gitIgnoreDestination.exists())
        return intentToAddGitignore();

    Core::GeneratedFile gitIgnoreFile(gitIgnoreDestination);

    if (create == CreateGitIgnore::Template) {
        const FilePath gitIgnoreTemplate =
            Core::ICore::resourcePath().pathAppended("templates/wizards/projects/git.ignore");

        if (!QTC_GUARD(gitIgnoreTemplate.exists()))
            return false;

        gitIgnoreFile.setBinaryContents(*gitIgnoreTemplate.fileContents());
    }

    if (const Result<> res = gitIgnoreFile.write(); !res) {
        VcsOutputWindow::appendError(workingDirectory, res.error());
        return false;
    }

    return intentToAddGitignore();
}

/* Checkout, supports:
 * git checkout -- <files>
 * git checkout revision -- <files>
 * git checkout revision -- . */
bool GitClient::synchronousCheckoutFiles(const FilePath &workingDirectory, QStringList files,
                                         QString revision, QString *errorMessage,
                                         bool revertStaging)
{
    if (revertStaging && revision.isEmpty())
        revision = HEAD;
    if (files.isEmpty())
        files = QStringList(".");
    QStringList arguments = {"checkout"};
    if (revertStaging)
        arguments << revision;
    arguments << "--" << files;
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments,
                                                    RunFlag::ExpectRepoChanges);
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;

    const QString fileArg = files.join(", ");
    //: Meaning of the arguments: %1: revision, %2: files, %3: repository,
    //: %4: Error message
    msgCannotRun(workingDirectory, Tr::tr("Cannot checkout \"%1\" of %2 in \"%3\": %4")
                 .arg(revision, fileArg, workingDirectory.toUserOutput(), result.cleanedStdErr()),
                 errorMessage);
    return false;
}

bool GitClient::synchronousRevListCmd(const FilePath &workingDirectory, const QStringList &extraArguments,
                                      QString *output, QString *errorMessage) const
{
    const QStringList arguments = QStringList({"rev-list", noColorOption}) + extraArguments;
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, RunFlag::NoOutput);
    if (result.result() != ProcessResult::FinishedWithSuccess) {
        msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), errorMessage);
        return false;
    }
    *output = result.cleanedStdOut();
    return true;
}

// Find out the immediate parent revisions of a revision of the repository.
// Might be several in case of merges.
bool GitClient::synchronousParentRevisions(const FilePath &workingDirectory,
                                           const QString &revision,
                                           QStringList *parents,
                                           QString *errorMessage) const
{
    if (parents && !isValidRevision(revision)) { // Not Committed Yet
        *parents = QStringList(HEAD);
        return true;
    }
    QString outputText;
    QString errorText;
    if (!synchronousRevListCmd(workingDirectory, {"--parents", "--max-count=1", revision},
                               &outputText, &errorText)) {
        *errorMessage = msgParentRevisionFailed(workingDirectory, revision, errorText);
        return false;
    }
    // Should result in one line of blank-delimited revisions, specifying current first
    // unless it is top.
    outputText.remove('\n');
    if (!splitCommitParents(outputText, nullptr, parents)) {
        *errorMessage = msgParentRevisionFailed(workingDirectory, revision, msgInvalidRevision());
        return false;
    }
    return true;
}

QString GitClient::synchronousShortDescription(const FilePath &workingDirectory, const QString &revision) const
{
    // HACK: The hopefully rare "_-_" will be replaced by quotes in the output,
    // leaving it in breaks command line quoting on Windows, see QTCREATORBUG-23208.
    const QString quoteReplacement = "_-_";

    // Short hash, author, subject
    const QString defaultShortLogFormat = "%h (%aN " + quoteReplacement + "%s";
    const int maxShortLogLength = 120;

    // Short hash, author, subject
    QString output = synchronousShortDescription(workingDirectory, revision, defaultShortLogFormat);
    output.replace(quoteReplacement, "\"");
    if (output != revision) {
        if (output.size() > maxShortLogLength) {
            output.truncate(maxShortLogLength);
            output.append("...");
        }
        output.append("\")");
    }
    return output;
}

QString GitClient::synchronousCurrentLocalBranch(const FilePath &workingDirectory) const
{
    QString branch;
    const CommandResult result = vcsSynchronousExec(workingDirectory, {"symbolic-ref", HEAD},
                                                    RunFlag::NoOutput);
    if (result.result() == ProcessResult::FinishedWithSuccess) {
        branch = result.cleanedStdOut().trimmed();
    } else {
        const FilePath gitDir = findGitDirForRepository(workingDirectory);
        const FilePath rebaseHead = gitDir / "rebase-merge/head-name";
        const Result<QByteArray> head = rebaseHead.fileContents();
        if (head.has_value())
            branch = QString::fromUtf8(*head).trimmed();
    }
    if (!branch.isEmpty()) {
        const QString refsHeadsPrefix = "refs/heads/";
        if (branch.startsWith(refsHeadsPrefix)) {
            branch.remove(0, refsHeadsPrefix.size());
            return branch;
        }
    }
    return {};
}


static GitClient::CommandInProgress commandInProgressForGitDir(const FilePath &gitDir)
{
    if (gitDir.pathAppended("MERGE_HEAD").exists())
        return GitClient::Merge;
    if (gitDir.pathAppended("rebase-apply").exists())
        return GitClient::Rebase;
    if (gitDir.pathAppended("rebase-merge").exists())
        return GitClient::RebaseMerge;
    if (gitDir.pathAppended("REVERT_HEAD").exists())
        return GitClient::Revert;
    if (gitDir.pathAppended("CHERRY_PICK_HEAD").exists())
        return GitClient::CherryPick;
    return GitClient::NoCommand;
}

static QString descriptionForCommandInProgress(GitClient::CommandInProgress command)
{
    switch (command) {
    case GitClient::NoCommand:
        break;
    case GitClient::Rebase:
    case GitClient::RebaseMerge:
        return Tr::tr("REBASING");
    case GitClient::Revert:
        return Tr::tr("REVERTING");
    case GitClient::CherryPick:
        return Tr::tr("CHERRY-PICKING");
    case GitClient::Merge:
        return Tr::tr("MERGING");
    }
    return {};
}

struct TopicSnapshot
{
    FilePaths watchedPaths;
    QString fingerprint;
    QString rebaseBranch;
    QString operation;
    GitClient::CommandInProgress command = GitClient::NoCommand;
};

static TopicSnapshot topicSnapshot(const FilePath &repository, const FilePath &gitDir,
                                   const FilePath &commonDir)
{
    TopicSnapshot result;
    FilePaths paths{repository / ".git", gitDir, commonDir,
                    gitDir / "HEAD", gitDir / "commondir", commonDir / "packed-refs",
                    commonDir / "refs", commonDir / "refs/tags", commonDir / "refs/remotes",
                    commonDir / "reftable", gitDir / "rebase-merge",
                    gitDir / "rebase-apply", gitDir / "rebase-merge/head-name",
                    gitDir / "rebase-apply/head-name", gitDir / "MERGE_HEAD",
                    gitDir / "REVERT_HEAD", gitDir / "CHERRY_PICK_HEAD"};
    for (const FilePath &pointer : {repository / ".git", gitDir / "commondir"}) {
        if (pointer.isFile()) {
            if (const Result<QByteArray> data = pointer.fileContents(); data)
                result.fingerprint += QString::fromUtf8(*data);
        }
    }
    const Result<QByteArray> head = (gitDir / "HEAD").fileContents();
    if (head) {
        result.fingerprint += QString::fromUtf8(*head);
        if (head->startsWith("ref: ")) {
            FilePath ref = commonDir / QString::fromUtf8(head->mid(5).trimmed());
            paths.append(ref);
            if (const Result<QByteArray> value = ref.fileContents(); value)
                result.fingerprint += QString::fromUtf8(*value);
            // A branch may be stored in nested directories or only in packed-refs.
            while (ref != commonDir && ref.isChildOf(commonDir)) {
                ref = ref.parentDir();
                paths.append(ref);
            }
        }
    }
    for (const FilePath &path : std::as_const(paths)) {
        if (!path.exists())
            continue;
        result.fingerprint += path.path();
        // Metadata-directory notifications also include unrelated index/lock writes.
        if (path != gitDir && path != commonDir && path != repository / ".git")
            result.fingerprint += path.lastModified().toString(Qt::ISODateWithMs)
                                  + QString::number(path.fileSize());
        if (path.isLocal() && !result.watchedPaths.contains(path))
            result.watchedPaths.append(path);
    }
    for (const char *name : {"rebase-merge/head-name", "rebase-apply/head-name"}) {
        if (const Result<QByteArray> data = (gitDir / QString::fromLatin1(name)).fileContents(); data) {
            result.rebaseBranch = QString::fromUtf8(data->trimmed());
            result.fingerprint += result.rebaseBranch;
            break;
        }
    }
    result.command = commandInProgressForGitDir(gitDir);
    result.operation = descriptionForCommandInProgress(result.command);
    return result;
}

static QString topicFromHeadRefs(const QString &output)
{
    const QStringList lines = output.split('\n');
    QString head;
    for (const QString &line : lines) {
        if (line.endsWith(" HEAD")) {
            head = line.left(line.indexOf(' '));
            break;
        }
    }
    if (head.isEmpty())
        return {};
    QString remote;
    for (const QString &line : lines) {
        const int separator = line.indexOf(' ');
        if (separator < 0 || line.left(separator) != head)
            continue;
        QString ref = line.mid(separator + 1);
        if (ref.endsWith("^{}"))
            ref.chop(3);
        if (ref.startsWith("refs/tags/")) {
            return ref.mid(10);
        }
        if (ref.startsWith("refs/remotes/"))
            remote = ref.mid(13);
    }
    return remote;
}

QString GitClient::synchronousTopicForExpansion(const FilePath &repository) const
{
    QString topic = synchronousCurrentLocalBranch(repository);
    if (topic.isEmpty()) {
        const CommandResult refs = vcsSynchronousExec(
            repository, {"show-ref", "--head", "--dereference"}, RunFlag::NoOutput);
        if (refs.result() == ProcessResult::FinishedWithSuccess)
            topic = topicFromHeadRefs(refs.cleanedStdOut());
        if (topic.isEmpty()) {
            const CommandResult describe
                = vcsSynchronousExec(repository, QStringList{"describe"}, RunFlag::NoOutput);
            if (describe.result() == ProcessResult::FinishedWithSuccess)
                topic = describe.cleanedStdOut().trimmed();
            if (topic.isEmpty())
                topic = Tr::tr("Detached HEAD");
        }
    }
    const QString operation = descriptionForCommandInProgress(checkCommandInProgress(repository));
    if (!operation.isEmpty())
        topic += " (" + operation + ')';
    return topic;
}

void GitClient::asynchronousTopic(
    const FilePath &workingDirectory,
    const std::function<void(const TopicResult &)> &callback,
    IVersionControl::TopicRefresh refresh)
{
    struct TopicInfo {
        FilePath gitDir;
        FilePath commonDir;
        TopicSnapshot before;
        TopicSnapshot after;
        QString topic;
        QString error;
        CachedTopic cached;
        QString previousFingerprint;
        QString previousTopic;
        bool reused = false;
    };
    const Storage<TopicInfo> storage;
    const auto setup = [this, workingDirectory](Process &process, const QStringList &arguments) {
        process.setEncoding(TextEncoding::Utf8);
        setupCommand(process, workingDirectory, arguments);
    };
    const auto onDirectoriesSetup = [this, workingDirectory, setup, storage, refresh](Process &process) {
        const CachedTopic cached = m_topicCache.value(workingDirectory);
        storage->previousFingerprint = cached.fingerprint;
        storage->previousTopic = cached.topic;
        if (refresh == IVersionControl::TopicRefresh::ReuseDirectories
            && !cached.expires.hasExpired()) {
            storage->cached = cached;
            storage->gitDir = cached.gitDir;
            storage->commonDir = cached.commonDir;
            return SetupResult::StopWithSuccess;
        }
        setup(process, {"rev-parse", "--git-dir", "--git-common-dir"});
        return SetupResult::Continue;
    };
    const auto onDirectoriesUncachedSetup = [setup](Process &process) {
        setup(process, {"rev-parse", "--git-dir", "--git-common-dir"});
    };
    const auto onDirectoriesDone = [workingDirectory, storage](const Process &process) {
        const QStringList directories = process.cleanedStdOut().trimmed().split('\n');
        if (process.result() != ProcessResult::FinishedWithSuccess || directories.size() != 2) {
            storage->error = process.cleanedStdErr();
            return DoneResult::Error;
        }
        storage->gitDir = workingDirectory.resolvePath(directories.at(0));
        storage->commonDir = workingDirectory.resolvePath(directories.at(1));
        return DoneResult::Success;
    };
    const auto onSnapshotSetup = [workingDirectory, storage](Async<TopicSnapshot> &task) {
        task.setFutureSynchronizer(Utils::futureSynchronizer());
        task.setConcurrentCallData(topicSnapshot, workingDirectory, storage->gitDir,
                                   storage->commonDir);
    };
    const auto onBeforeDone = [storage](const Async<TopicSnapshot> &task) {
        storage->before = task.result();
    };
    const auto onAfterDone = [storage](const Async<TopicSnapshot> &task) {
        storage->after = task.result();
    };
    const auto onBranchSetup = [setup](Process &process) {
        setup(process, {"symbolic-ref", "--quiet", "HEAD"});
    };
    const auto onBranchDone = [storage](const Process &process) {
        QString branch = process.result() == ProcessResult::FinishedWithSuccess
                             ? process.cleanedStdOut().trimmed() : storage->before.rebaseBranch;
        if (branch.isEmpty())
            return DoneResult::Error;
        if (branch.startsWith("refs/heads/"))
            branch.remove(0, 11);
        storage->topic = branch;
        return DoneResult::Success;
    };
    const auto onRefsSetup = [setup](Process &process) {
        setup(process, {"show-ref", "--head", "--dereference"});
    };
    const auto onRefsDone = [storage](const Process &process) {
        if (process.result() != ProcessResult::FinishedWithSuccess)
            return DoneResult::Error;
        storage->topic = topicFromHeadRefs(process.cleanedStdOut());
        return storage->topic.isEmpty() ? DoneResult::Error : DoneResult::Success;
    };
    const auto onDescribeSetup = [setup](Process &process) {
        setup(process, {"describe"});
    };
    const auto onDescribeDone = [storage](const Process &process) {
        storage->topic = process.result() == ProcessResult::FinishedWithSuccess
                             ? process.cleanedStdOut().trimmed() : QString();
        if (storage->topic.isEmpty())
            storage->topic = Tr::tr("Detached HEAD");
        return DoneResult::Success;
    };
    const auto onResolveSetup = [storage] {
        if (!storage->cached.expires.hasExpired()
            && storage->cached.fingerprint == storage->before.fingerprint) {
            storage->topic = storage->cached.topic;
            storage->reused = true;
            return SetupResult::StopWithSuccess;
        }
        return SetupResult::Continue;
    };
    const auto onDone = [this, workingDirectory, storage, callback](DoneWith result) {
        const bool changed = storage->before.fingerprint != storage->after.fingerprint;
        if (result == DoneWith::Success) {
            if (!changed && !storage->reused) {
                // Expiry limits reuse, but the last delivered topic is still the baseline
                // for change detection. Evict only when admitting a new repository.
                if (m_topicCache.size() >= 128 && !m_topicCache.contains(workingDirectory)) {
                    const auto oldest = std::min_element(m_topicCache.begin(), m_topicCache.end(),
                        [](const CachedTopic &left, const CachedTopic &right) {
                            return left.expires < right.expires;
                        });
                    m_topicCache.erase(oldest);
                }
                m_topicCache[workingDirectory] = {storage->gitDir, storage->commonDir,
                    storage->after.fingerprint, storage->topic,
                    QDeadlineTimer(std::chrono::seconds(30))};
            }
            QString topic = storage->topic;
            if (!storage->after.operation.isEmpty())
                topic += " (" + storage->after.operation + ')';
            const bool metadataChanged = storage->previousFingerprint != storage->after.fingerprint
                                         || storage->previousTopic != storage->topic;
            callback({topic, storage->after.watchedPaths, storage->after.command,
                      changed, metadataChanged});
        } else {
            callback({ResultError(storage->error), storage->before.watchedPaths});
        }
    };
    const Group resolve {
        ProcessTask(onDirectoriesSetup, onDirectoriesDone),
        AsyncTask<TopicSnapshot>(onSnapshotSetup, onBeforeDone, CallDoneFlag::OnSuccess),
        If (QSyncTask([storage] {
            return !storage->cached.fingerprint.isEmpty()
                   && storage->cached.fingerprint != storage->before.fingerprint;
        })) >> Then {
            ProcessTask(onDirectoriesUncachedSetup, onDirectoriesDone),
            AsyncTask<TopicSnapshot>(onSnapshotSetup, onBeforeDone, CallDoneFlag::OnSuccess)
        },
        Group {
            onGroupSetup(onResolveSetup),
            stopOnSuccess,
            ProcessTask(onBranchSetup, onBranchDone),
            ProcessTask(onRefsSetup, onRefsDone),
            ProcessTask(onDescribeSetup, onDescribeDone)
        },
        AsyncTask<TopicSnapshot>(onSnapshotSetup, onAfterDone, CallDoneFlag::OnSuccess)
    };
    m_topicTaskRunner.enqueue({storage, onGroupDone(onDone),
                              resolve.withTimeout(std::chrono::seconds(10))});
}

bool GitClient::synchronousRevParseCmd(const FilePath &workingDirectory, const QString &ref,
                                       QString *output, QString *errorMessage) const
{
    const QStringList arguments = {"rev-parse", ref};
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, RunFlag::NoOutput);
    *output = result.cleanedStdOut().trimmed();
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), errorMessage);
    return false;
}

// Retrieve head revision
GroupItem GitClient::topRevision(const FilePath &workingDirectory,
    const std::function<void(const QString &, const QDateTime &)> &callback)
{
    const auto onProcessSetup = [this, workingDirectory](Process &process) {
        setupCommand(process, workingDirectory, {"show", "-s", "--pretty=format:%H:%ct", HEAD});
    };
    const auto onProcessDone = [callback](const Process &process) {
        const QStringList output = process.cleanedStdOut().trimmed().split(':');
        QDateTime dateTime;
        if (output.size() > 1) {
            bool ok = false;
            const qint64 timeT = output.at(1).toLongLong(&ok);
            if (ok)
                dateTime = QDateTime::fromSecsSinceEpoch(timeT);
        }
        callback(output.first(), dateTime);
    };

    return ProcessTask(onProcessSetup, onProcessDone, CallDoneFlag::OnSuccess);
}

bool GitClient::isRemoteCommit(const FilePath &workingDirectory, const QString &commit)
{
    const CommandResult result = vcsSynchronousExec(workingDirectory,
                                 {"branch", "-r", "--contains", commit}, RunFlag::NoOutput);
    return !result.rawStdOut().isEmpty();
}

// Format an entry in a one-liner for selection list using git log.
QString GitClient::synchronousShortDescription(const FilePath &workingDirectory, const QString &revision,
                                            const QString &format) const
{
    const QStringList arguments = {"log", "--no-show-signature", noColorOption,
                                   ("--pretty=format:" + format), "--max-count=1", revision};
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, RunFlag::NoOutput);
    if (result.result() != ProcessResult::FinishedWithSuccess) {
        VcsOutputWindow::appendSilently(workingDirectory,
            Tr::tr("Cannot describe revision \"%1\" in \"%2\": %3")
                .arg(revision, workingDirectory.toUserOutput(), result.cleanedStdErr()));
        return revision;
    }
    return stripLastNewline(result.cleanedStdOut());
}

// Create a default message to be used for describing stashes
static inline QString creatorStashMessage(const QString &keyword = QString())
{
    QString rc = QCoreApplication::applicationName() + ' ';
    if (!keyword.isEmpty())
        rc += keyword + ' ';
    rc += QDateTime::currentDateTime().toString(Qt::ISODate);
    return rc;
}

/* Do a stash and return the message as identifier. Note that stash names (stash{n})
 * shift as they are pushed, so, enforce the use of messages to identify them. Flags:
 * StashPromptDescription: Prompt the user for a description message.
 * StashImmediateRestore: Immediately re-apply this stash (used for snapshots), user keeps on working
 * StashIgnoreUnchanged: Be quiet about unchanged repositories (used for IVersionControl's snapshots). */

QString GitClient::synchronousStash(const FilePath &workingDirectory, const QString &messageKeyword,
                                    unsigned flags, bool *unchanged) const
{
    if (unchanged)
        *unchanged = false;
    QString message;
    bool success = false;
    // Check for changes and stash
    QString errorMessage;
    switch (gitStatus(workingDirectory, StatusModes(NoUntracked | NoSubmodules), nullptr, &errorMessage)) {
    case StatusResult::Changed: {
        message = creatorStashMessage(messageKeyword);
        do {
            if ((flags & StashPromptDescription)) {
                if (!inputText(ICore::dialogParent(),
                               Tr::tr("Stash Description"), Tr::tr("Description:"), &message))
                    break;
            }
            if (!executeSynchronousStash(workingDirectory, message))
                break;
            if ((flags & StashImmediateRestore)
                && !synchronousStashRestore(workingDirectory, "stash@{0}"))
                break;
            success = true;
        } while (false);
        break;
    }
    case StatusResult::Unchanged:
        if (unchanged)
            *unchanged = true;
        if (!(flags & StashIgnoreUnchanged))
            VcsOutputWindow::appendWarning(workingDirectory, msgNoChangedFiles());
        break;
    case StatusResult::Failed:
        VcsOutputWindow::appendError(workingDirectory, errorMessage);
        break;
    }
    if (!success)
        message.clear();
    return message;
}

bool GitClient::executeSynchronousStash(const FilePath &workingDirectory,
                                        const QString &message,
                                        bool unstagedOnly,
                                        QString *errorMessage) const
{
    QStringList arguments = {"stash", "push"};
    if (unstagedOnly)
        arguments << "--keep-index";
    if (!message.isEmpty())
        arguments << "-m" << message;
    const RunFlags flags = RunFlag::ShowStdOut
                         | RunFlag::ExpectRepoChanges
                         | RunFlag::ShowSuccessMessage;
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, flags);
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), errorMessage);
    return false;
}

// Resolve a stash name from message
static QString stashNameFromMessage(const FilePath &workingDirectory, const QString &message)
{
    // All happy
    if (message.startsWith(stashNamePrefix))
        return message;
    // Retrieve list and find via message
    const QList<Stash> stashes = gitClient().synchronousStashList(workingDirectory);
    for (const Stash &stash : stashes) {
        if (stash.message == message)
            return stash.name;
    }
    //: Look-up of a stash via its descriptive message failed.
    msgCannotRun(workingDirectory, Tr::tr("Cannot resolve stash message \"%1\" in \"%2\".")
                 .arg(message, workingDirectory.toUserOutput()), nullptr);
    return {};
}

bool GitClient::synchronousBranchCmd(const FilePath &workingDirectory, QStringList branchArgs,
                                     QString *output, QString *errorMessage) const
{
    branchArgs.push_front("branch");
    const CommandResult result = vcsSynchronousExec(workingDirectory, branchArgs);
    *output = result.cleanedStdOut();
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    msgCannotRun(branchArgs, workingDirectory, result.cleanedStdErr(), errorMessage);
    return false;
}

bool GitClient::synchronousTagCmd(const FilePath &workingDirectory, QStringList tagArgs,
                                  QString *output, QString *errorMessage) const
{
    tagArgs.push_front("tag");
    const CommandResult result = vcsSynchronousExec(workingDirectory, tagArgs);
    *output = result.cleanedStdOut();
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    msgCannotRun(tagArgs, workingDirectory, result.cleanedStdErr(), errorMessage);
    return false;
}

bool GitClient::synchronousForEachRefCmd(const FilePath &workingDirectory, QStringList args,
                                      QString *output, QString *errorMessage) const
{
    args.push_front("for-each-ref");
    const CommandResult result = vcsSynchronousExec(workingDirectory, args, RunFlag::NoOutput);
    *output = result.cleanedStdOut();
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    msgCannotRun(args, workingDirectory, result.cleanedStdErr(), errorMessage);
    return false;
}

bool GitClient::synchronousRemoteCmd(const FilePath &workingDirectory, QStringList remoteArgs,
                                     QString *output, QString *errorMessage, bool silent) const
{
    remoteArgs.push_front("remote");
    const CommandResult result = vcsSynchronousExec(workingDirectory, remoteArgs,
                                                    silent ? RunFlag::NoOutput : RunFlag::None);
    const QString stdErr = result.cleanedStdErr();
    *errorMessage = stdErr;
    *output = result.cleanedStdOut();

    if (result.result() == ProcessResult::FinishedWithSuccess)
        return true;
    msgCannotRun(remoteArgs, workingDirectory, stdErr, errorMessage);
    return false;
}

QMap<QString,QString> GitClient::synchronousRemotesList(const FilePath &workingDirectory,
                                                        QString *errorMessage) const
{
    QMap<QString,QString> result;

    QString output;
    QString error;
    if (!synchronousRemoteCmd(workingDirectory, {"-v"}, &output, &error, true)) {
        msgCannotRun(workingDirectory, error, errorMessage);
        return result;
    }

    const QStringList remotes = output.split("\n");
    for (const QString &remote : remotes) {
        if (!remote.endsWith(" (push)"))
            continue;

        const int tabIndex = remote.indexOf('\t');
        if (tabIndex == -1)
            continue;
        const QString url = remote.mid(tabIndex + 1, remote.size() - tabIndex - 8);
        result.insert(remote.left(tabIndex), url);
    }
    return result;
}

QStringList GitClient::synchronousSubmoduleStatus(const FilePath &workingDirectory,
                                                  QString *errorMessage) const
{
    // get submodule status
    const CommandResult result = vcsSynchronousExec(workingDirectory, {"submodule", "status"},
                                                    RunFlag::NoOutput);

    if (result.result() != ProcessResult::FinishedWithSuccess) {
        msgCannotRun(workingDirectory, Tr::tr("Cannot retrieve submodule status of \"%1\": %2")
                     .arg(workingDirectory.toUserOutput(), result.cleanedStdErr()), errorMessage);
        return {};
    }
    return splitLines(result.cleanedStdOut());
}

SubmoduleDataMap GitClient::submoduleList(const FilePath &workingDirectory) const
{
    SubmoduleDataMap result;
    FilePath gitmodulesFileName = workingDirectory.pathAppended(".gitmodules");
    if (!gitmodulesFileName.exists())
        return result;

    // Keyed on the .gitmodules timestamp, so submodules added or removed
    // during the session are picked up.
    struct CachedSubmoduleData
    {
        QDateTime timestamp;
        SubmoduleDataMap map;
    };
    static QMap<FilePath, CachedSubmoduleData> cachedSubmoduleData;

    const QDateTime timestamp = gitmodulesFileName.lastModified();
    const auto it = cachedSubmoduleData.constFind(workingDirectory);
    if (it != cachedSubmoduleData.constEnd() && it->timestamp == timestamp)
        return it->map;

    const QStringList allConfigs = readConfigValue(workingDirectory, "-l").split('\n');
    const QString submoduleLineStart = "submodule.";
    for (const QString &configLine : allConfigs) {
        if (!configLine.startsWith(submoduleLineStart))
            continue;

        const int nameStart = submoduleLineStart.size();
        const int nameEnd   = configLine.indexOf('.', nameStart);

        const QString submoduleName = configLine.mid(nameStart, nameEnd - nameStart);

        SubmoduleData submoduleData;
        if (result.contains(submoduleName))
            submoduleData = result[submoduleName];

        if (configLine.mid(nameEnd, 5) == ".url=")
            submoduleData.url = configLine.mid(nameEnd + 5);
        else if (configLine.mid(nameEnd, 8) == ".ignore=")
            submoduleData.ignore = configLine.mid(nameEnd + 8);
        else
            continue;

        result.insert(submoduleName, submoduleData);
    }

    // if config found submodules
    if (!result.isEmpty()) {
        QSettings gitmodulesFile(gitmodulesFileName.toFSPathString(), QSettings::IniFormat);

        const QStringList submodules = result.keys();
        for (const QString &submoduleName : submodules) {
            gitmodulesFile.beginGroup("submodule \"" + submoduleName + '"');
            const QString path = gitmodulesFile.value("path").toString();
            if (path.isEmpty()) { // invalid submodule entry in config
                result.remove(submoduleName);
            } else {
                SubmoduleData &submoduleRef = result[submoduleName];
                submoduleRef.dir = path;
                const QString ignore = gitmodulesFile.value("ignore").toString();
                if (!ignore.isEmpty() && submoduleRef.ignore.isEmpty())
                    submoduleRef.ignore = ignore;
            }
            gitmodulesFile.endGroup();
        }
    }
    cachedSubmoduleData.insert(workingDirectory, {timestamp, result});

    return result;
}

FilePaths GitClient::submodulePaths(const FilePath &workingDirectory) const
{
    const SubmoduleDataMap submodules = submoduleList(workingDirectory);
    return Utils::transform<FilePaths>(submodules,
                                       [&workingDirectory](const SubmoduleData &data)
                                       { return workingDirectory.pathAppended(data.dir); });
}

QByteArray GitClient::synchronousShow(const FilePath &workingDirectory, const QString &id,
                                      RunFlags flags) const
{
    if (!isValidRevision(id)) {
        VcsOutputWindow::appendError(workingDirectory, msgCannotShow(id));
        return {};
    }
    const QStringList arguments = {"show", decorateOption, noColorOption, "--no-patch", id};
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, flags);
    if (result.result() != ProcessResult::FinishedWithSuccess) {
        msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), nullptr);
        return {};
    }
    return result.rawStdOut();
}

// Retrieve list of files to be cleaned
bool GitClient::cleanList(const FilePath &workingDirectory, const QString &modulePath,
                          const QString &flag, QStringList *files, QString *errorMessage)
{
    const FilePath directory = workingDirectory.pathAppended(modulePath);
    const QStringList arguments = {"clean", "--dry-run", flag};

    const CommandResult result = vcsSynchronousExec(directory, arguments, RunFlag::ForceCLocale);
    if (result.result() != ProcessResult::FinishedWithSuccess) {
        msgCannotRun(arguments, directory, result.cleanedStdErr(), errorMessage);
        return false;
    }

    // Filter files that git would remove
    const QString relativeBase = modulePath.isEmpty() ? QString() : modulePath + '/';
    const QString prefix = "Would remove ";
    const QStringList removeLines = Utils::filtered(
                splitLines(result.cleanedStdOut()), [&prefix](const QString &s) {
        return s.startsWith(prefix);
    });
    *files = Utils::transform(removeLines, [&relativeBase, &prefix](const QString &s) -> QString {
        return relativeBase + s.mid(prefix.size());
    });
    return true;
}

bool GitClient::synchronousCleanList(const FilePath &workingDirectory, const QString &modulePath,
                                     QStringList *files, QStringList *ignoredFiles,
                                     QString *errorMessage)
{
    bool res = cleanList(workingDirectory, modulePath, "-df", files, errorMessage);
    res &= cleanList(workingDirectory, modulePath, "-dXf", ignoredFiles, errorMessage);

    const SubmoduleDataMap submodules = submoduleList(workingDirectory.pathAppended(modulePath));
    for (const SubmoduleData &submodule : submodules) {
        if (submodule.ignore != "all"
                && submodule.ignore != "dirty") {
            const QString submodulePath = modulePath.isEmpty() ? submodule.dir
                                                               : modulePath + '/' + submodule.dir;
            res &= synchronousCleanList(workingDirectory, submodulePath,
                                        files, ignoredFiles, errorMessage);
        }
    }
    return res;
}

bool GitClient::synchronousApplyPatch(const FilePath &workingDirectory,
                                      const FilePath &file, QString *errorMessage,
                                      const QStringList &extraArguments) const
{
    QStringList arguments = {"apply", "--whitespace=fix"};
    arguments << extraArguments << file.path();

    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments);
    const QString stdErr = result.cleanedStdErr();
    if (result.result() == ProcessResult::FinishedWithSuccess) {
        if (!stdErr.isEmpty())
            *errorMessage = Tr::tr("There were warnings while applying \"%1\" to \"%2\":\n%3")
                .arg(file.toUserOutput(), workingDirectory.toUserOutput(), stdErr);
        return true;
    }

    *errorMessage = Tr::tr("Cannot apply patch \"%1\" to \"%2\": %3")
            .arg(file.toUserOutput(), workingDirectory.toUserOutput(), stdErr);
    return false;
}

Environment GitClient::processEnvironment(const FilePath &appliedTo) const
{
    Environment environment;
    environment.prependOrSetPath(settings().path());
    if (HostOsInfo::isWindowsHost() && settings().winSetHomeEnvironment()) {
        QString homePath;
        if (qtcEnvironmentVariableIsEmpty("HOMESHARE")) {
            homePath = QDir::toNativeSeparators(QDir::homePath());
        } else {
            homePath = qtcEnvironmentVariable("HOMEDRIVE") + qtcEnvironmentVariable("HOMEPATH");
        }
        environment.set("HOME", homePath);
    }
    environment.set("GIT_EDITOR", m_gitQtcEditor);
    environment.set("GIT_SEQUENCE_EDITOR", m_disableSequenceEditor ? "true" : m_gitQtcEditor);
    environment.set("GIT_OPTIONAL_LOCKS", "0");

    environment.set("GIT_CONFIG_COUNT",   "1");
    environment.set("GIT_CONFIG_KEY_0",   "core.quotepath");
    environment.set("GIT_CONFIG_VALUE_0", "false");

    environment.set("COLUMNS",            "200");

    return environment.appliedToEnvironment(appliedTo.deviceEnvironment());
}

bool GitClient::beginStashScope(const FilePath &workingDirectory, const QString &command,
                                StashFlag flag, PushAction pushAction)
{
    const FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    QTC_ASSERT(!repoDirectory.isEmpty(), return false);
    StashInfo &stashInfo = m_stashInfo[repoDirectory];
    return stashInfo.init(repoDirectory, command, flag, pushAction);
}

void GitClient::endStashScope(const FilePath &workingDirectory)
{
    const FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    if (!m_stashInfo.contains(repoDirectory))
        return;
    m_stashInfo[repoDirectory].end();
}

// Do not show "0000" or "^32ae4"
bool GitClient::isValidRevision(const QString &revision)
{
    if (revision.isEmpty() || revision.startsWith('^'))
        return false;
    for (const auto i : revision)
        if (i != '0')
            return true;
    return false;
}

void GitClient::updateSubmodulesIfNeeded(const FilePath &workingDirectory, bool prompt)
{
    if (!m_updatedSubmodules.isEmpty() || submoduleList(workingDirectory).isEmpty())
        return;

    const QStringList submoduleStatus = synchronousSubmoduleStatus(workingDirectory);
    if (submoduleStatus.isEmpty())
        return;

    bool updateNeeded = false;
    for (const QString &status : submoduleStatus) {
        if (status.startsWith('+')) {
            updateNeeded = true;
            break;
        }
    }
    if (!updateNeeded)
        return;

    if (prompt && QMessageBox::question(ICore::dialogParent(), Tr::tr("Submodules Found"),
            Tr::tr("Would you like to update submodules?"),
            QMessageBox::Yes | QMessageBox::No) == QMessageBox::No) {
        return;
    }

    for (const QString &statusLine : submoduleStatus) {
        // stash only for lines starting with +
        // because only they would be updated
        if (!statusLine.startsWith('+'))
            continue;

        // get submodule name
        const int nameStart  = statusLine.indexOf(' ', 2) + 1;
        const int nameLength = statusLine.indexOf(' ', nameStart) - nameStart;
        const FilePath submoduleDir = workingDirectory.pathAppended(statusLine.mid(nameStart, nameLength));

        if (beginStashScope(submoduleDir, "SubmoduleUpdate")) {
            m_updatedSubmodules.append(submoduleDir);
        } else {
            finishSubmoduleUpdate();
            return;
        }
    }

    enqueueCommand({workingDirectory, {"submodule", "update"},
                    RunFlag::ShowStdOut | RunFlag::ExpectRepoChanges, {}, {},
                    [this](const CommandResult &) { finishSubmoduleUpdate(); }});
}

void GitClient::finishSubmoduleUpdate()
{
    for (const FilePath &submoduleDir : std::as_const(m_updatedSubmodules))
        endStashScope(submoduleDir);
    m_updatedSubmodules.clear();
}

StatusResult GitClient::gitStatus(const FilePath &workingDirectory, StatusModes mode,
                                  QString *output, QString *errorMessage) const
{
    // Run 'status'. Note that git returns exitcode 1 if there are no added files.
    QStringList arguments = {"status"};
    if (mode & NoUntracked)
        arguments << "--untracked-files=no";
    else
        arguments << "--untracked-files=all";
    if (mode & NoSubmodules)
        arguments << "--ignore-submodules=all";
    arguments << "--porcelain" << "-b";

    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, RunFlag::NoOutput);
    const QString stdOut = result.cleanedStdOut();

    if (output)
        *output = stdOut;

    const bool statusRc = result.result() == ProcessResult::FinishedWithSuccess;
    const bool branchKnown = !stdOut.startsWith("## HEAD (no branch)\n");
    // Is it something really fatal?
    if (!statusRc && !branchKnown) {
        if (errorMessage) {
            *errorMessage = Tr::tr("Cannot obtain status: %1").arg(result.cleanedStdErr());
        }
        return StatusResult::Failed;
    }
    // Unchanged (output text depending on whether -u was passed)
    const bool hasChanges = Utils::contains(stdOut.split('\n'), [](const QString &s) {
                                                return !s.isEmpty() && !s.startsWith('#');
                                            });
    return hasChanges ? StatusResult::Changed : StatusResult::Unchanged;
}

ExecutableItem GitClient::statusTask(const FilePath &workingDirectory, StatusModes mode,
                                     const Storage<StatusResultData> &resultStorage) const
{
    // Run 'status'. Note that git returns exitcode 1 if there are no added files.
    QStringList arguments = {"status"};
    if (mode & NoUntracked)
        arguments << "--untracked-files=no";
    else
        arguments << "--untracked-files=all";
    if (mode & NoSubmodules)
        arguments << "--ignore-submodules=all";
    arguments << "--porcelain" << "-b";

    const auto commandHandler = [resultStorage](const CommandResult &result) {
        StatusResultData &statusResult = *resultStorage;
        statusResult.output = result.cleanedStdOut();

        const bool statusRc = result.result() == ProcessResult::FinishedWithSuccess;
        const bool branchKnown = !statusResult.output.startsWith("## HEAD (no branch)\n");
        // Is it something really fatal?
        if (!statusRc && !branchKnown) {
            statusResult.result = StatusResult::Failed;
            statusResult.errorMessage = Tr::tr("Cannot obtain status: %1").arg(result.cleanedStdErr());
            return;
        }
        // Unchanged (output text depending on whether -u was passed)
        const bool hasChanges = Utils::contains(statusResult.output.split('\n'), [](const QString &s) {
            return !s.isEmpty() && !s.startsWith('#');
        });
        statusResult.result = hasChanges ? StatusResult::Changed : StatusResult::Unchanged;
    };

    return commandTask({workingDirectory, arguments, RunFlag::NoOutput, {}, {}, commandHandler});
}

GitClient::CommandInProgress GitClient::checkCommandInProgress(const FilePath &workingDirectory) const
{
    return commandInProgressForGitDir(findGitDirForRepository(workingDirectory));
}

void GitClient::continueCommandIfNeeded(const FilePath &workingDirectory, bool allowContinue)
{
    if (isCommitEditorOpen())
        return;
    CommandInProgress command = checkCommandInProgress(workingDirectory);
    ContinueCommandMode continueMode;
    if (allowContinue)
        continueMode = command == RebaseMerge ? ContinueOnly : SkipIfNoChanges;
    else
        continueMode = SkipOnly;
    switch (command) {
    case Rebase:
    case RebaseMerge:
        continuePreviousGitCommand(workingDirectory, Tr::tr("Continue Rebase"),
                                   Tr::tr("Rebase is in progress. What do you want to do?"),
                                   Tr::tr("Continue"), "rebase", continueMode);
        break;
    case Merge:
        continuePreviousGitCommand(workingDirectory, Tr::tr("Continue Merge"),
                Tr::tr("You need to commit changes to finish merge.\nCommit now?"),
                Tr::tr("Commit"), "merge", continueMode);
        break;
    case Revert:
        continuePreviousGitCommand(workingDirectory, Tr::tr("Continue Revert"),
                Tr::tr("You need to commit changes to finish revert.\nCommit now?"),
                Tr::tr("Commit"), "revert", continueMode);
        break;
    case CherryPick:
        continuePreviousGitCommand(workingDirectory, Tr::tr("Continue Cherry-Picking"),
                Tr::tr("You need to commit changes to finish cherry-picking.\nCommit now?"),
                Tr::tr("Commit"), "cherry-pick", continueMode);
        break;
    default:
        break;
    }
}

void GitClient::continuePreviousGitCommand(const FilePath &workingDirectory,
                                           const QString &msgBoxTitle, QString msgBoxText,
                                           const QString &buttonName, const QString &gitCommand,
                                           ContinueCommandMode continueMode)
{
    bool isRebase = gitCommand == "rebase";
    bool hasChanges = false;
    switch (continueMode) {
    case ContinueOnly:
        hasChanges = true;
        break;
    case SkipIfNoChanges:
        hasChanges = gitStatus(workingDirectory, StatusModes(NoUntracked | NoSubmodules))
            == StatusResult::Changed;
        if (!hasChanges)
            msgBoxText.prepend(Tr::tr("No changes found.") + ' ');
        break;
    case SkipOnly:
        hasChanges = false;
        break;
    }

    QMessageBox msgBox(QMessageBox::Question, msgBoxTitle, msgBoxText,
                       QMessageBox::NoButton, ICore::dialogParent());
    if (hasChanges || isRebase)
        msgBox.addButton(hasChanges ? buttonName : Tr::tr("Skip"), QMessageBox::AcceptRole);
    msgBox.addButton(QMessageBox::Abort);
    msgBox.addButton(QMessageBox::Ignore);
    msgBox.setEscapeButton(QMessageBox::Ignore);

    switch (msgBox.exec()) {
    case QMessageBox::Ignore:
        break;
    case QMessageBox::Abort:
        synchronousAbortCommand(workingDirectory, gitCommand);
        break;
    default: // Continue/Skip
        if (isRebase)
            rebase(workingDirectory, QLatin1String(hasChanges ? "--continue" : "--skip"));
        else
            startCommit();
    }
}

/**
 * Returns a list of local or remote branches, depending on @a repositoryURL.
 *
 * @note The returned list may be empty if no branch was found.
 * @note Otherwise the branch HEAD is pointing to is always returned first.
 *
 * @param[in] repositoryURL The path to a repository to query local branches
 *            or a remote name like "origin".
 * @param[in] workingDirectory The working directory within the repository
 * @return The branch list or an empty list if no branch was found.
 */
QStringList GitClient::synchronousRepositoryBranches(const QString &repositoryURL,
                                                     const FilePath &workingDirectory) const
{
    const CommandResult result = vcsSynchronousExec(workingDirectory,
                                 {"ls-remote", repositoryURL, HEAD, "refs/heads/*"},
                                 RunFlag::SuppressStdErr | RunFlag::SuppressFailMessage);
    QStringList branches;
    branches << Tr::tr("<Detached HEAD>");
    QString headHash;
    // split "82bfad2f51d34e98b18982211c82220b8db049b<tab>refs/heads/master"
    bool headFound = false;
    bool branchFound = false;
    const QStringList lines = result.cleanedStdOut().split('\n');
    for (const QString &line : lines) {
        if (line.endsWith("\tHEAD")) {
            QTC_CHECK(headHash.isNull());
            headHash = line.left(line.indexOf('\t'));
            continue;
        }

        const QString pattern = "\trefs/heads/";
        const int pos = line.lastIndexOf(pattern);
        if (pos != -1) {
            branchFound = true;
            const QString branchName = line.mid(pos + pattern.size());
            if (!headFound && line.startsWith(headHash)) {
                branches[0] = branchName;
                headFound = true;
            } else {
                branches.push_back(branchName);
            }
        }
    }
    if (!branchFound)
        branches.clear();
    return branches;
}

void GitClient::launchGitK(const FilePath &workingDirectory, const QString &fileName)
{
    tryLaunchingGitK(processEnvironment(workingDirectory), workingDirectory, fileName);
}

void GitClient::launchRepositoryBrowser(const FilePath &workingDirectory)
{
    const FilePath repBrowserBinary = settings().repositoryBrowserCmd();
    if (!repBrowserBinary.isEmpty())
        Process::startDetached({repBrowserBinary, {workingDirectory.path()}}, workingDirectory);
}

static FilePath gitBinDir(const GitClient::GitKLaunchTrial trial, const FilePath &parentDir)
{
    if (trial == GitClient::Bin)
        return parentDir;
    if (trial == GitClient::ParentOfBin) {
        QTC_CHECK(parentDir.fileName() == "bin");
        FilePath foundBinDir = parentDir.parentDir();
        const QString binDirName = foundBinDir.fileName();
        if (binDirName == "usr" || binDirName.startsWith("mingw"))
            foundBinDir = foundBinDir.parentDir();
        return foundBinDir / "cmd";
    }
    if (trial == GitClient::SystemPath)
        return Environment::systemEnvironment().searchInPath("gitk").parentDir();
    QTC_CHECK(false);
    return {};
}

void GitClient::tryLaunchingGitK(const Environment &env,
                                 const FilePath &workingDirectory,
                                 const QString &fileName,
                                 GitClient::GitKLaunchTrial trial) const
{
    const FilePath gitBinDirectory = gitBinDir(trial, vcsBinary(workingDirectory).parentDir());
    FilePath binary = gitBinDirectory.pathAppended("gitk").withExecutableSuffix();
    QStringList arguments;
    if (HostOsInfo::isWindowsHost()) {
        // If git/bin is in path, use 'wish' shell to run. Otherwise (git/cmd), directly run gitk
        const FilePath wish = gitBinDirectory.pathAppended("wish").withExecutableSuffix();
        if (wish.withExecutableSuffix().exists()) {
            arguments << binary.path();
            binary = wish;
        }
    }
    const QString gitkOpts = settings().gitkOptions();
    if (!gitkOpts.isEmpty())
        arguments.append(ProcessArgs::splitArgs(gitkOpts, HostOsInfo::hostOs()));
    if (!fileName.isEmpty())
        arguments << "--" << fileName;
    VcsOutputWindow::appendCommand(workingDirectory, {binary, arguments});

    // This should always use Process::startDetached (as not to kill
    // the child), but that does not have an environment parameter.
    if (!settings().path().isEmpty()) {
        auto process = new Process(const_cast<GitClient*>(this));
        process->setWorkingDirectory(workingDirectory);
        process->setEnvironment(env);
        process->setCommand({binary, arguments});
        process->setEnvironmentExpansion(ProcessArgs::EnvExpansion::Literal);
        connect(process, &Process::done, this,
                [this, process, env, workingDirectory, fileName, trial, gitBinDirectory] {
            if (process->result() == ProcessResult::StartFailed)
                handleGitKFailedToStart(env, workingDirectory, fileName, trial, gitBinDirectory);
            process->deleteLater();
        });
        process->start();
    } else {
        if (!Process::startDetached({binary, arguments}, workingDirectory))
            handleGitKFailedToStart(env, workingDirectory, fileName, trial, gitBinDirectory);
    }
}

void GitClient::handleGitKFailedToStart(const Environment &env,
                                        const FilePath &workingDirectory,
                                        const QString &fileName,
                                        const GitClient::GitKLaunchTrial oldTrial,
                                        const FilePath &oldGitBinDir) const
{
    QTC_ASSERT(oldTrial != None, return);
    VcsOutputWindow::appendSilently(workingDirectory, msgCannotLaunch(oldGitBinDir / "gitk"));

    GitKLaunchTrial nextTrial = None;

    if (oldTrial == Bin && vcsBinary(workingDirectory).parentDir().fileName() == "bin") {
        nextTrial = ParentOfBin;
    } else if (oldTrial != SystemPath
               && !Environment::systemEnvironment().searchInPath("gitk").isEmpty()) {
        nextTrial = SystemPath;
    }

    if (nextTrial == None) {
        VcsOutputWindow::appendError(workingDirectory, msgCannotLaunch("gitk"));
        return;
    }

    tryLaunchingGitK(env, workingDirectory, fileName, nextTrial);
}

bool GitClient::launchGitGui(const FilePath &workingDirectory)
{
    const QString cannotLaunchGitGui = msgCannotLaunch("git gui");
    FilePath gitBinary = vcsBinary(workingDirectory);
    if (gitBinary.isEmpty()) {
        VcsOutputWindow::appendError(workingDirectory, cannotLaunchGitGui);
        return false;
    }

    auto process = new Process(const_cast<GitClient *>(this));
    process->setWorkingDirectory(workingDirectory);
    process->setCommand({gitBinary, {"gui"}});
    process->setEnvironmentExpansion(ProcessArgs::EnvExpansion::Literal);
    connect(process, &Process::done, this, [process, cannotLaunchGitGui] {
        if (process->result() == ProcessResult::StartFailed) {
            const QString errorMessage = process->readAllStandardError();
            VcsOutputWindow::appendError(process->workingDirectory(), cannotLaunchGitGui);
            VcsOutputWindow::appendError(process->workingDirectory(), errorMessage);
        }
        process->deleteLater();
    });
    process->start();
    return true;
}

FilePath GitClient::gitBinDirectory() const
{
    const FilePath git = vcsBinary({});
    if (git.isEmpty())
        return {};

    const FilePath path = git.absolutePath();
    if (path.osType() != OsTypeWindows)
        return path;

    // Git for Windows has git and gitk redirect executables in Git/cmd
    // and the real binaries are in Git/usr/bin. If Git/cmd is configured
    // in PATH or in Git settings, return Git/usr/bin instead.
    if (path.fileName().compare("cmd", Qt::CaseInsensitive) == 0)
        return path.parentDir() / "usr" / "bin";

    return path;
}

bool GitClient::launchGitBash(const FilePath &workingDirectory)
{
    bool success = false;
    const FilePath git = vcsBinary(workingDirectory);

    if (!git.isEmpty()) {
        const FilePath gitBash = git.absolutePath().parentDir() / "git-bash.exe";
        success = Process::startDetached(CommandLine{gitBash}, workingDirectory);
    }

    if (!success)
        VcsOutputWindow::appendError(workingDirectory, msgCannotLaunch("git-bash"));

    return success;
}

FilePath GitClient::vcsBinary(const FilePath &forDirectory) const
{
    if (!forDirectory.isLocal()) {
        auto it = m_gitExecutableCache.find(forDirectory.withNewPath({}));
        if (it == m_gitExecutableCache.end()) {
            const FilePath gitBin = forDirectory.withNewPath("git").searchInPath();
            it = m_gitExecutableCache.insert(forDirectory.withNewPath({}),
                                             gitBin.isExecutableFile() ? gitBin : FilePath{});
        }

        return it.value();
    }
    return settings().gitExecutable().value_or(FilePath{});
}

// returns first line from log and removes it
static QByteArray shiftLogLine(QByteArray &logText)
{
    const int index = logText.indexOf('\n');
    const QByteArray res = logText.left(index);
    logText.remove(0, index + 1);
    return res;
}

Result<CommitData> GitClient::enrichCommitData(const FilePath &repoDirectory,
                                               const QString &commit,
                                               const CommitData &commitDataIn)
{
    // Get commit data as "hash<lf>author<lf>email<lf>message".
    const QString format = commitDataIn.commitType == AmendCommit
        ? "--pretty=format:%H\n%aN\n%aE\n%B" : "--pretty=format:%h\n%aN\n%aE\n%B";
    const QStringList arguments = {"log", "--max-count=1", "--no-show-signature", format, commit};
    const CommandResult result = vcsSynchronousExec(repoDirectory, arguments, RunFlag::NoOutput);

    if (result.result() != ProcessResult::FinishedWithSuccess) {
        return ResultError(Tr::tr("Cannot retrieve last commit data of repository \"%1\".")
                           .arg(repoDirectory.toUserOutput()));
    }

    CommitData commitData = commitDataIn;
    const TextEncoding authorEncoding = HostOsInfo::isWindowsHost()
            ? TextEncoding::Utf8
            : TextEncoding(commitData.commitEncoding);
    QByteArray stdOut = result.rawStdOut();
    commitData.amendHash = QLatin1String(shiftLogLine(stdOut));
    commitData.panelData.author = authorEncoding.decode(shiftLogLine(stdOut));
    commitData.panelData.email = authorEncoding.decode(shiftLogLine(stdOut));
    commitData.commitTemplate = TextEncoding(commitData.commitEncoding).decode(stdOut);
    return commitData;
}

Author GitClient::parseAuthor(const QString &authorInfo)
{
    // The format is:
    // Joe Developer <joedev@example.com> unixtimestamp +HHMM
    int lt = authorInfo.lastIndexOf('<');
    int gt = authorInfo.lastIndexOf('>');
    if (gt == -1 || uint(lt) > uint(gt)) {
        // shouldn't happen!
        return {};
    }

    const Author result {authorInfo.left(lt - 1), authorInfo.mid(lt + 1, gt - lt - 1)};
    return result;
}

Author GitClient::getAuthor(const Utils::FilePath &workingDirectory)
{
    const QString authorInfo = readGitVar(workingDirectory, "GIT_AUTHOR_IDENT");
    return parseAuthor(authorInfo);
}

void GitClient::populateCommittedFiles(CommitData &commitData)
{
    const FilePath &repoDirectory = commitData.panelInfo.repository;
    if (repoDirectory.isLocal()) {
        const Result<QString> base = amendBase(repoDirectory, commitData.amendHash);
        if (base) {
            const CommandResult result = vcsSynchronousExec(
                repoDirectory,
                {"diff", "--name-status", "--no-renames", "-z", *base, commitData.amendHash, "--"},
                RunFlag::NoOutput);
            const QString paths = QString::fromUtf8(result.rawStdOut());
            if (result.result() == ProcessResult::FinishedWithSuccess
                && paths.toUtf8() == result.rawStdOut()) {
                commitData.parseFilesFromCommit(paths);
            }
        }
    }
}

Result<CommitData> GitClient::getCommitData(CommitType commitType, const FilePath &workingDirectory)
{
    CommitData commitData(commitType);

    // Find repo
    const FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    if (repoDirectory.isEmpty())
        return ResultError(msgRepositoryNotFound(workingDirectory));

    commitData.panelInfo.repository = repoDirectory;

    const FilePath gitDir = findGitDirForRepository(repoDirectory);
    if (gitDir.isEmpty()) {
        return ResultError(Tr::tr("The repository \"%1\" is not initialized.")
            .arg(repoDirectory.toUserOutput()));
    }

    QString errorMessage;
    QString output;
    if (commitData.commitType == FixupCommit) {
        const Result<QString> res = synchronousLog(repoDirectory, {HEAD, "--not", "--remotes", "-n1"},
                                                   RunFlag::SuppressCommandLogging);
        if (res)
            output = *res;
        else
            errorMessage = res.error();
        if (output.isEmpty())
            return ResultError(msgNoCommits(false));
    } else {
        commitData.commentMarker = commentMarker(repoDirectory);
    }

    if (commitData.commitType == AmendCommit) {
        const CommandInProgress command = checkCommandInProgress(repoDirectory);
        if (command == Merge || command == CherryPick) {
            const QString message = (command == Merge)
                        ? Tr::tr("Cannot amend during merge, use git commit instead.")
                        : Tr::tr("Cannot amend during cherry-pick, use git commit instead.");
            return ResultError(message);
        }
    }

    // Run status. Note that it has exitcode 1 if there are no added files.
    const StatusResult status = gitStatus(repoDirectory, ShowAll, &output, &errorMessage);
    switch (status) {
    case StatusResult::Changed:
        break;
    case StatusResult::Unchanged:
        if (commitData.commitType == AmendCommit) // amend might be run just for the commit message
            break;
        return ResultError(msgNoChangedFiles());
    case StatusResult::Failed:
        return ResultError(errorMessage);
    }

    //    Output looks like:
    //    ## branch_name
    //    MM filename
    //     A new_unstaged_file
    //    R  old -> new
    //     D deleted_file
    //    ?? untracked_file
    if (!commitData.parseFilesFromStatus(output))
        return ResultError(msgParseFilesFailed());

    if (status != StatusResult::Unchanged) {
        // Filter out untracked files that are not part of the project
        QStringList untrackedFiles = commitData.filterFiles(UntrackedFile);

        VcsBaseSubmitEditor::filterUntrackedFilesOfProject(repoDirectory, &untrackedFiles);
        QList<CommitData::StateFilePair> filteredFiles;
        QList<CommitData::StateFilePair>::const_iterator it = commitData.files.constBegin();
        for ( ; it != commitData.files.constEnd(); ++it) {
            if (it->first == UntrackedFile && !untrackedFiles.contains(it->second))
                continue;
            filteredFiles.append(*it);
        }
        commitData.files = filteredFiles;

        if (commitData.files.isEmpty() && commitData.commitType != AmendCommit)
            return ResultError(msgNoChangedFiles());
    }

    commitData.commitEncoding = encoding(EncodingCommit, workingDirectory);

    // Get the commit template or the last commit message
    switch (commitData.commitType) {
    case AmendCommit: {
        if (const Result<CommitData> res = enrichCommitData(repoDirectory, HEAD, commitData))
            commitData = *res;
        else
            return ResultError(res.error());

        break;
    }
    case SimpleCommit: {
        bool authorFromCherryPick = false;
        // For cherry-picked commit, read author data from the commit (but template from MERGE_MSG)
        if (gitDir.pathAppended(CHERRY_PICK_HEAD).exists()) {
            if (const Result<CommitData> res = enrichCommitData(repoDirectory, CHERRY_PICK_HEAD, commitData)) {
                authorFromCherryPick = true;
                commitData = *res;
            }
            commitData.amendHash.clear();
        }
        if (!authorFromCherryPick) {
            const Author author = getAuthor(workingDirectory);
            commitData.panelData.author = author.name;
            commitData.panelData.email = author.email;
        }
        // Commit: Get the commit template
        FilePath templateFile = gitDir / "MERGE_MSG";
        if (!templateFile.exists())
            templateFile = gitDir / "SQUASH_MSG";
        if (!templateFile.exists()) {
            templateFile = FilePath::fromUserInput(
                readConfigValue(workingDirectory, "commit.template"));
        }
        if (!templateFile.isEmpty()) {
            templateFile = repoDirectory.resolvePath(templateFile);
            const Result<QByteArray> res = templateFile.fileContents();
            if (!res)
                return ResultError(res.error());
            commitData.commitTemplate = QString::fromLocal8Bit(normalizeNewlines(*res));
        }
        break;
    }
    case FixupCommit:
        break;
    }

    QString remotesError;
    commitData.enablePush = !synchronousRemotesList(repoDirectory, &remotesError).isEmpty();
    if (commitData.enablePush) {
        CommandInProgress commandInProgress = checkCommandInProgress(repoDirectory);
        if (commandInProgress == Rebase || commandInProgress == RebaseMerge)
            commitData.enablePush = false;
    }

    return commitData;
}

// Log message for commits/amended commits to go to output window
static inline QString msgCommitted(const QString &amendHash, int fileCount)
{
    if (amendHash.isEmpty())
        return Tr::tr("Committed %n files.", nullptr, fileCount);
    if (fileCount)
        return Tr::tr("Amended \"%1\" (%n files).", nullptr, fileCount).arg(amendHash);
    return Tr::tr("Amended \"%1\".").arg(amendHash);
}

bool GitClient::addAndCommit(const FilePath &repositoryDirectory,
                             const GitSubmitEditorPanelData &data,
                             CommitType commitType,
                             const QString &amendHash,
                             const FilePath &messageFile,
                             SubmitFileModel *model, const AmendIndex *amendIndex)
{
    QStringList filesToAdd;
    QStringList filesToRemove;
    QStringList filesToReset;
    QStringList filesStaged;

    int commitCount = 0;

    for (int i = 0; i < model->rowCount(); ++i) {
        const FileStates state = static_cast<FileStates>(model->extraData(i).toInt());
        const QString file = model->file(i);
        const bool checked = model->checked(i);

        if (checked)
            ++commitCount;

        if (state == UntrackedFile && checked)
            filesToAdd.append(file);

        if ((state & StagedFile) && checked)
            filesStaged.append(file);

        if ((state & StagedFile) && !checked) {
            if (state & (ModifiedFile | AddedFile | DeletedFile | TypeChangedFile)) {
                filesToReset.append(file);
            } else if (state & (RenamedFile | CopiedFile)) {
                const QStringList files = splitRenamedFilePattern(file);
                if (files.size() == 2)
                    filesToReset.append(files.at(1));
            }
        } else if (state & UnmergedFile && checked) {
            QTC_ASSERT(false, continue); // There should not be unmerged files when committing!
        }

        if ((state == ModifiedFile || state == TypeChangedFile) && checked) {
            filesToAdd.append(file);
        } else if (state == AddedFile && checked) {
            filesToAdd.append(file);
        } else if (state == DeletedFile && checked) {
            filesToRemove.append(file);
        } else if (state == RenamedFile && checked) {
            QTC_ASSERT(false, continue); // git mv directly stages.
        } else if (state == CopiedFile && checked) {
            QTC_ASSERT(false, continue); // only is noticed after adding a new file to the index
        } else if (state == UnmergedFile && checked) {
            QTC_ASSERT(false, continue); // There should not be unmerged files when committing!
        }
    }

    if (!filesToReset.isEmpty() || !filesStaged.isEmpty()) {
        QStringList warningFiles;
        for (int i = 0; i < model->rowCount(); ++i) {
            const FileStates state = static_cast<FileStates>(model->extraData(i).toInt());
            if ((state & StagedFile))
                continue;

            // If staged file is marked for reset but also unstaged: warn user about merge
            if (filesToReset.contains(model->file(i)))
                warningFiles.append(model->file(i));

            // If staged and unstaged file are marked for commit: warn user about merge
            if (filesStaged.contains(model->file(i)) && model->checked(i))
                warningFiles.append(model->file(i));
        }

        if (!warningFiles.isEmpty()) {
            const QStringList partialFiles = warningFiles.first(qMin(20, warningFiles.size()));
            QString fileList = partialFiles.join('\n');
            if (partialFiles.size() != warningFiles.size())
                fileList += "\n...";
            const QString message
                = Tr::tr(
                      "For the following files, the staged content will be overwritten with the "
                      "unstaged version.\nContinue?")
                  + "\n" + fileList;
            QMessageBox box(QMessageBox::Warning, Tr::tr("Possible Data Loss"),
                            message, QMessageBox::Yes | QMessageBox::No, ICore::dialogParent());
            if (box.exec() == QMessageBox::No)
                return false;
        }
    }

    const auto reportError = [&](const QString &error) {
        VcsOutputWindow::appendError(repositoryDirectory, error);
        return false;
    };

    // Git operates on a candidate index while the real index is locked.
    // Install the candidate only after Git successfully amends the commit.
    FilePath indexPath;
    FilePath candidateIndex;
    std::optional<QTemporaryDir> candidateDirectory = std::nullopt;
    QFile indexLock;
    const auto releaseIndexLock = qScopeGuard([&] {
        if (indexLock.isOpen())
            indexLock.remove();
    });
    const auto runIndexCommand = [&](const QStringList &arguments) {
        return runWithIndex(repositoryDirectory, candidateIndex, arguments);
    };
    const auto updateIndex = [&](const QStringList &arguments) {
        const CommandResult result = runIndexCommand(arguments);
        return result.result() == ProcessResult::FinishedWithSuccess
            || reportError(result.cleanedStdErr());
    };

    if (!amendIndex) {
        if (!filesToReset.isEmpty() && !synchronousReset(repositoryDirectory, filesToReset))
            return false;
        if (!filesToRemove.isEmpty() && !synchronousDelete(repositoryDirectory, true, filesToRemove))
            return false;
        if (!filesToAdd.isEmpty() && !synchronousAdd(repositoryDirectory, filesToAdd))
            return false;
    } else {
        const CommandResult index = vcsSynchronousExec(
            repositoryDirectory, {"rev-parse", "--git-path", "index"}, RunFlag::NoOutput);
        if (!repositoryDirectory.isLocal() || index.result() != ProcessResult::FinishedWithSuccess)
            return reportError(Tr::tr("Cannot locate the Git index."));
        QString indexName = index.cleanedStdOut();
        if (indexName.endsWith('\n'))
            indexName.chop(1);
        indexPath = repositoryDirectory.resolvePath(indexName);
        indexLock.setFileName(indexPath.toFSPathString() + ".lock");
        if (!indexLock.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return reportError(Tr::tr("Cannot lock the Git index: %1").arg(indexLock.errorString()));

        const auto entries = runWithIndex(repositoryDirectory, indexPath,
                                          {"ls-files", "--stage", "-v", "-z"});
        const auto ref = vcsSynchronousExec(repositoryDirectory, {"symbolic-ref", "-q", HEAD},
                                            RunFlag::NoOutput);
        if (entries.result() != ProcessResult::FinishedWithSuccess || !indexPath.exists()
            || indexPath != amendIndex->realPath || entries.rawStdOut() != amendIndex->originalEntries
            || ref.cleanedStdOut().trimmed() != amendIndex->headRef) {
            return reportError(Tr::tr("HEAD or the Git index changed. Reopen the amend editor."));
        }

        candidateDirectory.emplace(indexPath.parentDir().toFSPathString() + "/qtc-amend-XXXXXX");
        if (!candidateDirectory->isValid())
            return reportError(candidateDirectory->errorString());
        candidateIndex = FilePath::fromString(candidateDirectory->filePath("index"));
        if (!QFile::copy(amendIndex->path.toFSPathString(), candidateIndex.toFSPathString()))
            return reportError(Tr::tr("Cannot copy the Git index."));

        if (!filesToReset.isEmpty()
            && !updateIndex(QStringList{"--literal-pathspecs", "reset", "-q", amendIndex->base, "--"}
                            + filesToReset)) {
            return false;
        }
        if (!filesToRemove.isEmpty()
            && !updateIndex(QStringList{"update-index", "--force-remove", "--"} + filesToRemove)) {
            return false;
        }
        if (!filesToAdd.isEmpty()
            && !updateIndex(QStringList{"--literal-pathspecs", "add", "--"} + filesToAdd)) {
            return false;
        }
    }

    // Do the final commit
    QStringList arguments = {"commit"};
    if (commitType == FixupCommit) {
        if (data.editMessage)
            arguments << "--squash";
        else
            arguments << "--fixup";
        arguments << amendHash << "-m" << "" << "--no-verify";
    } else {
        arguments << "-F" << messageFile.path();
        if (commitType == AmendCommit) {
            arguments << "--amend";
            if (!candidateIndex.isEmpty())
                arguments << "--allow-empty";
        }
        const QString &authorString =  data.authorString();
        if (!authorString.isEmpty())
             arguments << "--author" << authorString;
        if (data.bypassHooks)
            arguments << "--no-verify";
        if (data.signOff)
            arguments << "--signoff";
    }

    QSaveFile savedIndex;
    if (amendIndex) {
        savedIndex.setFileName(indexPath.toFSPathString());
        if (!savedIndex.open(QIODevice::WriteOnly))
            return reportError(savedIndex.errorString());
        const CommandResult head = vcsSynchronousExec(
            repositoryDirectory, {"rev-parse", "--verify", HEAD}, RunFlag::NoOutput);
        if (head.result() != ProcessResult::FinishedWithSuccess
            || head.cleanedStdOut().trimmed() != amendHash) {
            return reportError(Tr::tr("HEAD moved. Reopen the amend editor and try again."));
        }
    }
    const CommandResult result = candidateIndex.isEmpty()
        ? vcsSynchronousExec(repositoryDirectory, arguments)
        : runIndexCommand(arguments);
    if (result.result() == ProcessResult::FinishedWithSuccess) {
        if (!candidateIndex.isEmpty()) {
            const auto contents = candidateIndex.fileContents();
            if (!contents || savedIndex.write(*contents) != contents->size() || !savedIndex.commit()) {
                VcsOutputWindow::appendError(repositoryDirectory, Tr::tr(
                    "The commit was amended, but the Git index could not be updated."));
            }
            indexLock.remove();
        }
        VcsOutputWindow::appendMessage(repositoryDirectory,
                                       msgCommitted(amendHash.left(12), commitCount));
        updateCurrentBranch();
        VcsManager::emitRepositoryChanged(repositoryDirectory);
        return true;
    }
    if (!candidateIndex.isEmpty())
        VcsOutputWindow::appendError(repositoryDirectory, result.cleanedStdErr());
    VcsOutputWindow::appendError(repositoryDirectory,
                                 Tr::tr("Cannot commit %n file(s).", nullptr, commitCount) + "\n");
    return false;
}

/**
 * Formats the patches given in \a patchRange as multiple single file patches.
 *
 * The format for \a patchRange is {"-n", "hash"} where `n` specifies the
 * number of commits before `hash`.
 */
void GitClient::formatPatch(const Utils::FilePath &workingDirectory, const QStringList &patchRange)
{
    if (patchRange.isEmpty())
        return;

    const QStringList args = {"format-patch"};
    enqueueCommand({workingDirectory, args + patchRange,
                    RunFlag::ShowSuccessMessage | RunFlag::ShowStdOut});
}

/* Revert: This function can be called with a file list (to revert single
 * files)  or a single directory (revert all). Qt Creator currently has only
 * 'revert single' in its version control menus, but the code is prepared to deal with
 * reverting a directory pending a sophisticated selection dialog in the
 * VcsBase plugin. */
GitClient::RevertResult GitClient::revertI(const FilePaths &files,
                                           bool *ptrToIsDirectory,
                                           QString *errorMessage,
                                           bool revertStaging,
                                           FilePath *repository)
{
    if (files.empty())
        return RevertCanceled;

    // Figure out the working directory
    const FilePath firstFile = files.front();
    const bool isDirectory = firstFile.isDir();
    if (ptrToIsDirectory)
        *ptrToIsDirectory = isDirectory;
    const FilePath workingDirectory = isDirectory ? firstFile : firstFile.parentDir();

    const FilePath repoDirectory = VcsManager::findTopLevelForDirectory(workingDirectory);
    *repository = repoDirectory;
    if (repoDirectory.isEmpty()) {
        *errorMessage = msgRepositoryNotFound(workingDirectory);
        return RevertFailed;
    }

    // Check for changes
    QString output;
    switch (gitStatus(repoDirectory, StatusModes(NoUntracked | NoSubmodules), &output, errorMessage)) {
    case StatusResult::Changed:
        break;
    case StatusResult::Unchanged:
        return RevertUnchanged;
    case StatusResult::Failed:
        return RevertFailed;
    }
    CommitData data;
    if (!data.parseFilesFromStatus(output)) {
        *errorMessage = msgParseFilesFailed();
        return RevertFailed;
    }

    // If we are looking at files, make them relative to the repository
    // directory to match them in the status output list.
    QStringList fileNames;
    if (!isDirectory) {
        fileNames = Utils::transform(files, [&repoDirectory](const FilePath &file) {
            return file.relativePathFromDir(repoDirectory);
        });
    }

    // From the status output, determine all modified [un]staged files.
    const QStringList allStagedFiles = data.filterFiles(StagedFile | ModifiedFile);
    const QStringList allUnstagedFiles = data.filterFiles(ModifiedFile);
    // Unless a directory was passed, filter all modified files for the
    // argument file list.
    QStringList stagedFiles = allStagedFiles;
    QStringList unstagedFiles = allUnstagedFiles;
    if (!isDirectory) {
        const QSet<QString> filesSet = Utils::toSet(fileNames);
        stagedFiles = Utils::toList(Utils::toSet(allStagedFiles).intersect(filesSet));
        unstagedFiles = Utils::toList(Utils::toSet(allUnstagedFiles).intersect(filesSet));
    }
    if ((!revertStaging || stagedFiles.empty()) && unstagedFiles.empty())
        return RevertUnchanged;

    // Ask to revert (to do: Handle lists with a selection dialog)
    const QMessageBox::StandardButton answer
        = QMessageBox::question(ICore::dialogParent(),
                                Tr::tr("Revert"),
                                Tr::tr("The file has been changed. Do you want to revert it?"),
                                QMessageBox::Yes | QMessageBox::No,
                                QMessageBox::No);
    if (answer == QMessageBox::No)
        return RevertCanceled;

    // Unstage the staged files
    if (revertStaging && !stagedFiles.empty() && !synchronousReset(repoDirectory, stagedFiles, errorMessage))
        return RevertFailed;
    QStringList filesToRevert = unstagedFiles;
    if (revertStaging)
        filesToRevert += stagedFiles;
    // Finally revert!
    if (!synchronousCheckoutFiles(repoDirectory, filesToRevert, QString(), errorMessage, revertStaging))
        return RevertFailed;
    return RevertOk;
}

void GitClient::revertFiles(const FilePaths &files, bool revertStaging)
{
    bool isDirectory;
    QString errorMessage;
    FilePath repository;
    switch (revertI(files, &isDirectory, &errorMessage, revertStaging, &repository)) {
    case RevertOk:
        emitFilesChanged(files);
        break;
    case RevertCanceled:
        break;
    case RevertUnchanged: {
        const QString msg = (isDirectory || files.size() > 1) ? msgNoChangedFiles() : Tr::tr("The file is not modified.");
        VcsOutputWindow::appendWarning(repository, msg);
    }
        break;
    case RevertFailed:
        VcsOutputWindow::appendError(repository, errorMessage);
        break;
    }
}

void GitClient::fetch(const FilePath &workingDirectory, const QString &remote)
{
    const QStringList arguments{"fetch", (remote.isEmpty() ? "--all" : remote)};
    const auto commandHandler = [workingDirectory](const CommandResult &result) {
        if (result.result() == ProcessResult::FinishedWithSuccess)
            updateBranches(workingDirectory);
    };
    enqueueCommand({workingDirectory, arguments,
                    RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage, {}, {}, commandHandler});
}

bool GitClient::executeAndHandleConflicts(const FilePath &workingDirectory,
                                          const QStringList &arguments,
                                          const QString &abortCommand) const
{
    const RunFlags flags = RunFlag::ShowStdOut
                         | RunFlag::ExpectRepoChanges
                         | RunFlag::ShowSuccessMessage;
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments, flags);
    // Notify about changed files or abort the rebase.
    handleConflictResponse(result, workingDirectory, abortCommand);
    return result.result() == ProcessResult::FinishedWithSuccess;
}

void GitClient::pull(const FilePath &workingDirectory, bool rebase)
{
    QString abortCommand;
    QStringList arguments = {"pull"};
    if (rebase) {
        arguments << "--rebase";
        abortCommand = "rebase";
    } else {
        abortCommand = "merge";
    }

    const auto commandHandler = [this, workingDirectory](const CommandResult &result) {
        if (result.result() == ProcessResult::FinishedWithSuccess)
            updateSubmodulesIfNeeded(workingDirectory, true);
    };
    vcsExecAbortable(workingDirectory, arguments, rebase, abortCommand, commandHandler);
}

void GitClient::synchronousAbortCommand(const FilePath &workingDir, const QString &abortCommand)
{
    // Abort to clean if something goes wrong
    if (abortCommand.isEmpty()) {
        // no abort command - checkout index to clean working copy.
        synchronousCheckoutFiles(VcsManager::findTopLevelForDirectory(workingDir),
                                 {}, {}, nullptr, false);
        return;
    }

    if (abortCommand == "rebase") {
        // Aborting a rebase hard resets the working copy, therefore stash changes as backup
        synchronousStash(workingDir, "InteractiveRebaseBackup");
    }

    const CommandResult result = vcsSynchronousExec(workingDir, {abortCommand, "--abort"},
                                 RunFlag::ExpectRepoChanges | RunFlag::ShowSuccessMessage);
    VcsOutputWindow::appendSilently(workingDir, result.cleanedStdOut());
}

QString GitClient::synchronousTrackingBranch(const FilePath &workingDirectory, const QString &branch)
{
    QString remote;
    QString localBranch = branch.isEmpty() ? synchronousCurrentLocalBranch(workingDirectory) : branch;
    if (localBranch.isEmpty())
        return {};
    localBranch.prepend("branch.");
    remote = readConfigValue(workingDirectory, localBranch + ".remote");
    if (remote.isEmpty())
        return {};
    const QString rBranch = readConfigValue(workingDirectory, localBranch + ".merge")
            .replace("refs/heads/", QString());
    if (rBranch.isEmpty())
        return {};
    return remote + '/' + rBranch;
}

void GitClient::handleMergeConflicts(const FilePath &workingDir, const QString &commit,
                                     const QStringList &files, const QString &abortCommand)
{
    QString message;
    if (!commit.isEmpty()) {
        message = Tr::tr("Conflicts detected with commit %1.").arg(commit);
    } else if (!files.isEmpty()) {
        QString fileList;
        QStringList partialFiles = files;
        while (partialFiles.count() > 20)
            partialFiles.removeLast();
        fileList = partialFiles.join('\n');
        if (partialFiles.count() != files.count())
            fileList += "\n...";
        message = Tr::tr("Conflicts detected with files:\n%1").arg(fileList);
    } else {
        message = Tr::tr("Conflicts detected.");
    }
    QMessageBox mergeOrAbort(QMessageBox::Question, Tr::tr("Conflicts Detected"), message,
                             QMessageBox::NoButton, ICore::dialogParent());
    QPushButton *mergeToolButton = mergeOrAbort.addButton(Tr::tr("Run &Merge Tool"),
                                                          QMessageBox::AcceptRole);
    const QString mergeTool = settings().useInternalMergeTool()
                                  ? QString() : readConfigValue(workingDir, "merge.tool");
    if (!settings().useInternalMergeTool()
        && (mergeTool.isEmpty() || mergeTool.startsWith("vimdiff"))) {
        mergeToolButton->setEnabled(false);
        mergeToolButton->setToolTip(Tr::tr("Only graphical merge tools are supported. "
                                       "Please configure merge.tool."));
    }
    mergeOrAbort.addButton(QMessageBox::Ignore);
    if (abortCommand == "rebase")
        mergeOrAbort.addButton(Tr::tr("&Skip"), QMessageBox::RejectRole);
    if (!abortCommand.isEmpty())
        mergeOrAbort.addButton(QMessageBox::Abort);
    switch (mergeOrAbort.exec()) {
    case QMessageBox::Abort:
        synchronousAbortCommand(workingDir, abortCommand);
        break;
    case QMessageBox::Ignore:
        break;
    default: // Merge or Skip
        if (mergeOrAbort.clickedButton() == mergeToolButton)
            merge(workingDir);
        else if (!abortCommand.isEmpty())
            executeAndHandleConflicts(workingDir, {abortCommand, "--skip"}, abortCommand);
    }
}

// Subversion: git svn
void GitClient::subversionFetch(const FilePath &workingDirectory)
{
    enqueueCommand({workingDirectory, {"svn", "fetch"},
                    RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage});
}

void GitClient::subversionLog(const FilePath &workingDirectory)
{
    QStringList arguments = {"svn", "log"};
    int logCount = settings().logCount();
    if (logCount > 0)
         arguments << ("--limit=" + QString::number(logCount));

    // Create a command editor, no highlighting or interaction.
    const QString title = Tr::tr("Git SVN Log");
    const Id editorId = Git::Constants::GIT_SVN_LOG_EDITOR_ID;
    const FilePath sourceFile = VcsBaseEditor::getSource(workingDirectory, QStringList());
    VcsBaseEditorWidget *editor = createVcsEditor(editorId, title, sourceFile, encoding(EncodingDefault),
                                                  "svnLog", sourceFile.toUrlishString());
    editor->setWorkingDirectory(workingDirectory);
    executeInEditor(workingDirectory, arguments, editor);
}

void GitClient::subversionDeltaCommit(const FilePath &workingDirectory)
{
    enqueueCommand({workingDirectory, {"svn", "dcommit"},
                    RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage});
}

enum class PushFailure { Unknown, NonFastForward, NoRemoteBranch };

static PushFailure handleError(const QString &text, QString *pushFallbackCommand)
{
    if (text.contains("non-fast-forward"))
        return PushFailure::NonFastForward;

    if (text.contains("has no upstream branch")) {
        const QStringList lines = text.split('\n', Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            /* Extract the suggested command from the git output which
                 * should be similar to the following:
                 *
                 *     git push --set-upstream origin add_set_upstream_dialog
                 */
            const QString trimmedLine = line.trimmed();
            if (trimmedLine.startsWith("git push")) {
                *pushFallbackCommand = trimmedLine;
                break;
            }
        }
        return PushFailure::NoRemoteBranch;
    }
    return PushFailure::Unknown;
};

void GitClient::push(const FilePath &workingDirectory, const QStringList &pushArgs)
{
    const auto commandHandler = [this, workingDirectory, pushArgs](const CommandResult &result) {
        QString pushFallbackCommand;
        const PushFailure pushFailure = handleError(result.cleanedStdErr(),
                                                    &pushFallbackCommand);
        if (result.result() == ProcessResult::FinishedWithSuccess) {
            updateCurrentBranch();
            return;
        }
        if (pushFailure == PushFailure::Unknown)
            return;

        if (pushFailure == PushFailure::NonFastForward) {
            const QColor warnColor = Utils::creatorColor(Theme::TextColorError);
            if (QMessageBox::question(
                    Core::ICore::dialogParent(), Tr::tr("Force Push"),
                    Tr::tr("Push failed. Would you like to force-push <span style=\"color:#%1\">"
                           "(rewrites remote history)</span>?")
                        .arg(QString::number(warnColor.rgba(), 16)),
                    QMessageBox::Yes | QMessageBox::No,
                    QMessageBox::No) != QMessageBox::Yes) {
                return;
            }
            const auto commandHandler = [](const CommandResult &result) {
                if (result.result() == ProcessResult::FinishedWithSuccess)
                    updateCurrentBranch();
            };
            enqueueCommand({workingDirectory,
                            QStringList{"push", "--force-with-lease"} + pushArgs,
                            RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage, {}, {},
                            commandHandler});
            return;
        }
        // NoRemoteBranch case
        if (QMessageBox::question(
                Core::ICore::dialogParent(), Tr::tr("No Upstream Branch"),
                Tr::tr("Push failed because the local branch \"%1\" "
                       "does not have an upstream branch on the remote.\n\n"
                       "Would you like to create the branch \"%1\" on the "
                       "remote and set it as upstream?")
                    .arg(synchronousCurrentLocalBranch(workingDirectory)),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        const QStringList fallbackCommandParts = pushFallbackCommand.split(' ', Qt::SkipEmptyParts);
        const auto commandHandler = [workingDirectory](const CommandResult &result) {
            if (result.result() == ProcessResult::FinishedWithSuccess)
                updateBranches(workingDirectory);
        };
        enqueueCommand({workingDirectory, fallbackCommandParts.mid(1),
                        RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage, {}, {}, commandHandler});
    };
    enqueueCommand({workingDirectory, QStringList({"push"}) + pushArgs,
                    RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage, {}, {}, commandHandler});
}

bool GitClient::synchronousMerge(const FilePath &workingDirectory, const QString &branch,
                                 bool allowFastForward)
{
    const QString command = "merge";
    QStringList arguments = {command};
    if (!allowFastForward)
        arguments << "--no-ff";
    arguments << branch;
    return executeAndHandleConflicts(workingDirectory, arguments, command);
}

bool GitClient::canRebase(const FilePath &workingDirectory) const
{
    const FilePath gitDir = findGitDirForRepository(workingDirectory);
    if (gitDir.pathAppended("rebase-apply").exists()
            || gitDir.pathAppended("rebase-merge").exists()) {
        VcsOutputWindow::appendError(workingDirectory,
                    Tr::tr("Rebase, merge or \"am\" is in progress. Finish "
                       "or abort it and then try again."));
        return false;
    }
    return true;
}

void GitClient::rebase(const FilePath &workingDirectory, const QString &argument)
{
    vcsExecAbortable(workingDirectory, {"rebase", argument}, true);
}

void GitClient::cherryPick(const FilePath &workingDirectory, const QString &argument)
{
    vcsExecAbortable(workingDirectory, {"cherry-pick", argument});
}

void GitClient::revert(const FilePath &workingDirectory, const QString &argument)
{
    vcsExecAbortable(workingDirectory, {"revert", argument});
}

// Executes a command asynchronously. Work tree is expected to be clean.
// Stashing is handled prior to this call.
void GitClient::vcsExecAbortable(const FilePath &workingDirectory, const QStringList &arguments,
                                 bool isRebase, const QString &abortCommand,
                                 const CommandHandler &handler)
{
    QTC_ASSERT(!arguments.isEmpty(), return);
    const QString abortString = abortCommand.isEmpty() ? arguments.at(0) : abortCommand;
    const ProgressParser progressParser = isRebase ? GitProgressParser() : ProgressParser();
    enqueueCommand({workingDirectory, arguments,
                    RunFlag::ShowStdOut | RunFlag::ShowSuccessMessage | RunFlag::ExpectRepoChanges,
                    progressParser, {},
                    [workingDirectory, abortString, handler](const CommandResult &result) {
                        handleConflictResponse(result, workingDirectory, abortString);
                        if (handler)
                            handler(result);
                    }});
}

bool GitClient::synchronousRevert(const FilePath &workingDirectory, const QString &commit)
{
    const QString command = "revert";
    // Do not stash if --continue or --abort is given as the commit
    if (!commit.startsWith('-') && !beginStashScope(workingDirectory, command))
        return false;
    return executeAndHandleConflicts(workingDirectory, {command, "--no-edit", commit}, command);
}

bool GitClient::synchronousCherryPick(const FilePath &workingDirectory, const QStringList &commits)
{
    if (commits.isEmpty())
        return false;

    const QString command = "cherry-pick";
    // "commit" might be --continue or --abort
    const bool isRealCommit = !commits.first().startsWith('-');
    if (isRealCommit && !beginStashScope(workingDirectory, command))
        return false;

    QStringList arguments = {command};
    if (isRealCommit && isRemoteCommit(workingDirectory, commits.first()))
        arguments << "-x";
    arguments << commits;

    return executeAndHandleConflicts(workingDirectory, arguments, command);
}

void GitClient::interactiveRebase(const FilePath &workingDirectory, const QString &commit, bool fixup)
{
    QStringList arguments = {"rebase", "-i"};
    if (fixup)
        arguments << "--autosquash";
    if (settings().rebaseMerges.value())
        arguments << "--rebase-merges";
    if (settings().updateRefs.value())
        arguments << "--update-refs";
    arguments << commit + '^';
    if (fixup)
        m_disableSequenceEditor = true;
    vcsExecAbortable(workingDirectory, arguments, true);
    if (fixup)
        m_disableSequenceEditor = false;
}

QString GitClient::msgNoChangedFiles()
{
    return Tr::tr("There are no modified files.");
}

QString GitClient::msgNoCommits(bool includeRemote)
{
    return includeRemote ? Tr::tr("No commits were found") : Tr::tr("No local commits were found");
}

void GitClient::stashPop(const FilePath &workingDirectory, const QString &stash)
{
    QStringList arguments = {"stash", "pop"};
    if (!stash.isEmpty())
        arguments << stash;
    const auto commandHandler = [workingDirectory](const CommandResult &result) {
        handleConflictResponse(result, workingDirectory);
    };
    enqueueCommand({workingDirectory, arguments,
                    RunFlag::ShowStdOut | RunFlag::ExpectRepoChanges, {}, {}, commandHandler});
}

bool GitClient::synchronousStashRestore(const FilePath &workingDirectory,
                                        const QString &stash,
                                        bool pop,
                                        const QString &branch /* = QString()*/) const
{
    QStringList arguments = {"stash"};
    if (branch.isEmpty())
        arguments << QLatin1String(pop ? "pop" : "apply") << stash;
    else
        arguments << "branch" << branch << stash;
    return executeAndHandleConflicts(workingDirectory, arguments);
}

bool GitClient::synchronousStashRemove(const FilePath &workingDirectory, const QString &stash,
                                       QString *errorMessage) const
{
    QStringList arguments = {"stash"};
    if (stash.isEmpty())
        arguments << "clear";
    else
        arguments << "drop" << stash;

    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments);
    if (result.result() == ProcessResult::FinishedWithSuccess) {
        const QString output = result.cleanedStdOut();
        if (!output.isEmpty())
            VcsOutputWindow::appendSilently(workingDirectory, output);
        return true;
    }
    msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), errorMessage);
    return false;
}

/* Parse a stash line in its 2 manifestations (with message/without message containing
 * <base_hash>+subject):
\code
stash@{1}: WIP on <branch>: <base_hash> <subject_base_hash>
stash@{2}: On <branch>: <message>
\endcode */

static std::optional<Stash> parseStashLine(const QString &l)
{
    const QChar colon = ':';
    const int branchPos = l.indexOf(colon);
    if (branchPos < 0)
        return {};
    const int messagePos = l.indexOf(colon, branchPos + 1);
    if (messagePos < 0)
        return {};
    // Branch spec
    const int onIndex = l.indexOf("on ", branchPos + 2, Qt::CaseInsensitive);
    if (onIndex == -1 || onIndex >= messagePos)
        return {};
    return Stash{l.left(branchPos),
                 l.mid(onIndex + 3, messagePos - onIndex - 3),
                 l.mid(messagePos + 2)}; // skip blank
}

QList<Stash> GitClient::synchronousStashList(const FilePath &workingDirectory) const
{
    const QStringList arguments = {"stash", "list", noColorOption};
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments,
                                                    RunFlag::ForceCLocale);
    if (result.result() != ProcessResult::FinishedWithSuccess) {
        msgCannotRun(arguments, workingDirectory, result.cleanedStdErr(), nullptr);
        return {};
    }
    const QStringList lines = splitLines(result.cleanedStdOut());
    QList<Stash> stashes;
    for (const QString &line : lines) {
        const auto stash = parseStashLine(line);
        if (stash)
            stashes.push_back(*stash);
    }
    return stashes;
}

// Read a single-line config value, return trimmed
QString GitClient::readConfigValue(const FilePath &workingDirectory, const QString &configVar) const
{
    return readOneLine(workingDirectory, {"config", configVar});
}

QString GitClient::commentMarker(const Utils::FilePath &workingDirectory)
{
    const QString commentMarker = readConfigValue(workingDirectory, "core.commentChar");
    return commentMarker.isEmpty() ? QString(Constants::DEFAULT_COMMENT_CHAR) : commentMarker;
}

void GitClient::setConfigValue(const FilePath &workingDirectory, const QString &configVar,
                               const QString &value) const
{
    readOneLine(workingDirectory, {"config", configVar, value});
}

QString GitClient::readGitVar(const FilePath &workingDirectory, const QString &configVar) const
{
    return readOneLine(workingDirectory, {"var", configVar});
}

static TextEncoding configFileEncoding()
{
    // Git for Windows always uses UTF-8 for configuration:
    // https://github.com/msysgit/msysgit/wiki/Git-for-Windows-Unicode-Support#convert-config-files
    static const TextEncoding encoding =
            HostOsInfo::isWindowsHost() ? TextEncoding::Utf8 : TextEncoding::encodingForLocale();
    return encoding;
}

QString GitClient::readOneLine(const FilePath &workingDirectory, const QStringList &arguments) const
{
    const CommandResult result = vcsSynchronousExec(workingDirectory, arguments,
                                                    RunFlag::NoOutput, vcsTimeoutS(),
                                                    configFileEncoding());
    if (result.result() == ProcessResult::FinishedWithSuccess)
        return result.cleanedStdOut().trimmed();
    return {};
}

void GitClient::readConfigAsync(const FilePath &workingDirectory, const QStringList &arguments,
                                const CommandHandler &handler)
{
    enqueueCommand({workingDirectory, arguments, RunFlag::NoOutput, {}, configFileEncoding(),
                    handler});
}

QString GitClient::styleColorName(TextEditor::TextStyle style)
{
    using namespace TextEditor;

    const FontSettingsData fs = globalFontSettings().data();
    QColor color = fs.colorScheme().formatFor(style).foreground();
    if (!color.isValid())
        color = fs.colorScheme().formatFor(C_TEXT).foreground();
    return color.name();
}

bool GitClient::StashInfo::init(const FilePath &workingDirectory, const QString &command,
                                StashFlag flag, PushAction pushAction)
{
    m_workingDir = workingDirectory;
    m_flags = flag;
    m_pushAction = pushAction;
    QString errorMessage;
    QString statusOutput;
    switch (gitClient().gitStatus(m_workingDir, StatusModes(NoUntracked | NoSubmodules),
                                &statusOutput, &errorMessage)) {
    case StatusResult::Changed:
        if (m_flags & NoPrompt)
            executeStash(command, &errorMessage);
        else
            stashPrompt(command, statusOutput, &errorMessage);
        break;
    case StatusResult::Unchanged:
        m_stashResult = StashUnchanged;
        break;
    case StatusResult::Failed:
        m_stashResult = StashFailed;
        break;
    }

    if (m_stashResult == StashFailed)
        VcsOutputWindow::appendError(m_workingDir, errorMessage);
    return !stashingFailed();
}

void GitClient::StashInfo::stashPrompt(const QString &command, const QString &statusOutput,
                                       QString *errorMessage)
{
    QMessageBox msgBox(QMessageBox::Question, Tr::tr("Uncommitted Changes Found"),
                       Tr::tr("What would you like to do with local changes in:") + "\n\n\""
                       + m_workingDir.toUserOutput() + '\"',
                       QMessageBox::NoButton, ICore::dialogParent());

    msgBox.setDetailedText(statusOutput);

    QPushButton *stashAndPopButton = msgBox.addButton(Tr::tr("Stash && &Pop"), QMessageBox::AcceptRole);
    stashAndPopButton->setToolTip(Tr::tr("Stash local changes and pop when %1 finishes.").arg(command));

    QPushButton *stashButton = msgBox.addButton(Tr::tr("&Stash"), QMessageBox::AcceptRole);
    stashButton->setToolTip(Tr::tr("Stash local changes and execute %1.").arg(command));

    QPushButton *discardButton = msgBox.addButton(Tr::tr("&Discard"), QMessageBox::AcceptRole);
    discardButton->setToolTip(Tr::tr("Discard (reset) local changes and execute %1.").arg(command));

    QPushButton *ignoreButton = nullptr;
    if (m_flags & AllowUnstashed) {
        ignoreButton = msgBox.addButton(QMessageBox::Ignore);
        ignoreButton->setToolTip(Tr::tr("Execute %1 with local changes in working directory.")
                                 .arg(command));
    }

    QPushButton *cancelButton = msgBox.addButton(QMessageBox::Cancel);
    cancelButton->setToolTip(Tr::tr("Cancel %1.").arg(command));

    QPushButton *diffButton = msgBox.addButton(Tr::tr("Di&ff && Cancel"), QMessageBox::RejectRole);
    diffButton->setToolTip(Tr::tr("Show a diff of the local changes and cancel %1.").arg(command));

    msgBox.exec();

    if (msgBox.clickedButton() == discardButton) {
        m_stashResult = gitClient().synchronousReset(m_workingDir, QStringList(), errorMessage) ?
                    StashUnchanged : StashFailed;
    } else if (msgBox.clickedButton() == ignoreButton) { // At your own risk, so.
        m_stashResult = NotStashed;
    } else if (msgBox.clickedButton() == cancelButton) {
        m_stashResult = StashCanceled;
    } else if (msgBox.clickedButton() == diffButton) {
        m_stashResult = StashCanceled;
        gitClient().diffUnstagedRepository(m_workingDir);
    } else if (msgBox.clickedButton() == stashButton) {
        const bool result = gitClient().executeSynchronousStash(
                    m_workingDir, creatorStashMessage(command), false, errorMessage);
        m_stashResult = result ? StashUnchanged : StashFailed;
    } else if (msgBox.clickedButton() == stashAndPopButton) {
        executeStash(command, errorMessage);
    }
}

void GitClient::StashInfo::executeStash(const QString &command, QString *errorMessage)
{
    m_message = creatorStashMessage(command);
    if (!gitClient().executeSynchronousStash(m_workingDir, m_message, false, errorMessage))
        m_stashResult = StashFailed;
    else
        m_stashResult = Stashed;
 }

bool GitClient::StashInfo::stashingFailed() const
{
    switch (m_stashResult) {
    case StashCanceled:
    case StashFailed:
        return true;
    case NotStashed:
        return !(m_flags & AllowUnstashed);
    default:
        return false;
    }
}

void GitClient::StashInfo::end()
{
    if (m_stashResult == Stashed) {
        const QString stashName = stashNameFromMessage(m_workingDir, m_message);
        if (!stashName.isEmpty())
            gitClient().stashPop(m_workingDir, stashName);
    }

    if (m_pushAction == NormalPush)
        gitClient().push(m_workingDir);
    else if (m_pushAction == PushToGerrit)
        gerritPush(m_workingDir);

    m_pushAction = NoPush;
    m_stashResult = NotStashed;
}

GitRemote::GitRemote(const QString &location) : Core::IVersionControl::RepoUrl(location)
{
    if (isValid && protocol == "file")
        isValid = QDir(path).exists() || QDir(path + ".git").exists();
}

QString GitClient::suggestedLocalBranchName(
        const FilePath &workingDirectory,
        const QStringList &localNames,
        const QString &target,
        BranchTargetType targetType)
{
    QString initialName;
    if (targetType == BranchTargetType::Remote) {
        initialName = target.mid(target.lastIndexOf('/') + 1);
    } else {
        const Result<QString> res =
                gitClient().synchronousLog(workingDirectory,
                                           {"-n", "1", "--format=%s", target},
                                           RunFlag::NoOutput);
        if (res)
            initialName = res->trimmed();
        else
            VcsOutputWindow::appendError(workingDirectory, res.error());
    }
    QString suggestedName = initialName;
    int i = 2;
    while (localNames.contains(suggestedName)) {
        suggestedName = initialName + QString::number(i);
        ++i;
    }

    return suggestedName;
}

void GitClient::addChangeActions(QMenu *menu, const FilePath &source, const QString &change, int line)
{
    QTC_ASSERT(!change.isEmpty(), return);
    const FilePath &workingDir = fileWorkingDirectory(source);
    const bool isRange = change.contains("..");
    menu->addAction(Tr::tr("Cherr&y-Pick %1").arg(change), [workingDir, change] {
        gitClient().synchronousCherryPick(workingDir, {change});
    });
    menu->addAction(Tr::tr("Re&vert %1").arg(change), [workingDir, change] {
        gitClient().synchronousRevert(workingDir, change);
    });
    if (!isRange) {
        menu->addAction(Tr::tr("C&heckout %1").arg(change), [workingDir, change] {
            gitClient().checkout(workingDir, change);
        });
        menu->addAction(Tr::tr("Create &Branch from %1...").arg(change), [workingDir, change] {
            const QStringList localBranches =
                gitClient().synchronousRepositoryBranches(workingDir.toFSPathString());
            BranchAddDialog dialog(localBranches, BranchAddDialog::Type::AddBranch,
                                   Core::ICore::dialogParent());
            dialog.setBranchName(suggestedLocalBranchName(workingDir, localBranches, change,
                                                          BranchTargetType::Commit));
            dialog.setCheckoutVisible(true);
            if (dialog.exec() != QDialog::Accepted)
                return;

            const QString newBranch = dialog.branchName();
            QString output;
            QString errorMessage;
            if (!gitClient().synchronousBranchCmd(workingDir,
                                                  {"--no-track", newBranch, change},
                                                  &output, &errorMessage)) {
                VcsOutputWindow::appendError(workingDir, errorMessage);
                return;
            }

            if (dialog.checkout())
                gitClient().checkout(workingDir, newBranch);
            else
                VcsManager::emitRepositoryChanged(workingDir);
        });

        connect(menu->addAction(Tr::tr("&Interactive Rebase from %1...").arg(change)),
                &QAction::triggered, [workingDir, change] {
            startRebaseFromCommit(workingDir, change);
        });

        connect(menu->addAction(Tr::tr("Edit Commit Message of %1...").arg(change)),
                &QAction::triggered, [workingDir, change] {
            editCommitMessage(workingDir, change);
        });
    }
    QAction *logAction = menu->addAction(Tr::tr("&Log for %1").arg(change), [workingDir, change] {
        gitClient().log(workingDir, QString(), false, {change});
    });
    if (isRange) {
        menu->setDefaultAction(logAction);
    } else {
        const FilePath filePath = source;
        if (!filePath.isDir()) {
            menu->addAction(Tr::tr("Sh&ow file \"%1\" on revision %2").arg(filePath.fileName(), change),
                            [workingDir, change, source, line] {
                gitClient().openShowEditor(workingDir, change, source, {}, line);
            });
        }
        menu->addAction(Tr::tr("Add &Tag for %1...").arg(change), [workingDir, change] {
            QString output;
            QString errorMessage;
            gitClient().synchronousTagCmd(workingDir, QStringList(), &output, &errorMessage);

            const QStringList tags = output.split('\n');
            BranchAddDialog dialog(tags, BranchAddDialog::Type::AddTag, Core::ICore::dialogParent());

            if (dialog.exec() == QDialog::Rejected)
                return;

            const QString tag = dialog.branchName();
            const QString annotation = dialog.annotation();
            const auto args = [annotation, tag, change] {
                if (annotation.isEmpty())
                    return QStringList{tag, change};
                return QStringList{"-a", "-m", annotation, tag, change};
            };
            gitClient().synchronousTagCmd(workingDir, args(), &output, &errorMessage);
            VcsOutputWindow::appendSilently(workingDir, output);
            if (!errorMessage.isEmpty())
                VcsOutputWindow::appendError(workingDir, errorMessage);
        });

        auto resetChange = [workingDir, change](const QByteArray &resetType) {
            gitClient().reset(workingDir, QLatin1String("--" + resetType), change);
        };
        auto resetMenu = new QMenu(Tr::tr("&Reset to Change %1").arg(change), menu);
        resetMenu->addAction(Tr::tr("&Hard"), std::bind(resetChange, "hard"));
        resetMenu->addAction(Tr::tr("&Mixed"), std::bind(resetChange, "mixed"));
        resetMenu->addAction(Tr::tr("&Soft"), std::bind(resetChange, "soft"));
        menu->addMenu(resetMenu);
    }

    menu->addAction((isRange ? Tr::tr("Di&ff %1") : Tr::tr("Di&ff Against %1")).arg(change),
                    [workingDir, change] {
        gitClient().diffRepository(workingDir, change, {});
    });
    if (!isRange) {
        if (!gitClient().m_diffCommit.isEmpty()) {
            menu->addAction(Tr::tr("Diff &Against Saved %1").arg(gitClient().m_diffCommit),
                            [workingDir, change] {
                gitClient().diffRepository(workingDir, gitClient().m_diffCommit, change);
                gitClient().m_diffCommit.clear();
            });
        }
        menu->addAction(Tr::tr("&Save for Diff"), [change] {
            gitClient().m_diffCommit = change;
        });
    }
}

FilePath GitClient::fileWorkingDirectory(const Utils::FilePath &file)
{
    Utils::FilePath path = file;
    if (!path.isEmpty() && !path.isDir())
        path = path.parentDir();
    while (!path.isEmpty() && !path.exists())
        path = path.parentDir();
    return path;
}

IEditor *GitClient::openShowEditor(const FilePath &workingDirectory, const QString &ref,
                                   const FilePath &path, ShowEditor showSetting, int line)
{
    const FilePath topLevel = VcsManager::findTopLevelForDirectory(workingDirectory);
    const QString relativePath = path.isRelativePath()
                                     ? path.path()
                                     : path.relativeChildPath(topLevel).path();
    const FilePath fullPath = topLevel.pathAppended(relativePath);

    const QByteArray content = synchronousShow(topLevel, ref + ":" + relativePath);
    if (showSetting == ShowEditor::OnlyIfDifferent) {
        if (content.isEmpty())
            return nullptr;
        QByteArray fileContent;
        if (TextFileFormat::readFileUtf8(fullPath, {}, &fileContent)) {
            if (fileContent == content)
                return nullptr; // open the file for read/write
        }
    }

    const QString documentId = gitDocumentId(".GitShow.") + topLevel.toUrlishString() + "." + relativePath;
    QString title = Tr::tr("Git Show %1:%2").arg(ref, relativePath);
    IEditor *editor = EditorManager::openEditorWithContents(Id(), &title, content, documentId,
                                                            EditorManager::DoNotSwitchToDesignMode);
    editor->document()->setProperty("GitReference", ref);
    editor->document()->setProperty("GitRepository", topLevel.path());
    editor->document()->setTemporary(true);
    editor->gotoLine(line);
    VcsBase::setSource(editor->document(), fullPath);
    repeatInstantBlame();
    return editor;
}

void GitClient::resolveLine(const FilePath &workingDirectory,
                            const QString &relativeFilePath,
                            int originalLine,
                            const QString &hash,
                            const std::function<void(const QString &, int)> &callback)
{
    if (!callback)
        return;
    if (hash.isEmpty()) {
        callback(relativeFilePath, originalLine);
        return;
    }

    const QString linePattern = QString("-L%1,%1").arg(originalLine);
    const auto command = [callback, originalLine, relativeFilePath](const CommandResult &result) {
        const QStringList blame = result.cleanedStdOut().split('\n');
        if (blame.size() < 12) {
            callback(relativeFilePath, originalLine);
            return;
        }
        QString newFilePath;
        if (blame.at(10).startsWith("filename"))
            newFilePath = blame.at(10).mid(9);
        else if (blame.at(11).startsWith("filename"))
            newFilePath = blame.at(11).mid(9);

        const QStringList items = blame.first().split(' '); // <hash> <new line> <original line> <lines>
        if (items.size() != 4) {
            callback(relativeFilePath, originalLine);
            return;
        }
        bool ok = false;
        const int newLine = items.at(1).toInt(&ok);
        callback(newFilePath, newLine && ok ? newLine : originalLine);
    };

    const QStringList args =
        {"blame", "--porcelain", "--reverse", linePattern, hash, "--", relativeFilePath};
    enqueueCommand({workingDirectory, {args}, RunFlag::NoOutput, {}, {}, command});
}

ColorNames GitClient::colorNames()
{
    ColorNames result;
    result.author = styleColorName(TextEditor::C_LOG_AUTHOR_NAME);
    result.date = styleColorName(TextEditor::C_LOG_COMMIT_DATE);
    result.hash = styleColorName(TextEditor::C_LOG_COMMIT_HASH);
    result.decoration = styleColorName(TextEditor::C_LOG_DECORATION);
    result.subject = styleColorName(TextEditor::C_LOG_COMMIT_SUBJECT);
    result.body = styleColorName(TextEditor::C_TEXT);
    return result;
}

} // Git::Internal

#include "gitclient.moc"
