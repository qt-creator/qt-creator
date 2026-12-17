// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "gitplugin.h"

#include "branchmodel.h"
#include "branchview.h"
#include "changeselectiondialog.h"
#include "commitdata.h"
#include "gitclient.h"
#include "gitconstants.h"
#include "giteditor.h"
#include "gitgraphmodel.h"
#include "gitgraphview.h"
#include "gitgrep.h"
#include "githighlighters.h"
#include "gitsettings.h"
#include "gitsubmiteditor.h"
#include "gitsubmiteditorwidget.h"
#include "gittr.h"
#include "gitutils.h"
#include "instantblame.h"
#include "logchangedialog.h"
#include "mcpsupport.h"
#include "remotedialog.h"
#include "stashdialog.h"
#include "temporarypatchfile.h"

#include "gerrit/gerritplugin.h"

#include <coreplugin/icore.h>
#include <coreplugin/progressmanager/progressmanager.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/documentmanager.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/actioncontainer.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/idocument.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/locator/commandlocator.h>
#include <coreplugin/modemanager.h>
#include <coreplugin/navigationwidget.h>
#include <coreplugin/outputwindow.h>
#include <coreplugin/vcsmanager.h>

#include <extensionsystem/iplugin.h>

#include <texteditor/fontsettings.h>
#include <texteditor/mergeconflict.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>

#include <utils/aggregate.h>
#include <utils/action.h>
#include <utils/aiassistance.h>
#include <utils/algorithm.h>
#include <utils/commandline.h>
#include <utils/completingtextedit.h>
#include <utils/fileutils.h>
#include <utils/macroexpander.h>
#include <utils/pathchooser.h>
#include <utils/infobar.h>
#include <utils/qtcassert.h>
#include <utils/qtcsettings.h>
#include <utils/stringutils.h>
#include <utils/theme/theme.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <vcsbase/cleandialog.h>
#include <vcsbase/commonvcssettings.h>
#include <vcsbase/submiteditorwidget.h>
#include <vcsbase/submitfilemodel.h>
#include <vcsbase/vcsbaseconstants.h>
#include <vcsbase/vcsbaseeditor.h>
#include <vcsbase/vcsbaseeditorconfig.h>
#include <vcsbase/vcsbaseplugin.h>
#include <vcsbase/vcscommand.h>
#include <vcsbase/vcsoutputformatter.h>
#include <vcsbase/vcsoutputwindow.h>

#include <nanotrace/nanotrace.h>

#include <QtTaskTree/QBarrier>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDebug>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QContextMenuEvent>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScopeGuard>
#include <QSplitter>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <memory>

#ifdef WITH_TESTS
#include "gerrit/gerritdialog.h"
#include "gerrit/gerritmodel.h"
#include "gerrit/gerritparameters.h"

#include <coreplugin/outputwindow.h>

#include <projectexplorer/project.h>
#include <projectexplorer/projectmanager.h>

#include <utils/elidinglabel.h>
#include <utils/fancylineedit.h>
#include <utils/guitest.h>
#include <utils/hostosinfo.h>
#include <utils/stylehelper.h>

#include <QAbstractItemModelTester>
#include <QAbstractProxyModel>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QHeaderView>
#include <QImage>
#include <QStyleOptionViewItem>
#include <QPainter>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeView>
#endif

Q_DECLARE_METATYPE(Git::Internal::FileStates)

using namespace Core;
using namespace QtTaskTree;
using namespace TextEditor;
using namespace Utils;
using namespace VcsBase;
using namespace std::placeholders;

namespace Git::Internal {

static Q_LOGGING_CATEGORY(log, "qtc.vcs.git", QtWarningMsg);
static Q_LOGGING_CATEGORY(status, "qtc.vcs.git.status", QtWarningMsg);

using GitClientMemberFunc = void (GitClient::*)(const FilePath &);

class GitReflogEditorWidget : public GitEditorWidget
{
public:
    GitReflogEditorWidget()
    {
        setLogEntryPattern(GitReflogHighlighter::entryPattern().pattern());
    }

    QString revisionSubject(const QTextBlock &inBlock) const override
    {
        const QString text = inBlock.text();
        return text.mid(text.indexOf(' ') + 1);
    }
};

class GitLogEditorWidget : public QWidget
{
public:
    GitLogEditorWidget(GitEditorWidget *gitEditor)
    {
        auto vlayout = new QVBoxLayout;
        vlayout->setSpacing(0);
        vlayout->setContentsMargins(0, 0, 0, 0);
        vlayout->addWidget(gitEditor->addFilterWidget());
        vlayout->addWidget(gitEditor);
        setLayout(vlayout);

        auto textAgg = Aggregation::Aggregate::parentAggregate(gitEditor);
        auto agg = textAgg ? textAgg : new Aggregation::Aggregate;
        agg->add(this);
        agg->add(gitEditor);
        setFocusProxy(gitEditor);
    }
};

template<class Editor>
class GitLogEditorWidgetT : public GitLogEditorWidget
{
public:
    GitLogEditorWidgetT() : GitLogEditorWidget(new Editor) {}
};

// GitPlugin

class GitPluginPrivate final : public VersionControlBase
{
    Q_OBJECT

public:
    GitPluginPrivate();
    ~GitPluginPrivate() final;

    // IVersionControl
    QString displayName() const final { return "Git"; }
    Id id() const final;

    bool isVcsFileOrDirectory(const FilePath &filePath) const final;

    bool managesDirectory(const FilePath &directory, FilePath *topLevel) const final;
    bool managesFile(const FilePath &workingDirectory, const QString &fileName) const final;
    FilePaths unmanagedFiles(const FilePaths &filePaths) const final;

    bool isConfigured() const final;
    FilePaths monitorDirectory(const Utils::FilePath &path, bool monitor) final;
    bool supportsOperation(Operation operation) const final;
    bool vcsOpen(const FilePath &filePath) final;
    bool vcsAdd(const FilePath &filePath) final;
    bool vcsDelete(const FilePath &filePath) final;
    bool vcsMove(const FilePath &from, const FilePath &to) final;
    bool vcsCreateRepository(const FilePath &directory) final;

    void vcsAnnotate(const FilePath &filePath, int line) final;
    void vcsLog(const Utils::FilePath &topLevel, const Utils::FilePath &relativePath) final {
        gitClient().log(topLevel, relativePath.path(), true);
    }
    void vcsDiff(const Utils::FilePath &topLevel, const Utils::FilePath &relativePath) final {
        // single files show their working tree changes inline, directories
        // keep the classic multi file diff view
        if (topLevel.resolvePath(relativePath).isFile())
            gitClient().inlineDiffFile(topLevel, relativePath.path());
        else
            gitClient().diffPath(topLevel, relativePath.path());
    }
    void vcsFillFileActionMenu(QMenu *menu,
                               const Utils::FilePath &topLevel,
                               const Utils::FilePath &relativePath,
                               VcsFileState vcsFileState) final;
    void vcsDescribe(const FilePath &source, const QString &id) final { gitClient().show(source, id); }

    // Changes view
    bool supportsChangesView() const final { return true; }
    bool supportsStaging() const final { return true; }
    void requestRepositoryStatus(const FilePath &repository) final
    {
        gitClient().requestModificationUpdate(repository);
    }
    Utils::FilePaths subRepositories(const FilePath &repository) final
    {
        return Utils::filtered(gitClient().submodulePaths(repository),
                               [](const FilePath &path) { return path.isDir(); });
    }
    void diffChangedFile(const FilePath &repository, const QString &relativePath,
                         VcsFileStatus::Section section) final
    {
        if (section == VcsFileStatus::Section::Conflicted) {
            gitClient().merge(repository, {relativePath});
            return;
        }
        if (section == VcsFileStatus::Section::Staged)
            gitClient().inlineDiffStagedFile(repository, relativePath);
        else
            gitClient().inlineDiffFile(repository, relativePath);
    }
    void stageFile(const FilePath &repository, const QString &relativePath) final
    {
        gitClient().addFile(repository, relativePath);
    }
    void unstageFile(const FilePath &repository, const QString &relativePath) final
    {
        gitClient().reset(repository, relativePath);
    }
    bool commitFiles(const FilePath &repository, const QStringList &relativePaths,
                     const QString &message) final
    {
        Q_UNUSED(relativePaths) // Git commits the staged index.
        return gitClient().synchronousCommit(repository, message);
    }
    void revertChangedFile(const FilePath &repository, const QString &relativePath) final
    {
        // Reverts only the working tree changes (revertStaging = false). The Changes
        // view hides "Revert..." for rows in the Staged section; unstaging first is
        // the natural flow there.
        if (gitClient().synchronousCheckoutFiles(repository, {relativePath}, {}, nullptr,
                                                 /*revertStaging=*/false)) {
            VcsOutputWindow::appendMessage(
                repository, Tr::tr("File \"%1\" reverted.\n").arg(relativePath));
        }
    }
    void updateRepositoryStatus(const FilePath &repository, const VcsFileStatusList &status)
    {
        setRepositoryStatus(repository, status);
    }

    ExecutableItem cloneTask(const CloneTaskData &data) const final;

    void fillLinkContextMenu(QMenu *menu,
                             const FilePath &workingDirectory,
                             const QString &reference) final
    {
        menu->addAction(Tr::tr("&Copy \"%1\"").arg(reference),
                        [reference] { setClipboardAndSelection(reference); });
        QAction *action = menu->addAction(Tr::tr("&Describe Change %1").arg(reference),
                                          [this, workingDirectory, reference] {
            vcsDescribe(workingDirectory, reference);
        });
        menu->setDefaultAction(action);
        GitClient::addChangeActions(menu, workingDirectory, reference);
    }

    bool handleLink(const FilePath &workingDirectory, const QString &reference) final
    {
        if (reference.contains(".."))
            gitClient().log(workingDirectory, {}, false, {reference});
        else
            gitClient().show(workingDirectory, reference);
        return true;
    }

    RepoUrl getRepoUrl(const QString &location) const override;

    FilePaths additionalToolsPath() const final;

    bool vcsFileAction(const Utils::FilePath &topLevel, const Utils::FilePath &filePath,
                       FileAction action);

    bool isCommitEditorOpen() const;
    void startCommit(CommitType commitType = SimpleCommit);
    void updateBranches(const FilePath &repository);
    void updateCurrentBranch();

    void manageRemotes();
    void initRepository();
    bool canRebase(const FilePath &workingDirectory);
    void startRebaseFromCommit(const FilePath &workingDirectory, QString commit, bool fixup = false);
    void editCommitMessage(const FilePath &workingDirectory, const QString &commit);

    void updateActions(VersionControlBase::ActionState) override;
    bool activateCommit() override;
    void discardCommit() override { cleanCommitMessageFile(); }

    void diffCurrentFile(GitClient::DiffMode diffMode);
    void diffUnstagedCurrentFile() { diffCurrentFile(GitClient::Unstaged); }
    void diffStagedCurrentFile() { diffCurrentFile(GitClient::Staged); }
    void diffProjectDirectory(GitClient::DiffMode diffMode);
    void diffUnstagedProjectDirectory() { diffProjectDirectory(GitClient::Unstaged); }
    void diffStagedProjectDirectory() { diffProjectDirectory(GitClient::Staged); }
    void logFile();
    void logSelection();
    void blameFile();
    void logProjectDirectory();
    void logRepository();
    void reflogRepository();
    void undoFileChanges(bool revertStaging);
    void resetRepository();
    void recoverDeletedFiles();
    void startRebase();
    void startChangeRelatedAction(const Id &id);
    void stageCurrentFile();
    void unstageCurrentFile();
    void gitkForCurrentFile();
    void gitkForCurrentFolder();
    void gitGui();
    void gitBash();
    void cleanProjectDirectory();
    void cleanRepository();
    void updateSubmodules();
    void createPatchesFromCommits();
    void cherryPickCommits(const QString &branch);
    void applyCurrentFilePatch();
    void applyClipboardPatch();
    void promptApplyPatch();

    void stash(bool unstagedOnly = false);
    void stashUnstaged();
    void stashSnapshot();
    void stashPop();
    void branchList();
    void stashList();
    void fetch();
    void pull();
    void push();
    void startMergeTool();
    void updateContinueAndAbortCommands();
    void applyCommandInProgress(GitClient::CommandInProgress command);
    void delayedPushToGerrit();

    Command *createCommand(QAction *action, ActionContainer *ac, Id id,
                           const Context &context, bool addToLocator,
                           const std::function<void()> &callback, const QKeySequence &keys);

    Action *createParameterAction(ActionContainer *ac,
                                           const QString &defaultText, const QString &parameterText,
                                           Id id, const Context &context, bool addToLocator,
                                           const std::function<void()> &callback,
                                           const QKeySequence &keys = QKeySequence());

    QAction *createFileAction(ActionContainer *ac,
                              const QString &defaultText, const QString &parameterText,
                              Id id, const Context &context, bool addToLocator,
                              const std::function<void()> &callback,
                              const QKeySequence &keys = QKeySequence());

    QAction *createProjectAction(ActionContainer *ac,
                                 const QString &defaultText, const QString &parameterText,
                                 Id id, const Context &context, bool addToLocator,
                                 void (GitPluginPrivate::*func)(),
                                 const QKeySequence &keys = QKeySequence());

    QAction *createRepositoryAction(ActionContainer *ac, const QString &text, Id id,
                                    const Context &context, bool addToLocator,
                                    const std::function<void()> &callback,
                                    const QKeySequence &keys = QKeySequence());
    QAction *createRepositoryAction(ActionContainer *ac, const QString &text, Id id,
                                    const Context &context, bool addToLocator,
                                    GitClientMemberFunc, const QKeySequence &keys = QKeySequence());

    QAction *createChangeRelatedRepositoryAction(const QString &text, Id id,
                                                 const Context &context);

    void updateRepositoryBrowserAction();
    IEditor *openSubmitEditor(const FilePath &fileName, const CommitData &cd);
    void cleanCommitMessageFile();
    void cleanRepository(const FilePath &directory);
    void applyPatch(const FilePath &workingDirectory, FilePath file = {});

    void instantBlameOnce();

    void onApplySettings();

    CommandLocator *m_commandLocator = nullptr;

    QAction *m_menuAction = nullptr;
    QAction *m_repositoryBrowserAction = nullptr;
    QAction *m_mergeToolAction = nullptr;
    QAction *m_openMergeEditorAction = nullptr;
    QAction *m_submoduleUpdateAction = nullptr;
    QAction *m_abortMergeAction = nullptr;
    QAction *m_abortRebaseAction = nullptr;
    QAction *m_abortCherryPickAction = nullptr;
    QAction *m_abortRevertAction = nullptr;
    QAction *m_skipRebaseAction = nullptr;
    QAction *m_continueRebaseAction = nullptr;
    QAction *m_continueCherryPickAction = nullptr;
    QAction *m_continueRevertAction = nullptr;
    QAction *m_fixupCommitAction = nullptr;
    QAction *m_interactiveRebaseAction = nullptr;

    QList<Action *> m_fileActions;
    QList<Action *> m_projectActions;
    QList<QAction *> m_repositoryActions;
    Action *m_applyCurrentFilePatchAction = nullptr;

    Gerrit::Internal::GerritPlugin m_gerritPlugin;

    QPointer<StashDialog> m_stashDialog;
    BranchViewFactory m_branchViewFactory;
    GitGraphViewFactory m_graphViewFactory;
    QPointer<RemoteDialog> m_remoteDialog;
    FilePath m_submitRepository;
    FilePath m_commitMessageFileName;

    InstantBlame m_instantBlame;

    GitGrep gitGrep;

    VcsEditorFactory svnLogEditorFactory{
        {OtherContent,
         Git::Constants::GIT_SVN_LOG_EDITOR_ID,
         Tr::tr("Git SVN Log Editor"),
         "text/vnd.qtcreator.git.svnlog",
         [] { return new GitEditorWidget; },
         std::bind(&GitPluginPrivate::vcsDescribe, this, _1, _2)}};

    VcsEditorFactory logEditorFactory{
        {LogOutput,
         Git::Constants::GIT_LOG_EDITOR_ID,
         Tr::tr("Git Log Editor"),
         "text/vnd.qtcreator.git.log",
         [] { return new GitLogEditorWidgetT<GitEditorWidget>; },
         std::bind(&GitPluginPrivate::vcsDescribe, this, _1, _2)}};

    VcsEditorFactory reflogEditorFactory{
        {LogOutput,
         Git::Constants::GIT_REFLOG_EDITOR_ID,
         Tr::tr("Git Reflog Editor"),
         "text/vnd.qtcreator.git.reflog",
         [] { return new GitLogEditorWidgetT<GitReflogEditorWidget>; },
         std::bind(&GitPluginPrivate::vcsDescribe, this, _1, _2)}};

    VcsEditorFactory blameEditorFactory{
        {AnnotateOutput,
         Git::Constants::GIT_BLAME_EDITOR_ID,
         Tr::tr("Git Annotation Editor"),
         "text/vnd.qtcreator.git.annotation",
         [] { return new GitEditorWidget; },
         std::bind(&GitPluginPrivate::vcsDescribe, this, _1, _2)}};

    VcsEditorFactory commitTextEditorFactory{
        {OtherContent,
         Git::Constants::GIT_COMMIT_TEXT_EDITOR_ID,
         Tr::tr("Git Commit Editor"),
         "text/vnd.qtcreator.git.commit",
         [] { return new GitEditorWidget; },
         std::bind(&GitPluginPrivate::vcsDescribe, this, _1, _2)}};

    VcsEditorFactory rebaseEditorFactory{
        {OtherContent,
         Git::Constants::GIT_REBASE_EDITOR_ID,
         Tr::tr("Git Rebase Editor"),
         "text/vnd.qtcreator.git.rebase",
         [] { return new GitEditorWidget; },
         std::bind(&GitPluginPrivate::vcsDescribe, this, _1, _2)}};

private:
    QStringList lineRange(int &firstLine, bool allowSingleLine = false) const;
};

static GitPluginPrivate *dd = nullptr;

GitPluginPrivate::~GitPluginPrivate()
{
    cleanCommitMessageFile();
}

void GitPluginPrivate::onApplySettings()
{
    emit configurationChanged();
    updateRepositoryBrowserAction();
    const Result<FilePath> result = settings().gitExecutable();
    if (!result) {
        QTimer::singleShot(0, this, [errorMessage = result.error()] {
            AsynchronousMessageBox::warning(Tr::tr("Git Settings"), errorMessage);
        });
    }
}

void GitPluginPrivate::cleanCommitMessageFile()
{
    if (!m_commitMessageFileName.isEmpty()) {
        m_commitMessageFileName.removeFile();
        m_commitMessageFileName.clear();
    }
}

bool GitPluginPrivate::isCommitEditorOpen() const
{
    return !m_commitMessageFileName.isEmpty();
}

bool performFileAction(const FilePath &topLevel, const FilePath &relativePath,
                       IVersionControl::FileAction action)
{
    return dd->vcsFileAction(topLevel, relativePath, action);
}

IVersionControl *versionControl()
{
    return dd;
}

const VcsBasePluginState &currentState()
{
    return dd->currentState();
}

QString msgRepositoryLabel(const FilePath &repository)
{
    return repository.isEmpty() ?
            Tr::tr("<No repository>")  :
            Tr::tr("Repository: %1").arg(repository.toUserOutput());
}

// Returns a regular expression pattern with characters not allowed
// in branch and remote names.
QString invalidBranchAndRemoteNamePattern()
{
    return QLatin1String(
        "\\s"     // no whitespace
        "|~"      // no "~"
        "|\\^"    // no "^"
        "|\\["    // no "["
        "|\\.\\." // no ".."
        "|/\\."   // no slashdot
        "|:"      // no ":"
        "|@\\{"   // no "@{" sequence
        "|\\\\"   // no backslash
        "|//"     // no double slash
        "|^[/-]"  // no leading slash or dash
        "|\""     // no quotes
        "|\\*"    // no asterisk
        "|(^|[A-Z]+_)HEAD" // no HEAD, FETCH_HEAD etc.
    );
}

Command *GitPluginPrivate::createCommand(QAction *action, ActionContainer *ac, Id id,
                                  const Context &context, bool addToLocator,
                                  const std::function<void()> &callback, const QKeySequence &keys)
{
    Command *command = ActionManager::registerAction(action, id, context);
    if (!keys.isEmpty())
        command->setDefaultKeySequence(keys);
    if (ac)
        ac->addAction(command);
    if (addToLocator)
        m_commandLocator->appendCommand(command);
    connect(action, &QAction::triggered, this, callback);
    return command;
}

// Create a parameter action
Action *GitPluginPrivate::createParameterAction(ActionContainer *ac,
                                                  const QString &defaultText, const QString &parameterText,
                                                  Id id, const Context &context,
                                                  bool addToLocator, const std::function<void()> &callback,
                                                  const QKeySequence &keys)
{
    auto action = new Action(defaultText, parameterText, Action::EnabledWithParameter, this);
    Command *command = createCommand(action, ac, id, context, addToLocator, callback, keys);
    command->setAttribute(Command::CA_UpdateText);
    return action;
}

// Create an action to act on a file.
QAction *GitPluginPrivate::createFileAction(ActionContainer *ac,
                                     const QString &defaultText, const QString &parameterText,
                                     Id id, const Context &context, bool addToLocator,
                                     const std::function<void()> &callback,
                                     const QKeySequence &keys)
{
    Action *action = createParameterAction(ac, defaultText, parameterText, id, context,
                                                    addToLocator, callback, keys);
    m_fileActions.push_back(action);
    return action;
}

QAction *GitPluginPrivate::createProjectAction(ActionContainer *ac, const QString &defaultText,
                                        const QString &parameterText, Id id, const Context &context,
                                        bool addToLocator, void (GitPluginPrivate::*func)(),
                                        const QKeySequence &keys)
{
    Action *action = createParameterAction(ac, defaultText, parameterText, id, context,
                                                    addToLocator, std::bind(func, this), keys);
    m_projectActions.push_back(action);
    return action;
}

// Create an action to act on the repository
QAction *GitPluginPrivate::createRepositoryAction(ActionContainer *ac, const QString &text, Id id,
                                           const Context &context, bool addToLocator,
                                           const std::function<void()> &callback,
                                           const QKeySequence &keys)
{
    auto action = new QAction(text, this);
    createCommand(action, ac, id, context, addToLocator, callback, keys);
    m_repositoryActions.push_back(action);
    return action;
}

QAction *GitPluginPrivate::createChangeRelatedRepositoryAction(const QString &text, Id id,
                                                               const Context &context)
{
    return createRepositoryAction(nullptr, text, id, context, true,
                                  std::bind(&GitPluginPrivate::startChangeRelatedAction, this, id));
}

// Action to act on the repository forwarded to a git client member function
// taking the directory.
QAction *GitPluginPrivate::createRepositoryAction(ActionContainer *ac, const QString &text, Id id,
                                           const Context &context, bool addToLocator,
                                           GitClientMemberFunc func, const QKeySequence &keys)
{
    auto cb = [this, func] {
        QTC_ASSERT(currentState().hasTopLevel(), return);
        (gitClient().*func)(currentState().topLevel());
    };
    // Set the member func as data and connect to GitClient method
    return createRepositoryAction(ac, text, id, context, addToLocator, cb, keys);
}

GitPluginPrivate::GitPluginPrivate()
    : VersionControlBase(Context(Constants::GIT_CONTEXT))
{
    dd = this;

    Utils::globalMacroExpander()->registerPrefix(
        "Git:Config",
        "user.name",
        Tr::tr("Access git config variables."),
        [this](const QString &value) {
            return gitClient().readConfigValue(currentState().topLevel(), value);
        },
        true);
    setTopicRefresher([](const FilePath &repository) {
        return gitClient().synchronousTopicForExpansion(repository);
    });
    setAsyncTopicRefresher([this](const FilePath &repository, quint64 generation, TopicRefresh refresh) {
        const QPointer<GitPluginPrivate> guard(this);
        const auto onDone = [guard, repository, generation](const GitClient::TopicResult &result) {
            if (!guard)
                return;
            if (result.changedDuringResolution)
                guard->invalidateTopic(repository);
            const bool accepted = guard->refreshTopic(repository, generation, result.topic,
                                                       result.watchedPaths);
            if (!guard || !result.topic || !accepted)
                return;
            if (guard->currentState().topLevel() == repository)
                guard->applyCommandInProgress(result.command);
            if (!result.metadataChanged)
                return;
            QMetaObject::invokeMethod(guard.data(), [guard, repository] {
                if (guard)
                    guard->updateBranches(repository);
            }, Qt::QueuedConnection);
        };
        gitClient().asynchronousTopic(repository, onDone, refresh);
    });

    m_fileActions.reserve(10);
    m_projectActions.reserve(10);
    m_repositoryActions.reserve(50);

    Context context(Constants::GIT_CONTEXT);

    const QString prefix = "git";
    m_commandLocator = new CommandLocator("Git", prefix, prefix, this);
    m_commandLocator->setDescription(Tr::tr("Triggers a Git version control operation."));

    //register actions
    ActionContainer *toolsContainer = ActionManager::actionContainer(Core::Constants::M_TOOLS);

    ActionContainer *gitContainer = ActionManager::createMenu("Git");
    gitContainer->menu()->setTitle(Tr::tr("&Git"));
    toolsContainer->addMenu(gitContainer);
    m_menuAction = gitContainer->menu()->menuAction();


    /*  "Current File" menu */
    ActionContainer *currentFileMenu = ActionManager::createMenu("Git.CurrentFileMenu");
    currentFileMenu->menu()->setTitle(Tr::tr("Current &File"));
    gitContainer->addMenu(currentFileMenu);

    createFileAction(currentFileMenu,
                     //: Avoid translating "Diff"
                     Tr::tr("Diff Current File"),
                     //: Avoid translating "Diff"
                     Tr::tr("Diff of \"%1\""),
                     "Git.Diff", context, true,
                     std::bind(&GitPluginPrivate::diffUnstagedCurrentFile, this),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+D") : Tr::tr("Alt+G,Alt+D")));

    createFileAction(currentFileMenu,
                     //: Avoid translating "Diff"
                     Tr::tr("Diff Staged Current File Changes"),
                     //: Avoid translating "Diff"
                     Tr::tr("Diff Staged Changes in \"%1\""),
                     "Git.DiffStaged", context, true,
                     std::bind(&GitPluginPrivate::diffStagedCurrentFile, this));

    m_openMergeEditorAction = createFileAction(
        currentFileMenu, Tr::tr("Open Current File in Merge Editor"),
        Tr::tr("Open \"%1\" in Merge Editor"), "Git.OpenMergeEditor", context, true, [this] {
            const VcsBasePluginState state = currentState();
            if (state.hasFile())
                gitClient().openMergeEditor(state.currentFileTopLevel(), state.relativeCurrentFile());
        });

    createFileAction(currentFileMenu,
                     //: Avoid translating "Log"
                     Tr::tr("Log Current File"),
                     //: Avoid translating "Log"
                     Tr::tr("Log of \"%1\""),
                     "Git.Log", context, true, std::bind(&GitPluginPrivate::logFile, this),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+L") : Tr::tr("Alt+G,Alt+L")));

    createFileAction(currentFileMenu,
                     //: Avoid translating "Log"
                     Tr::tr("Log Current Selection"),
                     //: Avoid translating "Log"
                     Tr::tr("Log of \"%1\" Selection"),
                     "Git.LogSelection", context, true, std::bind(&GitPluginPrivate::logSelection, this),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+S") : Tr::tr("Alt+G,Alt+S")));

    createFileAction(currentFileMenu,
                     //: Avoid translating "Blame"
                     Tr::tr("Blame Current File"),
                     //: Avoid translating "Blame"
                     Tr::tr("Blame for \"%1\""),
                     "Git.Blame", context, true, std::bind(&GitPluginPrivate::blameFile, this),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+B") : Tr::tr("Alt+G,Alt+B")));

    QAction *blameGutterAction = createFileAction(
        currentFileMenu, Tr::tr("Toggle Blame Gutter"), Tr::tr("Toggle Blame Gutter for \"%1\""),
        "Git.BlameGutter", context, true,
        [this] {
            toggleBlameGutter(TextEditorWidget::currentTextEditorWidget(),
                              currentState().currentFileTopLevel());
        },
        QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+Shift+B")
                                     : Tr::tr("Alt+G,Alt+Shift+B")));
    blameGutterAction->setIcon(Utils::Icons::CLOCK_TOOLBAR.icon());
    blameGutterAction->setCheckable(true);
    const auto updateBlameGutterButton = [
        blameGutterAction, editor = std::make_shared<QPointer<TextEditorWidget>>()] {
        const Key id = "Git.BlameGutter";
        auto *widget = TextEditorWidget::currentTextEditorWidget();
        TextEditorWidget *next = widget && !qobject_cast<VcsBaseEditorWidget *>(widget)
                                         && blameGutterAction->isEnabled() ? widget : nullptr;
        blameGutterAction->setChecked(next && next->hasAnnotationGutter());
        if (*editor == next)
            return;
        if (*editor)
            (*editor)->removeExtraToolBarItem(id);
        *editor = next;
        if (next) {
            next->insertExtraToolBarAction(TextEditorWidget::Right, id, Tr::tr("Blame Gutter"),
                                           blameGutterAction);
        }
    };
    connect(blameGutterAction, &QAction::changed, this, updateBlameGutterButton);
    connect(EditorManager::instance(), &EditorManager::currentEditorChanged, this,
            [this, updateBlameGutterButton, connection = QMetaObject::Connection()]() mutable {
        disconnect(connection);
        if (auto *widget = TextEditorWidget::currentTextEditorWidget()) {
            connection = connect(widget, &TextEditorWidget::annotationGutterVisibilityChanged,
                                 this, updateBlameGutterButton);
        }
        updateBlameGutterButton();
    });

    createFileAction(currentFileMenu,
                    //: Avoid translating "Blame"
                     Tr::tr("Instant Blame Current Line"),
                     //: Avoid translating "Blame"
                     Tr::tr("Instant Blame for \"%1\""),
                     "Git.InstantBlame", context, true, std::bind(&GitPluginPrivate::instantBlameOnce, this),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+I") : Tr::tr("Alt+G,Alt+I")));

    currentFileMenu->addSeparator(context);

    createFileAction(currentFileMenu, Tr::tr("Stage File for Commit"), Tr::tr("Stage \"%1\" for Commit"),
                     "Git.Stage", context, true, std::bind(&GitPluginPrivate::stageCurrentFile, this),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+A") : Tr::tr("Alt+G,Alt+A")));

    createFileAction(currentFileMenu, Tr::tr("Unstage File from Commit"), Tr::tr("Unstage \"%1\" from Commit"),
                     "Git.Unstage", context, true, std::bind(&GitPluginPrivate::unstageCurrentFile, this));

    createFileAction(currentFileMenu, Tr::tr("Undo Unstaged Changes"), Tr::tr("Undo Unstaged Changes for \"%1\""),
                     "Git.UndoUnstaged", context,
                     true, std::bind(&GitPluginPrivate::undoFileChanges, this, false));

    createFileAction(currentFileMenu, Tr::tr("Undo All Changes"), Tr::tr("Undo All Changes for \"%1\""),
                     "Git.Undo", context,
                     true, std::bind(&GitPluginPrivate::undoFileChanges, this, true),
                     QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+U") : Tr::tr("Alt+G,Alt+U")));

    currentFileMenu->addSeparator(context);

    createFileAction(currentFileMenu, Tr::tr("Delete..."), Tr::tr("Delete \"%1\"..."),
                     "Git.Delete", context,
                     true, std::bind(&GitPluginPrivate::promptToDeleteCurrentFile, this));

    /*  "Current Project Directory" menu */
    ActionContainer *currentProjectDirectoryMenu = ActionManager::createMenu("Git.CurrentProjectDirectoryMenu");
    currentProjectDirectoryMenu->menu()->setTitle(Tr::tr("Current &Project Directory"));
    gitContainer->addMenu(currentProjectDirectoryMenu);

    createProjectAction(currentProjectDirectoryMenu,
                        //: Avoid translating "Diff"
                        Tr::tr("Diff Project Directory"),
                        //: Avoid translating "Diff"
                        Tr::tr("Diff Directory of Project \"%1\""),
                        "Git.DiffProjectDirectory", context, true,
                        &GitPluginPrivate::diffUnstagedProjectDirectory);

    createProjectAction(currentProjectDirectoryMenu,
                        //: Avoid translating "Diff"
                        Tr::tr("Diff Staged Project Directory Changes"),
                        //: Avoid translating "Diff"
                        Tr::tr("Diff Staged Directory of Project \"%1\" Changes"),
                        "Git.DiffStagedProjectDirectory", context, true,
                        &GitPluginPrivate::diffStagedProjectDirectory);

    createProjectAction(currentProjectDirectoryMenu,
                        //: Avoid translating "Log"
                        Tr::tr("Log Project Directory"),
                        //: Avoid translating "Log"
                        Tr::tr("Log Directory of Project \"%1\""),
                        "Git.LogProjectDirectory", context, true,
                        &GitPluginPrivate::logProjectDirectory);

    createProjectAction(
        currentProjectDirectoryMenu,
        //: Avoid translating "Clean"
        Tr::tr("Clean Project Directory..."),
        //: Avoid translating "Clean"
        Tr::tr("Clean Directory of Project \"%1\"..."),
        "Git.CleanProjectDirectory",
        context,
        true,
        &GitPluginPrivate::cleanProjectDirectory);

    /*  "Local Repository" menu */
    ActionContainer *localRepositoryMenu = ActionManager::createMenu("Git.LocalRepositoryMenu");
    localRepositoryMenu->menu()->setTitle(Tr::tr("&Local Repository"));
    gitContainer->addMenu(localRepositoryMenu);

    createRepositoryAction(localRepositoryMenu, "Diff", "Git.DiffRepository",
                           context, true, &GitClient::diffUnstagedRepository,
                           QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+Shift+D") : Tr::tr("Alt+G,Alt+Shift+D")));

    createRepositoryAction(localRepositoryMenu, "Diff Staged", "Git.DiffStagedRepository",
                           context, true, &GitClient::diffStagedRepository);

    createRepositoryAction(localRepositoryMenu, "Log", "Git.LogRepository",
                           context, true, std::bind(&GitPluginPrivate::logRepository, this),
                           QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+K") : Tr::tr("Alt+G,Alt+K")));

    createRepositoryAction(localRepositoryMenu, "Reflog", "Git.ReflogRepository",
                           context, true, std::bind(&GitPluginPrivate::reflogRepository, this));

    createRepositoryAction(localRepositoryMenu, "Clean...", "Git.CleanRepository",
                           context, true, [this] { cleanRepository(); });

    createRepositoryAction(localRepositoryMenu, "Status", "Git.StatusRepository",
                           context, true, &GitClient::status);

    createRepositoryAction(localRepositoryMenu,
                           //: Avoid translating "Status"
                           Tr::tr("Status (Include All Untracked)"),
                           "Git.FullStatusRepository",
                           context, true, &GitClient::fullStatus);

    // --------------
    localRepositoryMenu->addSeparator(context);

    createRepositoryAction(localRepositoryMenu, "Commit...", "Git.Commit",
                           context, true, std::bind(&GitPluginPrivate::startCommit, this, SimpleCommit),
                           QKeySequence(useMacShortcuts ? Tr::tr("Meta+G,Meta+C") : Tr::tr("Alt+G,Alt+C")));

    createRepositoryAction(localRepositoryMenu,
                           //: Avoid translating "Commit"
                           Tr::tr("Amend Last Commit..."),
                           "Git.AmendCommit",
                           context, true, std::bind(&GitPluginPrivate::startCommit, this, AmendCommit));

    m_fixupCommitAction
            = createRepositoryAction(localRepositoryMenu,
                                     //: Avoid translating "Commit"
                                     Tr::tr("Fixup Previous Commit..."),
                                     "Git.FixupCommit", context, true,
                                     std::bind(&GitPluginPrivate::startCommit, this, FixupCommit));

    // --------------
    localRepositoryMenu->addSeparator(context);

    createRepositoryAction(localRepositoryMenu, "Reset...", "Git.Reset",
                           context, true, std::bind(&GitPluginPrivate::resetRepository, this));

    createRepositoryAction(localRepositoryMenu, Tr::tr("Recover Deleted Files"), "Git.RecoverDeleted",
                           context, true, std::bind(&GitPluginPrivate::recoverDeletedFiles, this));

    m_interactiveRebaseAction
            = createRepositoryAction(localRepositoryMenu,
                                     //: Avoid translating "Rebase"
                                     Tr::tr("Interactive Rebase..."),
                                     "Git.InteractiveRebase",
                                     context, true, std::bind(&GitPluginPrivate::startRebase, this));

    m_submoduleUpdateAction
            = createRepositoryAction(localRepositoryMenu,
                                     Tr::tr("Update Submodules"), "Git.SubmoduleUpdate",
                                     context, true, std::bind(&GitPluginPrivate::updateSubmodules, this));

    auto createAction = [this, localRepositoryMenu, context](const QString &text, Id id,
                            const std::function<void(const FilePath &)> &callback) {
        auto actionHandler = [this, callback] {
            if (!DocumentManager::saveAllModifiedDocuments())
                return;
            const VcsBasePluginState state = currentState();
            QTC_ASSERT(state.hasTopLevel(), return);

            callback(state.topLevel());

            updateContinueAndAbortCommands();
        };
        return createRepositoryAction(localRepositoryMenu, text, id, context, true, actionHandler);
    };

    //: Avoid translating "Merge"
    m_abortMergeAction = createAction(Tr::tr("Abort Merge"), "Git.MergeAbort",
        std::bind(&GitClient::synchronousMerge, &gitClient(), _1, QString("--abort"), true));

    //: Avoid translating "Rebase"
    m_abortRebaseAction = createAction(Tr::tr("Abort Rebase"), "Git.RebaseAbort",
        std::bind(&GitClient::rebase, &gitClient(), _1, QString("--abort")));

    //: Avoid translating "Rebase"
    m_continueRebaseAction = createAction(Tr::tr("Continue Rebase"), "Git.RebaseContinue",
        std::bind(&GitClient::rebase, &gitClient(), _1, QString("--continue")));

    //: Avoid translating "Rebase"
    m_skipRebaseAction = createAction(Tr::tr("Skip Rebase"), "Git.RebaseSkip",
        std::bind(&GitClient::rebase, &gitClient(), _1, QString("--skip")));

    //: Avoid translating "Cherry Pick"
    m_abortCherryPickAction = createAction(Tr::tr("Abort Cherry Pick"), "Git.CherryPickAbort",
        std::bind(&GitClient::synchronousCherryPick, &gitClient(), _1, QStringList("--abort")));

    //: Avoid translating "Cherry Pick"
    m_continueCherryPickAction = createAction(Tr::tr("Continue Cherry Pick"), "Git.CherryPickContinue",
        std::bind(&GitClient::cherryPick, &gitClient(), _1, QString("--continue")));

    //: Avoid translating "Revert"
    m_abortRevertAction = createAction(Tr::tr("Abort Revert"), "Git.RevertAbort",
        std::bind(&GitClient::synchronousRevert, &gitClient(), _1, QString("--abort")));

    //: Avoid translating "Revert"
    m_continueRevertAction = createAction(Tr::tr("Continue Revert"), "Git.RevertContinue",
        std::bind(&GitClient::revert, &gitClient(), _1, QString("--continue")));

    // --------------
    localRepositoryMenu->addSeparator(context);

    createRepositoryAction(localRepositoryMenu, Tr::tr("Branches..."), "Git.BranchList",
                           context, true, std::bind(&GitPluginPrivate::branchList, this));

    // --------------
    localRepositoryMenu->addSeparator(context);

    // "Patch" menu
    ActionContainer *patchMenu = ActionManager::createMenu("Git.PatchMenu");
    patchMenu->menu()->setTitle(Tr::tr("&Patch"));
    localRepositoryMenu->addMenu(patchMenu);

    createRepositoryAction(patchMenu, Tr::tr("Create from Commits..."),
                           "Git.CreatePatch", context, true,
                           std::bind(&GitPluginPrivate::createPatchesFromCommits, this));

    // Apply current file as patch is handled specially.
    m_applyCurrentFilePatchAction
            = createParameterAction(patchMenu,
                                    Tr::tr("Apply from Editor"), Tr::tr("Apply \"%1\""),
                                    "Git.ApplyCurrentFilePatch",
                                    context, true, std::bind(&GitPluginPrivate::applyCurrentFilePatch, this));

    createRepositoryAction(patchMenu, Tr::tr("Apply from Clipboard"), "Git.ApplyClipboardPatch",
                           context, true, std::bind(&GitPluginPrivate::applyClipboardPatch, this));

    createRepositoryAction(patchMenu, Tr::tr("Apply from File..."), "Git.ApplyPatch",
                           context, true, std::bind(&GitPluginPrivate::promptApplyPatch, this));

    // "Stash" menu
    ActionContainer *stashMenu = ActionManager::createMenu("Git.StashMenu");
    stashMenu->menu()->setTitle(Tr::tr("&Stash"));
    localRepositoryMenu->addMenu(stashMenu);

    createRepositoryAction(stashMenu, "Stashes...", "Git.StashList",
                           context, false, std::bind(&GitPluginPrivate::stashList, this));

    stashMenu->addSeparator(context);

    QAction *action = createRepositoryAction(stashMenu, "Stash", "Git.Stash",
                                             context, true, std::bind(&GitPluginPrivate::stash, this, false));
    action->setToolTip(Tr::tr("Saves the current state of your work and resets the repository."));

    //: Avoid translating "Stash"
    action = createRepositoryAction(stashMenu, Tr::tr("Stash Unstaged Files"),
                                    "Git.StashUnstaged",
                                    context, true, std::bind(&GitPluginPrivate::stashUnstaged, this));
    action->setToolTip(Tr::tr("Saves the current state of your unstaged files and resets the repository "
                          "to its staged state."));

    action = createRepositoryAction(stashMenu, Tr::tr("Take Snapshot..."), "Git.StashSnapshot",
                                    context, true, std::bind(&GitPluginPrivate::stashSnapshot, this));
    action->setToolTip(Tr::tr("Saves the current state of your work."));

    stashMenu->addSeparator(context);

    //: Avoid translating "Stash"
    action = createRepositoryAction(stashMenu, Tr::tr("Stash Pop"), "Git.StashPop",
                                    context, true, std::bind(&GitPluginPrivate::stashPop, this));
    action->setToolTip(Tr::tr("Restores changes saved to the stash list using \"Stash\"."));


    /* \"Local Repository" menu */

    // --------------

    /*  "Remote Repository" menu */
    ActionContainer *remoteRepositoryMenu = ActionManager::createMenu("Git.RemoteRepositoryMenu");
    remoteRepositoryMenu->menu()->setTitle(Tr::tr("&Remote Repository"));
    gitContainer->addMenu(remoteRepositoryMenu);

    createRepositoryAction(remoteRepositoryMenu, "Fetch", "Git.Fetch",
                           context, true, std::bind(&GitPluginPrivate::fetch, this));

    createRepositoryAction(remoteRepositoryMenu, "Pull", "Git.Pull",
                           context, true, std::bind(&GitPluginPrivate::pull, this));

    createRepositoryAction(remoteRepositoryMenu, "Push", "Git.Push",
                           context, true, std::bind(&GitPluginPrivate::push, this));

    // --------------
    remoteRepositoryMenu->addSeparator(context);

    // "Subversion" menu
    ActionContainer *subversionMenu = ActionManager::createMenu("Git.Subversion");
    subversionMenu->menu()->setTitle(Tr::tr("&Subversion"));
    remoteRepositoryMenu->addMenu(subversionMenu);

    createRepositoryAction(subversionMenu, "Log", "Git.Subversion.Log",
                           context, false, &GitClient::subversionLog);

    createRepositoryAction(subversionMenu, "Fetch", "Git.Subversion.Fetch",
                           context, false, &GitClient::subversionFetch);

    createRepositoryAction(subversionMenu, Tr::tr("DCommit"), "Git.Subversion.DCommit",
                           context, false, &GitClient::subversionDeltaCommit);

    // --------------
    remoteRepositoryMenu->addSeparator(context);

    createRepositoryAction(remoteRepositoryMenu, Tr::tr("Manage Remotes..."), "Git.RemoteList",
                           context, false, std::bind(&GitPluginPrivate::manageRemotes, this));

    /* \"Remote Repository" menu */

    // --------------

    /*  Actions only in locator */
    createChangeRelatedRepositoryAction("Show...", "Git.Show", context);
    createChangeRelatedRepositoryAction("Revert...", "Git.Revert", context);
    createChangeRelatedRepositoryAction("Cherry Pick...", "Git.CherryPick", context);
    createChangeRelatedRepositoryAction("Checkout...", "Git.Checkout", context);
    createChangeRelatedRepositoryAction(Tr::tr("Archive..."), "Git.Archive", context);

    createRepositoryAction(nullptr, "Rebase...", "Git.Rebase", context, true,
                           std::bind(&GitPluginPrivate::branchList, this));
    createRepositoryAction(nullptr, "Merge...", "Git.Merge", context, true,
                           std::bind(&GitPluginPrivate::branchList, this));
    /*  \Actions only in locator */

    // --------------

    /*  "Git Tools" menu */
    ActionContainer *gitToolsMenu = ActionManager::createMenu("Git.GitToolsMenu");
    gitToolsMenu->menu()->setTitle(Tr::tr("Git &Tools"));
    gitContainer->addMenu(gitToolsMenu);

    createRepositoryAction(gitToolsMenu, Tr::tr("Gitk"), "Git.LaunchGitK",
                           context, true, &GitClient::launchGitK);

    createFileAction(gitToolsMenu, Tr::tr("Gitk Current File"), Tr::tr("Gitk of \"%1\""),
                     "Git.GitkFile", context, true, std::bind(&GitPluginPrivate::gitkForCurrentFile, this));

    createFileAction(gitToolsMenu, Tr::tr("Gitk for folder of Current File"), Tr::tr("Gitk for folder of \"%1\""),
                     "Git.GitkFolder", context, true, std::bind(&GitPluginPrivate::gitkForCurrentFolder, this));

    // --------------
    gitToolsMenu->addSeparator(context);

    createRepositoryAction(gitToolsMenu, Tr::tr("Git Gui"), "Git.GitGui",
                           context, true, std::bind(&GitPluginPrivate::gitGui, this));

    // --------------
    gitToolsMenu->addSeparator(context);

    m_repositoryBrowserAction
            = createRepositoryAction(gitToolsMenu,
                                     Tr::tr("Repository Browser"), "Git.LaunchRepositoryBrowser",
                                     context, true, &GitClient::launchRepositoryBrowser);

    m_mergeToolAction
            = createRepositoryAction(gitToolsMenu, Tr::tr("Merge Tool"), "Git.MergeTool",
                                     context, true, std::bind(&GitPluginPrivate::startMergeTool, this));

    // --------------
    if (HostOsInfo::isWindowsHost()) {
        gitToolsMenu->addSeparator(context);

        createRepositoryAction(gitToolsMenu, Tr::tr("Git Bash"), "Git.GitBash",
                               context, true, std::bind(&GitPluginPrivate::gitBash, this));
    }

    /* \"Git Tools" menu */

    // --------------
    gitContainer->addSeparator(context);

    QAction *actionsOnCommitsAction = new QAction(Tr::tr("Actions on Commits..."), this);
    Command *actionsOnCommitsCommand = ActionManager::registerAction(
                actionsOnCommitsAction, "Git.ChangeActions");
    connect(actionsOnCommitsAction, &QAction::triggered, this,
            [this] { startChangeRelatedAction("Git.ChangeActions"); });
    gitContainer->addAction(actionsOnCommitsCommand);

    QAction *createRepositoryAction = new QAction(Tr::tr("Create Repository..."), this);
    Command *createRepositoryCommand = ActionManager::registerAction(
                createRepositoryAction, "Git.CreateRepository");
    connect(createRepositoryAction, &QAction::triggered, this, [this] { initRepository(); });
    gitContainer->addAction(createRepositoryCommand);

    connect(VcsManager::instance(), &VcsManager::repositoryChanged,
            this, &GitPluginPrivate::updateContinueAndAbortCommands);
    connect(VcsManager::instance(), &VcsManager::repositoryChanged,
            this, &GitPluginPrivate::updateBranches, Qt::QueuedConnection);
    connect(VcsManager::instance(), &VcsManager::repositoryChanged,
            this, [this](const FilePath &repository) {
        FilePath topLevel;
        if (VcsManager::findVersionControlForDirectory(repository, &topLevel) != this)
            return;
        invalidateTopic(topLevel);
        requestTopic(topLevel);
    });

    /* "Gerrit" */
    m_gerritPlugin.addToMenu(remoteRepositoryMenu);
    m_gerritPlugin.updateActions(currentState());
    m_gerritPlugin.addToLocator(m_commandLocator);

    connect(&settings(), &AspectContainer::applied, this, &GitPluginPrivate::onApplySettings);

    m_instantBlame.setup();

    setupVcsSubmitEditor(
        this,
        {
            Git::Constants::SUBMIT_MIMETYPE,
            Git::Constants::GITSUBMITEDITOR_ID,
            Tr::tr("Git Submit Editor"),
            VcsBaseSubmitEditorParameters::DiffRows,
            [] { return new GitSubmitEditor; },
        });
}

void GitPluginPrivate::diffCurrentFile(GitClient::DiffMode diffMode)
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    if (diffMode == GitClient::Unstaged)
        gitClient().inlineDiffFile(state.currentFileTopLevel(), state.relativeCurrentFile());
    else
        gitClient().inlineDiffStagedFile(state.currentFileTopLevel(),
                                         state.relativeCurrentFile());
}

void GitPluginPrivate::diffProjectDirectory(GitClient::DiffMode diffMode)
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasProject(), return);
    const QString relativeProject = state.relativeCurrentProject();
    if (relativeProject.isEmpty())
        gitClient().diffRepository(state.currentProjectTopLevel(), {}, {}, diffMode);
    else
        gitClient().diffProject(state.currentProjectTopLevel(), relativeProject, diffMode);
}

void GitPluginPrivate::logFile()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    gitClient().log(state.currentFileTopLevel(), state.relativeCurrentFile(), true);
}

/**
 * Returns the current editors selected lines as string list suitable for git.
 *
 * The returned list has maximum one element in the following format: {"-L 1,2"}.
 * An empty list is returned when no editor is open or @a allowSingleLine is false
 * and there is no selection.
 *
 * @internal
 */
QStringList GitPluginPrivate::lineRange(int &firstLine, bool allowSingleLine) const
{
    auto buildLineRange = [](int firstLine, int lastLine = -1) {
        int stop = (lastLine == -1) ? firstLine : lastLine;
        return QStringList{"-L " + QString::number(firstLine) + ',' + QString::number(stop)};
    };

    if (BaseTextEditor *textEditor = BaseTextEditor::currentTextEditor()) {
        QTextCursor cursor = textEditor->textCursor();
        if (cursor.hasSelection()) {
            int selectionStart = cursor.selectionStart();
            int selectionEnd = cursor.selectionEnd();
            cursor.setPosition(selectionStart);
            const int startBlock = cursor.blockNumber();
            cursor.setPosition(selectionEnd);
            int endBlock = cursor.blockNumber();
            if (startBlock != endBlock || allowSingleLine) {
                firstLine = startBlock + 1;
                if (cursor.atBlockStart())
                    --endBlock;
                if (auto widget = qobject_cast<VcsBaseEditorWidget *>(textEditor->widget())) {
                    const int previousFirstLine = widget->firstLineNumber();
                    if (previousFirstLine > 0)
                        firstLine = previousFirstLine;
                }
                return buildLineRange(firstLine, firstLine + endBlock - startBlock);
            } else if (startBlock == endBlock) {
                QTextCursor lineCursor = textEditor->textCursor();
                lineCursor.movePosition(QTextCursor::StartOfLine);
                const bool startsAtLineStart = (lineCursor.position() == selectionStart);
                lineCursor.movePosition(QTextCursor::EndOfLine);
                const bool endsAtLineEnd = (lineCursor.position() == selectionEnd);
                if (startsAtLineStart && endsAtLineEnd)
                    return buildLineRange(lineCursor.blockNumber() + 1);
            }
        } else if (allowSingleLine) {
            return buildLineRange(cursor.blockNumber() + 1);
        }
    }
    return {};
}

void GitPluginPrivate::logSelection()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);

    int firstLine = -1;
    QStringList lines = lineRange(firstLine, true);
    if (lines.isEmpty())
        return;

    lines.first().append(":" + state.relativeCurrentFile());
    lines.append("--no-patch");

    qCDebug(log) << "logSelection" << lines;
    gitClient().log(state.currentFileTopLevel(), state.relativeCurrentFile(), true, lines);
}

void GitPluginPrivate::blameFile()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    const int lineNumber = VcsBaseEditor::lineNumberOfCurrentEditor(state.currentFile());
    int firstLine = -1;
    const QStringList extraOptions = lineRange(firstLine);
    const FilePath fileName = state.currentFile().canonicalPath();
    FilePath topLevel;
    VcsManager::findVersionControlForDirectory(fileName.parentDir(), &topLevel);
    const QString filePath = fileName.relativeChildPath(topLevel).path();

    qCDebug(log) << "blameFile" << topLevel << filePath << lineNumber << extraOptions << firstLine;
    gitClient().annotate(topLevel,
                         filePath,
                         lineNumber,
                         {},
                         extraOptions,
                         firstLine);
}

void GitPluginPrivate::logProjectDirectory()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasProject(), return);
    gitClient().log(state.currentProjectTopLevel(), state.relativeCurrentProject());
}

void GitPluginPrivate::logRepository()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().log(state.topLevel());
}

void GitPluginPrivate::reflogRepository()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().reflog(state.topLevel());
}

void GitPluginPrivate::undoFileChanges(bool revertStaging)
{
    if (IDocument *document = EditorManager::currentDocument()) {
        if (!DocumentManager::saveModifiedDocumentSilently(document))
            return;
    }
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    FileChangeBlocker fcb(state.currentFile());
    gitClient().revertFiles({state.currentFile()}, revertStaging);
}

class ResetItemDelegate : public LogItemDelegate
{
public:
    ResetItemDelegate(LogChangeWidget *widget) : LogItemDelegate(widget) {}
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override
    {
        if (index.row() < currentRow())
            option->font.setStrikeOut(true);
        LogItemDelegate::initStyleOption(option, index);
    }
};

class RebaseItemDelegate : public IconItemDelegate
{
public:
    RebaseItemDelegate(LogChangeWidget *widget)
        : IconItemDelegate(widget, Icons::UNDO)
    {
    }

protected:
    bool hasIcon(int row) const override
    {
        return row <= currentRow();
    }
};

class PatchItemDelegate : public IconItemDelegate
{
public:
    PatchItemDelegate(LogChangeWidget *widget)
        : IconItemDelegate(widget, Icons::PLUS)
    {
    }

protected:
    bool hasIcon(int row) const override
    {
        return isRowSelected(row);
    }
};

void GitPluginPrivate::resetRepository()
{
    if (!DocumentManager::saveAllModifiedDocuments())
        return;
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    FilePath topLevel = state.topLevel();

    LogChangeDialog dialog(LogChangeDialog::Reset, ICore::dialogParent());
    ResetItemDelegate delegate(dialog.widget());
    dialog.setWindowTitle(Tr::tr("Undo Changes to %1").arg(topLevel.toUserOutput()));
    if (dialog.runDialog(topLevel, {}, LogChangeWidget::IncludeRemotes))
        gitClient().reset(topLevel, dialog.resetFlag(), dialog.commit());
}

void GitPluginPrivate::recoverDeletedFiles()
{
    if (!DocumentManager::saveAllModifiedDocuments())
        return;
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().recoverDeletedFiles(state.topLevel());
}

void GitPluginPrivate::startRebase()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    const FilePath topLevel = state.topLevel();

    startRebaseFromCommit(topLevel, {});
}

bool GitPluginPrivate::canRebase(const FilePath &workingDirectory)
{
    if (!DocumentManager::saveAllModifiedDocuments())
        return false;
    if (workingDirectory.isEmpty() || !gitClient().canRebase(workingDirectory))
        return false;
    return true;
}

void GitPluginPrivate::startRebaseFromCommit(const FilePath &workingDirectory,
                                             QString commit, bool fixup)
{
    if (!canRebase(workingDirectory))
        return;

    if (commit.isEmpty()) {
        LogChangeDialog dialog(LogChangeDialog::Select, ICore::dialogParent());
        RebaseItemDelegate delegate(dialog.widget());
        dialog.setWindowTitle(Tr::tr("Interactive Rebase"));
        if (!dialog.runDialog(workingDirectory))
            return;
        commit = dialog.commit();
    }

    if (gitClient().beginStashScope(workingDirectory, "Rebase-i"))
        gitClient().interactiveRebase(workingDirectory, commit, fixup);
}

void GitPluginPrivate::editCommitMessage(const FilePath &workingDirectory, const QString &commit)
{
    if (!canRebase(workingDirectory))
        return;

    const QStringList arguments = {"commit", "--squash=" + commit, "--no-edit", "-m", "", "--allow-empty", "--no-verify"};
    const CommandResult result = gitClient().vcsSynchronousExec(workingDirectory, arguments);
    if (result.result() != ProcessResult::FinishedWithSuccess) {
        VcsOutputWindow::appendError(
            workingDirectory, Tr::tr("Cannot create reword commit for %1.").arg(commit) + "\n");
        return;
    }

    startRebaseFromCommit(workingDirectory, commit, true);
}

void GitPluginPrivate::startChangeRelatedAction(const Id &id)
{
    const VcsBasePluginState state = currentState();

    ChangeSelectionDialog dialog(state.hasTopLevel() ? state.topLevel() : PathChooser::homePath(),
                                 id, ICore::dialogParent());

    int result = dialog.exec();

    if (result == QDialog::Rejected)
        return;

    const FilePath workingDirectory = dialog.workingDirectory();
    const QString change = dialog.change();

    if (workingDirectory.isEmpty() || change.isEmpty())
        return;

    if (dialog.command() == Show) {
        const int colon = change.indexOf(':');
        if (colon > 0) {
            const FilePath path = workingDirectory.resolvePath(change.mid(colon + 1));
            gitClient().openShowEditor(workingDirectory, change.left(colon), path);
        } else {
            gitClient().show(workingDirectory, change);
        }
        return;
    }

    if (dialog.command() == Archive) {
        gitClient().archive(workingDirectory, change);
        return;
    }

    if (!DocumentManager::saveAllModifiedDocuments())
        return;

    switch (dialog.command()) {
    case CherryPick:
        gitClient().synchronousCherryPick(workingDirectory, {change});
        break;
    case Revert:
        gitClient().synchronousRevert(workingDirectory, change);
        break;
    case Checkout:
        gitClient().checkout(workingDirectory, change);
        break;
    default:
        return;
    }
}

void GitPluginPrivate::stageCurrentFile()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    gitClient().addFile(state.currentFileTopLevel(), state.relativeCurrentFile());
}

void GitPluginPrivate::unstageCurrentFile()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    gitClient().reset(state.currentFileTopLevel(), {state.relativeCurrentFile()});
}

void GitPluginPrivate::gitkForCurrentFile()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    gitClient().launchGitK(state.currentFileTopLevel(), state.relativeCurrentFile());
}

void GitPluginPrivate::gitkForCurrentFolder()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasFile(), return);
    gitClient().launchGitK(state.currentFileDirectory(), ".");
}

void GitPluginPrivate::gitGui()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().launchGitGui(state.topLevel());
}

void GitPluginPrivate::gitBash()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().launchGitBash(state.topLevel());
}

void GitPluginPrivate::startCommit(CommitType commitType)
{
    if (!promptBeforeCommit())
        return;

    if (raiseSubmitEditor())
        return;
    if (isCommitEditorOpen()) {
        VcsOutputWindow::appendWarning({}, Tr::tr("Another submit is currently being executed."));
        return;
    }

    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);

    const Result<CommitData> res = gitClient().getCommitData(commitType, state.topLevel());
    if (!res) {
        VcsOutputWindow::appendError(state.topLevel(), res.error());
        return;
    }
    CommitData data = *res;
    if (commitType == AmendCommit)
        gitClient().populateCommittedFiles(data);

    // Store repository for diff and the original list of
    // files to be able to unstage files the user unchecks
    m_submitRepository = data.panelInfo.repository;

    // Start new temp file with message template
    TempFileSaver saver(
        data.panelInfo.repository.tmpDir().value_or(data.panelInfo.repository.withNewPath(""))
        / "commit-msg.XXXXXX");
    // Keep the file alive, else it removes self and forgets its name
    saver.setAutoRemove(false);
    saver.write(data.commitTemplate.toLocal8Bit());
    if (const Result<> res = saver.finalize(); !res) {
        VcsOutputWindow::appendError(m_submitRepository, res.error());
        return;
    }
    m_commitMessageFileName = saver.filePath();
    openSubmitEditor(m_commitMessageFileName, data);
}

void GitPluginPrivate::instantBlameOnce()
{
    m_instantBlame.once();
}

IEditor *GitPluginPrivate::openSubmitEditor(const FilePath &fileName, const CommitData &cd)
{
    IEditor *editor = EditorManager::openEditor(fileName, Constants::GITSUBMITEDITOR_ID);
    auto submitEditor = qobject_cast<GitSubmitEditor*>(editor);
    QTC_ASSERT(submitEditor, return nullptr);
    setSubmitEditor(submitEditor);
    submitEditor->setCommitData(cd);
    submitEditor->setCheckScriptWorkingDirectory(m_submitRepository);
    QString title;
    switch (cd.commitType) {
    case AmendCommit:
        title = Tr::tr("Amend %1").arg(cd.amendHash.left(12));
        break;
    case FixupCommit:
        title = Tr::tr("Git Fixup Commit");
        break;
    default:
        title = Tr::tr("Git Commit");
    }
    IDocument *document = submitEditor->document();
    document->setPreferredDisplayName(title);
    VcsBase::setSource(document, m_submitRepository);
    return editor;
}

bool GitPluginPrivate::activateCommit()
{
    if (!isCommitEditorOpen())
        return true;
    auto editor = qobject_cast<GitSubmitEditor *>(submitEditor());
    QTC_ASSERT(editor, return true);
    IDocument *editorDocument = editor->document();
    QTC_ASSERT(editorDocument, return true);
    // Submit editor closing. Make it write out the commit message
    // and retrieve files

    // Paranoia!
    if (!editorDocument->filePath().isSameFile(m_commitMessageFileName))
        return true;

    auto model = qobject_cast<SubmitFileModel *>(editor->fileModel());
    const CommitType commitType = editor->commitType();
    const QString amendHash = editor->amendHash();
    if (model->hasCheckedFiles() || !amendHash.isEmpty()) {
        // get message & commit
        if (!DocumentManager::saveDocument(editorDocument))
            return false;

        if (!gitClient().addAndCommit(m_submitRepository, editor->panelData(), commitType,
                                       amendHash, m_commitMessageFileName, model, editor->amendIndex())) {
            editor->updateFileModel();
            return false;
        }
    }
    cleanCommitMessageFile();
    if (commitType == FixupCommit) {
        if (!gitClient().beginStashScope(m_submitRepository, "Rebase-fixup",
                                          NoPrompt, editor->panelData().pushAction)) {
            return false;
        }
        gitClient().interactiveRebase(m_submitRepository, amendHash, true);
    } else {
        gitClient().continueCommandIfNeeded(m_submitRepository);
        if (editor->panelData().pushAction == NormalPush) {
            gitClient().push(m_submitRepository);
        } else if (editor->panelData().pushAction == PushToGerrit) {
            connect(editor, &QObject::destroyed, this, &GitPluginPrivate::delayedPushToGerrit,
                    Qt::QueuedConnection);
        }
    }

    return true;
}

void GitPluginPrivate::fetch()
{
    gitClient().fetch(currentState().topLevel(), {});
}

void GitPluginPrivate::pull()
{
    if (!DocumentManager::saveAllModifiedDocuments())
        return;
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    FilePath topLevel = state.topLevel();
    bool rebase = settings().pullRebase();

    if (!rebase) {
        QString currentBranch = gitClient().synchronousCurrentLocalBranch(topLevel);
        if (!currentBranch.isEmpty()) {
            currentBranch.prepend("branch.");
            currentBranch.append(".rebase");
            rebase = (gitClient().readConfigValue(topLevel, currentBranch) == "true");
        }
    }

    if (!gitClient().beginStashScope(topLevel, "Pull", rebase ? Default : AllowUnstashed))
        return;
    gitClient().pull(topLevel, rebase);
}

void GitPluginPrivate::push()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().push(state.topLevel());
}

void GitPluginPrivate::startMergeTool()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().merge(state.topLevel());
}

void GitPluginPrivate::cleanProjectDirectory()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasProject(), return);
    cleanRepository(state.currentProjectPath());
}

void GitPluginPrivate::cleanRepository()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    cleanRepository(state.topLevel());
}

void GitPluginPrivate::cleanRepository(const FilePath &directory)
{
    // Find files to be deleted
    QString errorMessage;
    QStringList files;
    QStringList ignoredFiles;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool gotFiles = gitClient().synchronousCleanList(directory, {}, &files, &ignoredFiles,
                                                           &errorMessage);
    QApplication::restoreOverrideCursor();

    if (!gotFiles) {
        AsynchronousMessageBox::warning(Tr::tr("Unable to Retrieve File List"), errorMessage);
        return;
    }
    if (files.isEmpty() && ignoredFiles.isEmpty()) {
        AsynchronousMessageBox::information(Tr::tr("Repository Clean"),
                                                   Tr::tr("The repository is clean."));
        return;
    }

    // Show in dialog
    CleanDialog dialog(ICore::dialogParent());
    dialog.setFileList(directory, files, ignoredFiles);
    dialog.exec();
}

void GitPluginPrivate::updateSubmodules()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    gitClient().updateSubmodulesIfNeeded(state.topLevel(), false);
}

void GitPluginPrivate::createPatchesFromCommits()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);

    LogChangeDialog dialog(LogChangeDialog::Select, Core::ICore::dialogParent());
    PatchItemDelegate delegate(dialog.widget());
    dialog.setSelectionMode(QAbstractItemView::ContiguousSelection);
    dialog.setWindowTitle(Tr::tr("Select Commits for Patch Creation"));

    const Utils::FilePath topLevel = state.topLevel();
    if (dialog.runDialog(topLevel, {}, LogChangeWidget::None))
        gitClient().formatPatch(topLevel, dialog.patchRange());
}

void GitPluginPrivate::cherryPickCommits(const QString &branch)
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);

    LogChangeDialog dialog(LogChangeDialog::Select, Core::ICore::dialogParent());
    PatchItemDelegate delegate(dialog.widget());
    dialog.setSelectionMode(QAbstractItemView::MultiSelection);
    dialog.setWindowTitle(Tr::tr("Select Commits to Cherry-Pick"));

    const Utils::FilePath topLevel = state.topLevel();
    const uint flags = LogChangeWidget::IncludeRemotes | LogChangeWidget::OmitMerges;
    if (dialog.runDialog(topLevel, branch, LogChangeWidget::LogFlags(flags))) {
        const QStringList commits = dialog.commitList();
        gitClient().synchronousCherryPick(topLevel, commits);
    }
}

// If the file is modified in an editor, make sure it is saved.
static bool ensureFileSaved(const FilePath &fileName)
{
    return DocumentManager::saveModifiedDocument(
        DocumentModel::documentForFilePath(fileName));
}

void GitPluginPrivate::applyCurrentFilePatch()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasPatchFile() && state.hasTopLevel(), return);
    const FilePath patchFile = state.currentPatchFile();
    if (!ensureFileSaved(patchFile))
        return;
    applyPatch(state.topLevel(), patchFile);
}

void GitPluginPrivate::applyClipboardPatch()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);

    QClipboard *clipboard = QApplication::clipboard();
    const QString patch = clipboard->text();
    if (patch.isEmpty())
        return;

    const TemporaryPatchFile patchFile(patch);
    applyPatch(state.topLevel(), patchFile.filePath());
}

void GitPluginPrivate::promptApplyPatch()
{
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    applyPatch(state.topLevel(), {});
}

void GitPluginPrivate::applyPatch(const FilePath &workingDirectory, FilePath file)
{
    // Ensure user has been notified about pending changes
    if (!gitClient().beginStashScope(workingDirectory, "Apply-Patch", AllowUnstashed))
        return;
    // Prompt for file
    if (file.isEmpty()) {
        const QString filter = Tr::tr("Patches (*.patch *.diff)");
        file = FilePath::fromUserInput(QFileDialog::getOpenFileName(ICore::dialogParent(), Tr::tr("Choose Patch"), {}, filter));
        if (file.isEmpty()) {
            gitClient().endStashScope(workingDirectory);
            return;
        }
    }
    // Run!
    QString errorMessage;
    if (gitClient().synchronousApplyPatch(workingDirectory, file, &errorMessage)) {
        if (errorMessage.isEmpty())
            VcsOutputWindow::appendMessage(workingDirectory,
                                           Tr::tr("Patch %1 successfully applied to %2")
                                               .arg(file.toUserOutput(), workingDirectory.toUserOutput()));
        else
            VcsOutputWindow::appendError(workingDirectory, errorMessage);
    } else {
        VcsOutputWindow::appendError(workingDirectory, errorMessage);
    }
    gitClient().endStashScope(workingDirectory);
}

void GitPluginPrivate::stash(bool unstagedOnly)
{
    if (!DocumentManager::saveAllModifiedDocuments())
        return;
    // Simple stash without prompt, reset repo.
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);

    const FilePath topLevel = state.topLevel();
    gitClient().executeSynchronousStash(topLevel, {}, unstagedOnly);
    if (m_stashDialog)
        m_stashDialog->refresh(topLevel, true);
}

void GitPluginPrivate::stashUnstaged()
{
    stash(true);
}

void GitPluginPrivate::stashSnapshot()
{
    // Prompt for description, restore immediately and keep on working.
    const VcsBasePluginState state = currentState();
    QTC_ASSERT(state.hasTopLevel(), return);
    const QString id = gitClient().synchronousStash(state.topLevel(), {},
                GitClient::StashImmediateRestore | GitClient::StashPromptDescription);
    if (!id.isEmpty() && m_stashDialog)
        m_stashDialog->refresh(state.topLevel(), true);
}

void GitPluginPrivate::stashPop()
{
    if (!DocumentManager::saveAllModifiedDocuments())
        return;
    const FilePath repository = currentState().topLevel();
    gitClient().stashPop(repository);
    if (m_stashDialog)
        m_stashDialog->refresh(repository, true);
}

// Create a non-modal dialog with refresh function or raise if it exists
template <class NonModalDialog>
    inline void showNonModalDialog(const FilePath &topLevel,
                                   QPointer<NonModalDialog> &dialog)
{
    if (dialog) {
        dialog->show();
        dialog->raise();
    } else {
        dialog = new NonModalDialog(ICore::dialogParent());
        dialog->refresh(topLevel, true);
        dialog->show();
    }
}

void GitPluginPrivate::branchList()
{
    ModeManager::activateMode(Core::Constants::MODE_EDIT);
    NavigationWidget::activateSubWidget(Constants::GIT_BRANCH_VIEW_ID, Side::Right);
}

void GitPluginPrivate::manageRemotes()
{
    showNonModalDialog(currentState().topLevel(), m_remoteDialog);
    ICore::registerWindow(m_remoteDialog, Context("Git.Remotes"));
}

void GitPluginPrivate::initRepository()
{
    Utils::FilePath topLevel;
    createRepository(&topLevel);
    gitClient().synchronousAddGitignore(topLevel);
}

void GitPluginPrivate::stashList()
{
    showNonModalDialog(currentState().topLevel(), m_stashDialog);
    ICore::registerWindow(m_stashDialog, Context("Git.Stashes"));
}

void GitPluginPrivate::updateActions(VersionControlBase::ActionState as)
{
    const VcsBasePluginState state = currentState();
    const bool repositoryEnabled = state.hasTopLevel();
    if (m_stashDialog)
        m_stashDialog->refresh(state.topLevel(), false);
    m_branchViewFactory.refresh(state.topLevel());
    if (m_graphViewFactory.view())
        m_graphViewFactory.view()->refresh(state.topLevel(), false);
    if (m_remoteDialog)
        m_remoteDialog->refresh(state.topLevel(), false);

    m_commandLocator->setEnabled(repositoryEnabled);
    if (!enableMenuAction(as, m_menuAction))
        return;
    // Note: This menu is visible if there is no repository. Only
    // 'Create Repository'/'Show' actions should be available.
    const QString fileName = Utils::quoteAmpersands(state.currentFileName());
    for (Action *fileAction : std::as_const(m_fileActions))
        fileAction->setParameter(fileName);
    // If the current file looks like a patch, offer to apply
    m_applyCurrentFilePatchAction->setParameter(state.currentPatchFileDisplayName());
    const QString projectName = state.currentProjectName();
    for (Action *projectAction : std::as_const(m_projectActions))
        projectAction->setParameter(projectName);

    for (QAction *repositoryAction : std::as_const(m_repositoryActions))
        repositoryAction->setEnabled(repositoryEnabled);

    m_submoduleUpdateAction->setVisible(repositoryEnabled
            && !gitClient().submoduleList(state.topLevel()).isEmpty());

    updateContinueAndAbortCommands();
    updateRepositoryBrowserAction();

    m_gerritPlugin.updateActions(state);
}

void GitPluginPrivate::applyCommandInProgress(GitClient::CommandInProgress gitCommandInProgress)
{
    m_mergeToolAction->setVisible(gitCommandInProgress != GitClient::NoCommand);
    m_openMergeEditorAction->setVisible(gitCommandInProgress != GitClient::NoCommand);
    m_abortMergeAction->setVisible(gitCommandInProgress == GitClient::Merge);
    m_abortCherryPickAction->setVisible(gitCommandInProgress == GitClient::CherryPick);
    m_abortRevertAction->setVisible(gitCommandInProgress == GitClient::Revert);
    m_abortRebaseAction->setVisible(gitCommandInProgress == GitClient::Rebase
                                    || gitCommandInProgress == GitClient::RebaseMerge);
    m_skipRebaseAction->setVisible(gitCommandInProgress == GitClient::Rebase
                                    || gitCommandInProgress == GitClient::RebaseMerge);
    m_continueCherryPickAction->setVisible(gitCommandInProgress == GitClient::CherryPick);
    m_continueRevertAction->setVisible(gitCommandInProgress == GitClient::Revert);
    m_continueRebaseAction->setVisible(gitCommandInProgress == GitClient::Rebase
                                       || gitCommandInProgress == GitClient::RebaseMerge);
    m_fixupCommitAction->setEnabled(gitCommandInProgress == GitClient::NoCommand);
    m_interactiveRebaseAction->setEnabled(gitCommandInProgress == GitClient::NoCommand);
}

void GitPluginPrivate::updateContinueAndAbortCommands()
{
    if (currentState().hasTopLevel()) {
        GitClient::CommandInProgress gitCommandInProgress =
                gitClient().checkCommandInProgress(currentState().topLevel());

        applyCommandInProgress(gitCommandInProgress);
    } else {
        m_mergeToolAction->setVisible(false);
        m_openMergeEditorAction->setVisible(false);
        m_abortMergeAction->setVisible(false);
        m_abortCherryPickAction->setVisible(false);
        m_abortRevertAction->setVisible(false);
        m_abortRebaseAction->setVisible(false);
        m_skipRebaseAction->setVisible(false);
        m_continueCherryPickAction->setVisible(false);
        m_continueRevertAction->setVisible(false);
        m_continueRebaseAction->setVisible(false);
    }
}

void GitPluginPrivate::delayedPushToGerrit()
{
    m_gerritPlugin.push(m_submitRepository);
}

void GitPluginPrivate::updateBranches(const FilePath &repository)
{
    m_branchViewFactory.refreshIfSame(repository);
    if (m_graphViewFactory.view())
        m_graphViewFactory.view()->refreshIfSame(repository);
}

void GitPluginPrivate::updateCurrentBranch()
{
    m_branchViewFactory.refreshCurrentBranch();
    if (m_graphViewFactory.view())
        m_graphViewFactory.view()->refreshCurrentBranch();
}

void GitPluginPrivate::updateRepositoryBrowserAction()
{
    const bool repositoryEnabled = currentState().hasTopLevel();
    const bool hasRepositoryBrowserCmd = !settings().repositoryBrowserCmd().isEmpty();
    m_repositoryBrowserAction->setEnabled(repositoryEnabled && hasRepositoryBrowserCmd);
}

Id GitPluginPrivate::id() const
{
    return Id(VcsBase::Constants::VCS_ID_GIT);
}

bool GitPluginPrivate::isVcsFileOrDirectory(const FilePath &filePath) const
{
    if (filePath.withNewFileName(".git") != filePath)
        return false;
    if (filePath.isDir())
        return true;
    const Result<QByteArray> contents = filePath.fileContents(8);
    if (!contents)
        return false;
    return *contents == "gitdir: ";
}

bool GitPluginPrivate::isConfigured() const
{
    return !gitClient().vcsBinary({}).isEmpty();
}

FilePaths GitPluginPrivate::monitorDirectory(const FilePath &path, bool monitor)
{
    qCDebug(status).nospace() << "monitorDirectory(" << path << ", " << monitor << ")";
    return gitClient().monitorDirectory(path, monitor);
}

bool GitPluginPrivate::supportsOperation(Operation operation) const
{
    if (!isConfigured())
        return false;

    switch (operation) {
    case AddOperation:
    case DeleteOperation:
    case MoveOperation:
    case CreateRepositoryOperation:
    case SnapshotOperations:
    case AnnotateOperation:
    case InitialCheckoutOperation:
        return true;
    }
    return false;
}

bool GitPluginPrivate::vcsOpen(const FilePath & /*filePath*/)
{
    return false;
}

bool GitPluginPrivate::vcsAdd(const FilePath &filePath)
{
    return gitClient().synchronousAdd(filePath.parentDir(), {filePath.fileName()}, {"--intent-to-add"});
}

bool GitPluginPrivate::vcsDelete(const FilePath &filePath)
{
    return gitClient().synchronousDelete(filePath.absolutePath(), true, {filePath.fileName()});
}

bool GitPluginPrivate::vcsMove(const FilePath &from, const FilePath &to)
{
    return gitClient().synchronousMove(from.absolutePath(), from, to);
}

bool GitPluginPrivate::vcsCreateRepository(const FilePath &directory)
{
    return gitClient().synchronousInit(directory);
}

static void addToGitignore(const FilePath &topLevel, const FilePath &relativePath)
{
    const FilePath fullPath = topLevel.resolvePath(relativePath);
    const FilePath gitignorePath = gitClient().findGitignoreFor(fullPath);
    const QString pattern = "/" + relativePath.path();

    if (!gitignorePath.exists()) {
        // Probably not existing, offer to create an empty or templated version
        QMessageBox mb(ICore::dialogParent());
        mb.setWindowTitle(Tr::tr("File Not Found"));
        mb.setIcon(QMessageBox::Question);
        mb.setText(Tr::tr("File \"%1\" not found. Create an empty or templated .gitignore?")
                       .arg(gitignorePath.toUserOutput()));
        QPushButton *emptyButton = mb.addButton(Tr::tr("&Empty"), QMessageBox::ActionRole);
        QPushButton *templateButton = mb.addButton(Tr::tr("&Template"), QMessageBox::ActionRole);
        QPushButton *cancelButton = mb.addButton(Tr::tr("&Cancel"), QMessageBox::RejectRole);
        mb.setDefaultButton(templateButton);
        mb.setEscapeButton(cancelButton);
        mb.exec();
        if (mb.clickedButton() == templateButton)
            gitClient().synchronousAddGitignore(topLevel, GitClient::CreateGitIgnore::Template);
        else if (mb.clickedButton() == emptyButton)
            gitClient().synchronousAddGitignore(topLevel, GitClient::CreateGitIgnore::Empty);
        else
            return;
    }

    const TextEncoding fallbackEncoding = VcsBaseEditor::getEncoding(topLevel);
    TextFileFormat format;
    TextFileFormat::ReadResult readResult = format.readFile(gitignorePath, fallbackEncoding);

    if (readResult.code != TextFileFormat::ReadSuccess) {
        const QString message = Tr::tr("Cannot read \"%1\", reason %2.")
        .arg(gitignorePath.toUserOutput(), readResult.error);
        VcsOutputWindow::appendError(topLevel, message);
        return;
    }

    QStringList lines = readResult.content.split('\n');
    insertSorted(&lines, pattern);

    const Result<> writeResult = format.writeFile(gitignorePath, lines.join('\n'));
    if (!writeResult) {
        const QString message = Tr::tr("Cannot write \"%1\", reason %2.")
                .arg(gitignorePath.toUserOutput(), writeResult.error());
        VcsOutputWindow::appendError(topLevel, message);
    }
}

void GitPluginPrivate::vcsFillFileActionMenu(QMenu *menu,
                                             const Utils::FilePath &topLevel,
                                             const Utils::FilePath &relativePath,
                                             VcsFileState vcsFileState)
{
    auto addAction = [&menu, topLevel, relativePath, this]
        (const QString &title, IVersionControl::FileAction action, const QString &prompt = {}) {
            // Untracked directories come with a trailing slash.
            const QString fileName = relativePath.cleanPath().fileName();
            const QString text = title.contains("%1") ? title.arg(fileName) : title;
            QAction *act = menu->addAction(text);
            connect(act, &QAction::triggered, this, [=, this] {
                if (!prompt.isEmpty()) {
                    const int result = QMessageBox::question(Core::ICore::dialogParent(),
                        Tr::tr("Confirm File Changes"), prompt.arg(fileName),
                        QMessageBox::Yes | QMessageBox::No);
                    if (result != QMessageBox::Yes)
                        return;
                }
                vcsFileAction(topLevel, relativePath, action);
            });
        };

    switch (vcsFileState) {
    case VcsFileState::Untracked: {
        addAction(Tr::tr("Add \"%1\""), IVersionControl::FileAdd);
        addAction(Tr::tr("Stage \"%1\""), IVersionControl::FileStage);
        menu->addSeparator();
        addAction(Tr::tr("Remove \"%1\"..."), IVersionControl::FileRemove,
                  topLevel.resolvePath(relativePath).isDir()
                      ? Tr::tr("<p>Permanently remove the directory \"%1\" and all its "
                               "contents?</p>"
                               "<p>Note: The deletion cannot be undone.</p>")
                      : Tr::tr("<p>Permanently remove the file \"%1\"?</p>"
                               "<p>Note: The deletion cannot be undone.</p>"));
        menu->addSeparator();
        const char message[] = "Add to gitignore \"%1\"";
        addAction(Tr::tr(message).arg("/" + relativePath.path()), IVersionControl::FileIgnore);
        const std::optional<Utils::FilePath> path = relativePath.tailRemoved(relativePath.fileName());
        if (!path.has_value())
            return;

        const QString baseName = relativePath.completeBaseName();
        const QString suffix = relativePath.suffix();
        if (baseName.isEmpty() || suffix.isEmpty())
            return;

        const Utils::FilePath suffixMask = path->stringAppended("*." + suffix);
        QAction *act0 = menu->addAction(Tr::tr(message).arg("/" + suffixMask.path()));
        connect(act0, &QAction::triggered, this, [=, this] {
            vcsFileAction(topLevel, suffixMask, IVersionControl::FileIgnore);
        });
        const Utils::FilePath nameMask = path->stringAppended(baseName + ".*");
        QAction *act1 = menu->addAction(Tr::tr(message).arg("/" + nameMask.path()));
        connect(act1, &QAction::triggered, this, [=, this] {
            vcsFileAction(topLevel, nameMask, IVersionControl::FileIgnore);
        });
        break;
    }
    case VcsFileState::Added:
        addAction(Tr::tr("Stage \"%1\""), IVersionControl::FileStage);
        addAction(Tr::tr("Unstage \"%1\""), IVersionControl::FileUnstageAdded);
        addAction(Tr::tr("Mark Untracked \"%1\""), IVersionControl::FileUnstage);
        addAction(Tr::tr("Remove \"%1\"..."), IVersionControl::FileRemoveAdded,
                  Tr::tr("<p>Permanently remove the file \"%1\"?</p>"
                         "<p>Note: The deletion cannot be undone.</p>"));
        break;
    case VcsFileState::Modified:
        addAction(Tr::tr("Stage \"%1\""), IVersionControl::FileStage);
        addAction(Tr::tr("Unstage \"%1\""), IVersionControl::FileUnstage);
        menu->addSeparator();
        addAction(Tr::tr("Revert All Changes to \"%1\"..."), IVersionControl::FileRevertAll,
                  Tr::tr("<p>Undo <b>all</b> changes to the file \"%1\"?</p>"
                         "<p>Note: These changes will be lost.</p>"));
        break;
    case VcsFileState::Unmerged:
        addAction(Tr::tr("Run Merge Tool for \"%1\""), IVersionControl::FileMergeTool);
        addAction(Tr::tr("Diff Incoming Changes for \"%1\""), IVersionControl::FileMergeDiffIncoming);
        addAction(Tr::tr("Mark Conflicts Resolved for \"%1\""), IVersionControl::FileMergeResolved);
        addAction(Tr::tr("Resolve Conflicts in \"%1\" with Ours..."), IVersionControl::FileMergeOurs,
                  Tr::tr("<p>Resolve all conflicts to the file \"%1\" with <b>our</b> version?</p>"
                         "<p>Note: The other changes will be discarded.</p>"));
        addAction(Tr::tr("Resolve Conflicts in \"%1\" with Theirs..."), IVersionControl::FileMergeTheirs,
                  Tr::tr("<p>Resolve all conflicts to the file \"%1\" with <b>their</b> version?</p>"
                         "<p>Note: Our changes will be discarded.</p>"));
        break;
    case VcsFileState::Renamed: // Requires the old file name which is not available here
    case VcsFileState::Deleted: // Cannot happen for file nodes
    case VcsFileState::Unknown: // Files with unknown state cannot be handled
        break;
    }
}

bool GitPluginPrivate::vcsFileAction(const FilePath &topLevel, const FilePath &filePath,
                                     FileAction action)
{
    if (topLevel.isEmpty())
        return false;

    const FilePath fullPath = topLevel.pathAppended(filePath.path());

    auto markAsResolved = [topLevel](const Utils::FilePath &filePath) {
        // Check if file still contains conflict markers
        if (!gitClient().isConflictFree(topLevel, filePath))
            return false;

        // Otherwise mark as resolved
        gitClient().addFile(topLevel, filePath.path());
        return true;
    };

    switch (action) {
    case FileRevertAll:
    case FileRevertUnstaged:
    case FileRevertDeletion: {
        const QStringList files = {filePath.path()};
        const bool revertStaging = action != FileRevertUnstaged;
        const bool success = gitClient().synchronousCheckoutFiles(topLevel, files,
                                                                  {}, nullptr, revertStaging);
        if (success) {
            const QString message = (action == FileRevertDeletion)
                ? Tr::tr("File \"%1\" recovered.\n").arg(filePath.toUserOutput())
                : Tr::tr("File \"%1\" reverted.\n").arg(filePath.toUserOutput());
            VcsOutputWindow::appendMessage(topLevel, message);
            return true;
        }
        break;
    }

    case FileRevertRenaming: {
        const QStringList files = gitClient().splitRenamedFilePattern(filePath.path());
        QTC_ASSERT(files.size() == 2, return false);
        const Utils::FilePath from = topLevel.pathAppended(files.at(1));
        const Utils::FilePath to   = topLevel.pathAppended(files.at(0));
        if (gitClient().synchronousMove(topLevel, from, to))
            return true;
        break;
    }

    case FileRemove: {
        const bool isFile = fullPath.isFile();
        const Result<> success = isFile ? fullPath.removeFile() : fullPath.removeRecursively();
        if (!success) {
            const QString message = (isFile ? Tr::tr("Error removing file: \"%1\": %2")
                                            : Tr::tr("Error removing directory: \"%1\": %2"))
                                        .arg(filePath.toUserOutput(), success.error());
            VcsOutputWindow::appendError(topLevel, message);
        }
        return true;
    }

    case FileRemoveAdded:
        gitClient().synchronousDelete(topLevel, false, {filePath.path()});
        break;

    case FileIgnore:
        addToGitignore(topLevel, filePath);
        return true;

    case FileCopyClipboard:
        setClipboardAndSelection(filePath.toUserOutput());
        return false;

    case FileOpenEditor:
        EditorManager::openEditor(fullPath);
        return false;

    case FileDiff:
        vcsDiff(topLevel, filePath);
        break;

    case FileLog:
        vcsLog(topLevel, filePath);
        break;

    case FileAnnotate:
        vcsAnnotate(fullPath, 1);
        break;

    case FileAdd:
        gitClient().synchronousAdd(topLevel, {filePath.path()}, {"--intent-to-add"});
        return true;

    case FileStage:
        gitClient().addFile(topLevel, filePath.path());
        return true;

    case FileUnstage:
        gitClient().reset(topLevel, {filePath.path()});
        return true;

    case FileUnstageAdded:
        gitClient().synchronousReset(topLevel, {filePath.path()});
        gitClient().synchronousAdd(topLevel, {filePath.path()}, {"--intent-to-add"});
        return true;

    case FileMergeTool:
        gitClient().merge(topLevel, {filePath.path()});
        return false;

    case FileMergeDiffIncoming:
       gitClient().diffIncoming(topLevel, filePath.path());
       break;

    case FileMergeResolved:
        return markAsResolved(filePath);

    case FileMergeOurs:
        gitClient().synchronousCheckoutFiles(topLevel, {filePath.path()}, "--ours");
        return markAsResolved(filePath);

    case FileMergeTheirs:
        gitClient().synchronousCheckoutFiles(topLevel, {filePath.path()}, "--theirs");
        return markAsResolved(filePath);

    case FileMergeRecover:
        gitClient().addFile(topLevel, filePath.path());
        return true;

    case FileMergeRemove:
        gitClient().synchronousDelete(topLevel, false, {filePath.path()});
        return true;
    }

    return false;
}

ExecutableItem GitPluginPrivate::cloneTask(const CloneTaskData &data) const
{
    const CommandLine command{gitClient().vcsBinary(data.baseDirectory),
                              {"clone", "--progress", data.extraArgs, data.url, data.localName}};
    return vcsProcessTask({.runData = {command, data.baseDirectory,
                            gitClient().processEnvironment(data.baseDirectory)},
                           .flags = RunFlag::SuppressStdErr,
                           .stdOutHandler = data.stdOutHandler,
                           .stdErrHandler = data.stdErrHandler});
}

GitPluginPrivate::RepoUrl GitPluginPrivate::getRepoUrl(const QString &location) const
{
    return GitRemote(location);
}

FilePaths GitPluginPrivate::additionalToolsPath() const
{
    FilePaths res = settings().searchPathList();
    const FilePath binaryPath = gitClient().gitBinDirectory();
    if (!binaryPath.isEmpty() && !res.contains(binaryPath))
        res << binaryPath;
    return res;
}

bool GitPluginPrivate::managesDirectory(const FilePath &directory, FilePath *topLevel) const
{
    const FilePath topLevelFound = gitClient().findRepositoryForDirectory(directory);
    if (topLevel)
        *topLevel = topLevelFound;
    return !topLevelFound.isEmpty();
}

bool GitPluginPrivate::managesFile(const FilePath &workingDirectory, const QString &fileName) const
{
    return gitClient().managesFile(workingDirectory, fileName);
}

FilePaths GitPluginPrivate::unmanagedFiles(const FilePaths &filePaths) const
{
    return gitClient().unmanagedFiles(filePaths);
}

void GitPluginPrivate::vcsAnnotate(const FilePath &filePath, int line)
{
    gitClient().annotate(filePath.absolutePath(), filePath.fileName(), line);
}

// "Internal API"

void emitFilesChanged(const FilePaths &files)
{
    qCDebug(status).nospace() << "emitFilesChanged(" << files << ")";
    emit dd->filesChanged(files);
}

void updateRepositoryStatus(const FilePath &repository, const VcsBase::VcsFileStatusList &status)
{
    dd->updateRepositoryStatus(repository, status);
}

void emitRepositoryChanged(const FilePath &repository)
{
    qCDebug(status).nospace() << "emitRepositoryChanged(" << repository << ")";
    emit dd->repositoryChanged(repository);
}

void startRebaseFromCommit(const FilePath &workingDirectory, const QString &commit)
{
    dd->startRebaseFromCommit(workingDirectory, commit);
}

void editCommitMessage(const FilePath &workingDirectory, const QString &commit)
{
    dd->editCommitMessage(workingDirectory, commit);
}

void manageRemotes()
{
    dd->manageRemotes();
}

void initRepository()
{
    dd->initRepository();
}

void startCommit()
{
    dd->startCommit();
}

void updateCurrentBranch()
{
    dd->updateCurrentBranch();
}

void updateBranches(const FilePath &repository)
{
    dd->updateBranches(repository);
}

void gerritPush(const FilePath &topLevel)
{
    dd->m_gerritPlugin.push(topLevel);
}

bool isCommitEditorOpen()
{
    return dd->isCommitEditorOpen();
}

#ifdef WITH_TESTS

class GitTest final : public QObject
{
    Q_OBJECT

private slots:
    void testAsyncTopic_data();
    void testAsyncTopic();
    void testStatusParsing_data();
    void testStatusParsing();
    void testColorfulStatus();
    void testChangesStatusParsing_data();
    void testChangesStatusParsing();
    void testCommitParsing();
    void testAmendCommittedFileToggle();
    void testAmendExcludeCommittedFile_data();
    void testAmendExcludeCommittedFile();
    void testDiffFileResolving_data();
    void testDiffFileResolving();
    void testLogResolving();
    void testLargeLogOutput();
    void testLinkBoundaries();
    void testGitRemote_data();
    void testGitRemote();
    void testInlineDiffFile();
    void testInlineDiffModePreference();
    void testInlineDiffConflictedFile();
    void testConflictedFileInTextEditor();
    void testGraphModelRepositorySwitch();
    void testBranchModelDetachedHead_data();
    void testBranchModelDetachedHead();
    void testBranchModelCheckoutSelection_data();
    void testBranchModelCheckoutSelection();
    void testWorkingDirectoryForShow();
    void testDiffEditorBlameAnnotation();
    void testShowMergeParents_data();
    void testShowMergeParents();
    void testMergeEditorBlameAnnotation();
    void testBlameSyntaxHighlighting();
    void testFileLinkResolution();
    void testFileLinkContextMenu();
    void testRevisionFilenameCollision();
    void testRebaseActionSelection();
    void testSubmitMessageSpellCheck();
    void testSubmitMessageCommentCleanup();
    void testGenerateCommitMessage_data();
    void testGenerateCommitMessage();
    void testCancelCommitMessageGeneration();
    void testDiffDescriptionEditor();
    void testGerritFiltering();
    void testGerritEscape_data();
    void testGerritEscape();
    void testCommitMessageHighlighting_data();
    void testCommitMessageHighlighting();
    void testAddFileHandler();
    void testMergeEditorFromFileLists_data();
    void testMergeEditorFromFileLists();
    void testMergeEditorTextSwitching_data();
    void testMergeEditorTextSwitching();
    void testMergeEditorTextSwitchingAfterSourceClosed();
    void testMergeWithoutToolOpensMergeEditor_data();
    void testMergeWithoutToolOpensMergeEditor();
    void testMergeEditorStagesGitHunks_data();
    void testMergeEditorStagesGitHunks();
    void testSharedBranchViews();
    void testBranchModelAsyncCommands();
    void testBranchModelMergedDuringRefresh_data();
    void testBranchModelMergedDuringRefresh();
    void testBranchModelCreateOldBranch();
    void testBranchViewStatusLayout();
    void testBranchDateDisplay_data();
    void testBranchDateDisplay();
    void testBranchModelAsyncRefresh_data();
    void testBranchModelAsyncRefresh();
    void testBranchViewVisibility();
    void testBranchRefreshError();
    void testBranchViewRefreshErrorOnRepositoryChange();
    void testBranchRefreshIfChanged();
    void testBranchRefreshRetry();
    void testShowDiffAlgorithms();
    void testRebaseAction();
};

void GitTest::testAsyncTopic_data()
{
    QTest::addColumn<QString>("mode");
    QTest::addColumn<QString>("expected");
    QTest::newRow("unborn") << "unborn" << "main";
    QTest::newRow("branch") << "branch" << "main";
    QTest::newRow("unicode") << "unicode" << QString::fromUtf8("topic-\303\244");
    QTest::newRow("detached") << "detached" << "Detached HEAD";
    QTest::newRow("tag") << "tag" << "test-tag";
    QTest::newRow("annotated-tag") << "annotated-tag" << "test-tag";
    QTest::newRow("remote") << "remote" << "origin/main";
    QTest::newRow("merge") << "merge" << "main (MERGING)";
    QTest::newRow("revert") << "revert" << "main (REVERTING)";
    QTest::newRow("cherry-pick") << "cherry-pick" << "main (CHERRY-PICKING)";
    QTest::newRow("rebase") << "rebase" << "main (REBASING)";
    QTest::newRow("worktree") << "worktree" << "linked";
    QTest::newRow("invalid") << "invalid" << "";
}

void GitTest::testAsyncTopic()
{
    QFETCH(QString, mode);
    QFETCH(QString, expected);
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    // Git reports resolved paths, e.g. /private/var instead of /var on macOS.
    FilePath repository = FilePath::fromString(temporaryDir.path()).canonicalPath();
    const auto runGit = [&repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    if (mode != "invalid") {
        QVERIFY(runGit({"init", "-b", "main", "."}));
        QVERIFY(runGit({"config", "user.name", "Test"}));
        QVERIFY(runGit({"config", "user.email", "test@example.com"}));
        QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
        QVERIFY(runGit({"config", "tag.gpgsign", "false"}));
        if (mode != "unborn")
            QVERIFY(runGit({"-c", "core.hooksPath=", "commit", "--allow-empty", "-m", "initial"}));
        if (mode == "detached" || mode.contains("tag") || mode == "remote" || mode == "rebase")
            QVERIFY(runGit({"checkout", "--detach"}));
        if (mode == "unicode")
            QVERIFY(runGit({"checkout", "-b", expected}));
        if (mode == "tag")
            QVERIFY(runGit({"tag", "test-tag"}));
        if (mode == "annotated-tag")
            QVERIFY(runGit({"tag", "-a", "test-tag", "-m", "annotated"}));
        if (mode == "remote")
            QVERIFY(runGit({"update-ref", "refs/remotes/origin/main", "HEAD"}));
        if (mode == "merge")
            QVERIFY((repository / ".git/MERGE_HEAD").writeFileContents("marker"));
        if (mode == "revert")
            QVERIFY((repository / ".git/REVERT_HEAD").writeFileContents("marker"));
        if (mode == "cherry-pick")
            QVERIFY((repository / ".git/CHERRY_PICK_HEAD").writeFileContents("marker"));
        if (mode == "rebase") {
            QVERIFY((repository / ".git/rebase-merge").ensureWritableDir());
            QVERIFY((repository / ".git/rebase-merge/head-name").writeFileContents("refs/heads/main"));
        }
        if (mode == "worktree") {
            const FilePath linked = repository / "linked";
            QVERIFY(runGit({"worktree", "add", "-b", "linked", linked.path()}));
            repository = linked;
        }
    }
    struct State {
        bool done = false;
        bool success = false;
        bool changed = false;
        bool metadataChanged = false;
        QString topic;
        FilePaths paths;
        GitClient::CommandInProgress command = GitClient::NoCommand;
    };
    const auto state = std::make_shared<State>();
    const auto onDone = [state](const GitClient::TopicResult &result) {
        state->success = bool(result.topic);
        if (result.topic)
            state->topic = *result.topic;
        state->paths = result.watchedPaths;
        state->changed = result.changedDuringResolution;
        state->metadataChanged = result.metadataChanged;
        state->command = result.command;
        state->done = true;
    };
    gitClient().asynchronousTopic(repository, onDone);
    QVERIFY(!state->done);
    QTRY_VERIFY(state->done);
    QCOMPARE(state->success, mode != "invalid");
    QCOMPARE(state->metadataChanged, mode != "invalid");
    QCOMPARE(state->topic, expected);
    QVERIFY(!state->changed);
    const auto expectedCommand = mode == "merge" ? GitClient::Merge
        : mode == "rebase" ? GitClient::RebaseMerge
        : mode == "revert" ? GitClient::Revert
        : mode == "cherry-pick" ? GitClient::CherryPick : GitClient::NoCommand;
    QCOMPARE(state->command, expectedCommand);
    if (mode == "worktree") {
        QVERIFY(state->paths.contains(repository / ".git"));
        QVERIFY(state->paths.contains(repository.parentDir() / ".git"));
    }
    if (mode != "invalid") {
        state->done = false;
        gitClient().asynchronousTopic(repository, onDone);
        QTRY_VERIFY(state->done);
        QVERIFY(state->success);
        QCOMPARE(state->topic, expected);
        QVERIFY(!state->changed);
        QVERIFY(!state->metadataChanged);
    }
    if (mode == "branch") {
        GitClient &client = gitClient();
        client.m_topicCache[repository].expires = QDeadlineTimer(0);
        QTemporaryDir otherDir;
        QVERIFY(otherDir.isValid());
        const FilePath other = FilePath::fromString(otherDir.path());
        QVERIFY(client.vcsSynchronousExec(other, {"init", "-b", "main", "."}).result()
                == ProcessResult::FinishedWithSuccess);
        state->done = false;
        client.asynchronousTopic(other, onDone);
        QTRY_VERIFY(state->done);
        QVERIFY(state->success);
        state->done = false;
        client.asynchronousTopic(repository, onDone);
        QTRY_VERIFY(state->done);
        QVERIFY(state->success);
        QVERIFY(!state->metadataChanged);

        IVersionControl *vcs = VcsManager::versionControl(Id(VcsBase::Constants::VCS_ID_GIT));
        QVERIFY(vcs);
        QCOMPARE(vcs->vcsTopicForExpansion(repository), QString("main"));
        QVERIFY(runGit({"checkout", "-b", "second"}));
        QCOMPARE(vcs->vcsTopicForExpansion(repository), QString("second"));
        state->done = false;
        gitClient().asynchronousTopic(repository, onDone);
        QTRY_VERIFY(state->done);
        QCOMPARE(state->topic, "second");
        QVERIFY(state->metadataChanged);
    }
}

void GitTest::testStatusParsing_data()
{
    QTest::addColumn<FileStates>("first");
    QTest::addColumn<FileStates>("second");

    QTest::newRow(" M") << FileStates(ModifiedFile) << FileStates(UnknownFileState);
    QTest::newRow(" D") << FileStates(DeletedFile) << FileStates(UnknownFileState);
    QTest::newRow(" T") << FileStates(TypeChangedFile) << FileStates(UnknownFileState);
    QTest::newRow("T ") << (TypeChangedFile | StagedFile) << FileStates(UnknownFileState);
    QTest::newRow("TM") << (TypeChangedFile | StagedFile) << FileStates(ModifiedFile);
    QTest::newRow("MT") << (ModifiedFile | StagedFile) << FileStates(TypeChangedFile);
    QTest::newRow("M ") << (ModifiedFile | StagedFile) << FileStates(UnknownFileState);
    QTest::newRow("MM") << (ModifiedFile | StagedFile) << FileStates(ModifiedFile);
    QTest::newRow("MD") << (ModifiedFile | StagedFile) << FileStates(DeletedFile);
    QTest::newRow("A ") << (AddedFile | StagedFile) << FileStates(UnknownFileState);
    QTest::newRow("AM") << (AddedFile | StagedFile) << FileStates(ModifiedFile);
    QTest::newRow("AD") << (AddedFile | StagedFile) << FileStates(DeletedFile);
    QTest::newRow("D ") << (DeletedFile | StagedFile) << FileStates(UnknownFileState);
    QTest::newRow("DM") << (DeletedFile | StagedFile) << FileStates(ModifiedFile);
    QTest::newRow("R ") << (RenamedFile | StagedFile) << FileStates(UnknownFileState);
    QTest::newRow("RM") << (RenamedFile | StagedFile) << FileStates(ModifiedFile);
    QTest::newRow("RD") << (RenamedFile | StagedFile) << FileStates(DeletedFile);
    QTest::newRow("C ") << (CopiedFile | StagedFile) << FileStates(UnknownFileState);
    QTest::newRow("CM") << (CopiedFile | StagedFile) << FileStates(ModifiedFile);
    QTest::newRow("CD") << (CopiedFile | StagedFile) << FileStates(DeletedFile);
    QTest::newRow("??") << FileStates(UntrackedFile) << FileStates(UnknownFileState);

    // Merges
    QTest::newRow("DD") << (DeletedFile | UnmergedFile | UnmergedUs | UnmergedThem) << FileStates(UnknownFileState);
    QTest::newRow("AA") << (AddedFile | UnmergedFile | UnmergedUs | UnmergedThem) << FileStates(UnknownFileState);
    QTest::newRow("UU") << (ModifiedFile | UnmergedFile | UnmergedUs | UnmergedThem) << FileStates(UnknownFileState);
    QTest::newRow("AU") << (AddedFile | UnmergedFile | UnmergedUs) << FileStates(UnknownFileState);
    QTest::newRow("UD") << (DeletedFile | UnmergedFile | UnmergedThem) << FileStates(UnknownFileState);
    QTest::newRow("UA") << (AddedFile | UnmergedFile | UnmergedThem) << FileStates(UnknownFileState);
    QTest::newRow("DU") << (DeletedFile | UnmergedFile | UnmergedUs) << FileStates(UnknownFileState);
}

void GitTest::testStatusParsing()
{
    CommitData data;
    QFETCH(FileStates, first);
    QFETCH(FileStates, second);
    QString output = "## master...origin/master [ahead 1]\n";
    output += QString::fromLatin1(QTest::currentDataTag()) + " main.cpp\n";
    data.parseFilesFromStatus(output);
    QCOMPARE(data.files.at(0).first, first);
    if (second == UnknownFileState)
        QCOMPARE(data.files.size(), 1);
    else
        QCOMPARE(data.files.at(1).first, second);
}

void GitTest::testColorfulStatus()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };

    QVERIFY(runGit({"init", "-b", "main", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "Test User"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    QVERIFY(bool((repository / "modified.txt").writeFileContents("initial\n")));
    QVERIFY(runGit({"add", "modified.txt"}));
    QVERIFY(runGit({"commit", "-m", "Initial"}));
    QVERIFY(bool((repository / "modified.txt").writeFileContents("changed\n")));
    QVERIFY(bool((repository / "untracked.txt").writeFileContents("new\n")));

    const QList<Core::OutputWindow *> outputWindows = VcsOutputWindow::instance()->outputWindows();
    QVERIFY(!outputWindows.isEmpty());
    Core::OutputWindow *outputWindow = outputWindows.constFirst();
    const QString previousOutput = outputWindow->toPlainText();
    gitClient().status(repository);

    const QString modifiedText = "Modified: modified.txt";
    const QString untrackedText = "Untracked: untracked.txt";
    QTRY_VERIFY(outputWindow->toPlainText().mid(previousOutput.size()).contains(modifiedText));
    QTRY_VERIFY(outputWindow->toPlainText().mid(previousOutput.size()).contains(untrackedText));

    const auto colorAt = [outputWindow](const QString &text) {
        QTextCursor cursor(outputWindow->document());
        cursor.setPosition(outputWindow->toPlainText().indexOf(text));
        return cursor.charFormat().foreground().color();
    };
    QCOMPARE(colorAt(modifiedText), Utils::creatorColor(Utils::Theme::VcsBase_FileModified_TextColor));
    QCOMPARE(colorAt(untrackedText), Utils::creatorColor(Utils::Theme::VcsBase_FileUntracked_TextColor));
}

void GitTest::testChangesStatusParsing_data()
{
    using FileState = Core::VcsFileState;
    using Section = VcsFileStatus::Section;

    QTest::addColumn<QString>("line");
    QTest::addColumn<QString>("collapsedKey");
    QTest::addColumn<int>("collapsedState");
    QTest::addColumn<VcsFileStatusList>("entries");

    const QString file = "main.cpp";

    QTest::newRow("modified-unstaged")
        << " M main.cpp" << file << int(FileState::Modified)
        << VcsFileStatusList{{file, FileState::Modified, Section::Changed}};
    QTest::newRow("modified-staged")
        << "M  main.cpp" << file << int(FileState::Modified)
        << VcsFileStatusList{{file, FileState::Modified, Section::Staged}};
    QTest::newRow("modified-both")
        << "MM main.cpp" << file << int(FileState::Modified)
        << VcsFileStatusList{{file, FileState::Modified, Section::Staged},
                             {file, FileState::Modified, Section::Changed}};
    QTest::newRow("added-staged")
        << "A  main.cpp" << file << int(FileState::Added)
        << VcsFileStatusList{{file, FileState::Added, Section::Staged}};
    QTest::newRow("added-then-modified")
        << "AM main.cpp" << file << int(FileState::Modified)
        << VcsFileStatusList{{file, FileState::Added, Section::Staged},
                             {file, FileState::Modified, Section::Changed}};
    QTest::newRow("deleted-unstaged")
        << " D main.cpp" << file << int(FileState::Deleted)
        << VcsFileStatusList{{file, FileState::Deleted, Section::Changed}};
    QTest::newRow("deleted-staged")
        << "D  main.cpp" << file << int(FileState::Deleted)
        << VcsFileStatusList{{file, FileState::Deleted, Section::Staged}};
    QTest::newRow("untracked")
        << "?? main.cpp" << file << int(FileState::Untracked)
        << VcsFileStatusList{{file, FileState::Untracked, Section::Changed}};
    QTest::newRow("renamed-staged")
        << "R  old.cpp -> new.cpp" << "new.cpp" << int(FileState::Renamed)
        << VcsFileStatusList{{"new.cpp", FileState::Renamed, Section::Staged}};
    QTest::newRow("unmerged-both-modified")
        << "UU main.cpp" << file << int(FileState::Unmerged)
        << VcsFileStatusList{{file, FileState::Unmerged, Section::Conflicted}};
    QTest::newRow("unmerged-both-added")
        << "AA main.cpp" << file << int(FileState::Added)
        << VcsFileStatusList{{file, FileState::Unmerged, Section::Conflicted}};
    QTest::newRow("unmerged-both-deleted")
        << "DD main.cpp" << file << int(FileState::Deleted)
        << VcsFileStatusList{{file, FileState::Unmerged, Section::Conflicted}};
}

void GitTest::testChangesStatusParsing()
{
    QFETCH(QString, line);
    QFETCH(QString, collapsedKey);
    QFETCH(int, collapsedState);
    QFETCH(VcsFileStatusList, entries);

    const ParsedRepoStatus status = parsePorcelainStatus(line + '\n');
    QCOMPARE(status.modifiedFiles.size(), 1);
    QVERIFY(status.modifiedFiles.contains(collapsedKey));
    QCOMPARE(int(status.modifiedFiles.value(collapsedKey)), collapsedState);
    QCOMPARE(status.fileStatus, entries);
}

void GitTest::testCommitParsing()
{
    CommitData data(AmendCommit);
    const QString output = QString::fromLatin1("A\0first.txt\0M\0second.txt\0", 25);
    QVERIFY(data.parseFilesFromCommit(output));
    QCOMPARE(data.committedFiles.size(), 2);
    QCOMPARE(data.committedFiles.at(0).second, QString("first.txt"));
    QCOMPARE(data.committedFiles.at(0).first,
             FileStates(AddedFile | StagedFile));
    QCOMPARE(data.committedFiles.at(1).second, QString("second.txt"));
    QCOMPARE(data.committedFiles.at(1).first,
             FileStates(ModifiedFile | StagedFile));
}

void GitTest::testAmendCommittedFileToggle()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());

    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto run = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments, RunFlag::NoOutput);
    };
    const auto ok = [&](const QStringList &arguments) {
        return run(arguments).result() == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(ok({"init", "-b", "main", "."}));
    QVERIFY(ok({"config", "user.name", "Amend Test"}));
    QVERIFY(ok({"config", "user.email", "amend@example.invalid"}));
    QVERIFY(ok({"config", "commit.gpgsign", "false"}));
    const FilePath file = repo / "file.txt";
    const QByteArray context = QByteArray("context\n").repeated(15);
    const QByteArray base = "old first\n" + context + "old last\n";
    const QByteArray head = "new first\n" + context + "new last\n";
    QVERIFY(file.writeFileContents(base));
    QVERIFY(ok({"add", "file.txt"}));
    QVERIFY(ok({"commit", "-m", "Base"}));
    QVERIFY(file.writeFileContents(head));
    QVERIFY(ok({"commit", "-am", "Content to amend"}));

    auto data = gitClient().getCommitData(AmendCommit, repo);
    QVERIFY_RESULT(data);
    gitClient().populateCommittedFiles(*data);
    GitSubmitEditor editor;
    editor.setCommitData(*data);
    editor.updateFileModel();

    auto *includeButton = editor.widget()->findChild<QAbstractButton *>(
        "includeAlreadyCommittedFilesCheckBox");
    QVERIFY(includeButton);
    QCOMPARE(editor.fileModel()->rowCount(), 0);
    includeButton->click();
    QVERIFY(!includeButton->isEnabled());
    QVERIFY(!editor.amendIndex());
    QTRY_VERIFY(editor.amendIndex());
    QCOMPARE(editor.fileModel()->rowCount(), 1);
    QVERIFY(editor.fileModel()->checked(0));

    const auto realIndex = editor.amendIndex()->realPath.fileContents();
    QVERIFY_RESULT(realIndex);
    editor.diffSelectedRows({0});
    auto *diffEditor = EditorManager::currentEditor();
    QVERIFY(diffEditor);
    QVERIFY(diffEditor != &editor);
    const auto closeDiff = qScopeGuard([&] {
        EditorManager::closeDocuments({diffEditor->document()}, false);
    });
    TextEditorWidget *pane = nullptr;
    const auto findHunk = [&] {
        for (auto *edit : diffEditor->widget()->findChildren<TextEditorWidget *>()) {
            if (edit->isVisible() && !edit->document()->find("new first").isNull())
                return edit;
        }
        return static_cast<TextEditorWidget *>(nullptr);
    };
    QTRY_VERIFY((pane = findHunk()));
    const QTextCursor cursor = pane->document()->find("new first");
    pane->setTextCursor(cursor);
    const QPoint position = pane->cursorRect().center();
    QSignalSpy repositoryChanged(versionControl(), &IVersionControl::repositoryChanged);
    bool triggered = false;
    QTimer::singleShot(0, pane, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (action->text() == "Unstage Chunk" && action->isEnabled() && action->isVisible()) {
                action->trigger();
                triggered = true;
                break;
            }
        }
        menu->close();
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, position,
                            pane->viewport()->mapToGlobal(position));
    QCoreApplication::sendEvent(pane->viewport(), &event);
    QVERIFY(triggered);
    const auto candidate = gitClient().runWithIndex(
        repo, editor.amendIndex()->path, {"show", ":file.txt"});
    QCOMPARE(candidate.rawStdOut(), QByteArray("old first\n") + context + "new last\n");
    QCOMPARE(editor.amendIndex()->realPath.fileContents().value_or(QByteArray()), *realIndex);
    QTRY_COMPARE(editor.fileModel()->rowCount(), 2);
    QVERIFY(repositoryChanged.isEmpty());

    const FilePath untracked = repo / "notes.txt";
    QVERIFY(untracked.writeFileContents("Untracked notes\n"));
    const int untrackedRow = editor.fileModel()->rowCount();
    // Supply the row the submit editor would show for a file in an open project.
    editor.fileModel()->addFile(untracked.fileName(), {}, Unchecked, int(UntrackedFile));
    editor.diffSelectedRows({untrackedRow});
    auto *sourceEditor = EditorManager::currentEditor();
    QVERIFY(sourceEditor && sourceEditor->document()->filePath() == untracked);
    const auto closeSource = qScopeGuard([&] {
        EditorManager::closeEditors({sourceEditor}, false);
    });

    const FilePath message = repo / "amend-message";
    QVERIFY(message.writeFileContents("Keep the last change\n"));
    QVERIFY(gitClient().addAndCommit(repo, {}, AmendCommit, data->amendHash, message,
                                    editor.fileModel(), editor.amendIndex()));
    QCOMPARE(run({"show", "HEAD:file.txt"}).rawStdOut(),
             QByteArray("old first\n") + context + "new last\n");
    QCOMPARE(file.fileContents().value_or(QByteArray()), head);
    const auto trackedNotes = run({"ls-files", "--", untracked.fileName()});
    QCOMPARE(trackedNotes.result(), ProcessResult::FinishedWithSuccess);
    QVERIFY(trackedNotes.rawStdOut().isEmpty());
}

void GitTest::testAmendExcludeCommittedFile_data()
{
    QTest::addColumn<QString>("scenario");
    QTest::newRow("root") << QString("root");
    QTest::newRow("merge") << QString("merge");
    QTest::newRow("external index change") << QString("staged");
    QTest::newRow("index metadata rewrite") << QString("metadata");
    QTest::newRow("commit rejected") << QString("rejected");
}

void GitTest::testAmendExcludeCommittedFile()
{
    QFETCH(QString, scenario);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repo = FilePath::fromString(directory.path());
    const auto git = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments, RunFlag::NoOutput);
    };
    const auto succeeds = [&](const QStringList &arguments) {
        return git(arguments).result() == ProcessResult::FinishedWithSuccess;
    };

    QVERIFY(succeeds({"init", "-b", "main", "."}));
    QVERIFY(succeeds({"config", "user.name", "test"}));
    QVERIFY(succeeds({"config", "user.email", "test@example.invalid"}));
    QVERIFY(succeeds({"config", "commit.gpgsign", "false"}));

    const QString file = "[f].txt";
    const QString other = "f.txt";
    if (scenario != "root") {
        QVERIFY((repo / file).writeFileContents("parent\n"));
        QVERIFY(succeeds({"add", "."}));
        QVERIFY(succeeds({"commit", "-m", "parent"}));
    }
    if (scenario == "merge")
        QVERIFY(succeeds({"checkout", "-b", "side"}));

    QVERIFY((repo / file).writeFileContents("committed\n"));
    QVERIFY((repo / other).writeFileContents("another committed file\n"));
    QVERIFY(succeeds({"add", "."}));
    QVERIFY(succeeds({"commit", "-m", "commit to amend"}));
    if (scenario == "merge") {
        QVERIFY(succeeds({"checkout", "main"}));
        QVERIFY(succeeds({"merge", "--no-ff", "-m", "merge to amend", "side"}));
    }

    if (scenario == "rejected") {
        QVERIFY(succeeds({"config", "commit.gpgsign", "true"}));
        QVERIFY(succeeds({"config", "gpg.format", "openpgp"}));
        QVERIFY(succeeds({"config", "gpg.program", "qtc-nonexistent-gpg-for-test"}));
    }

    Result<CommitData> data = gitClient().getCommitData(AmendCommit, repo);
    QVERIFY_RESULT(data);
    gitClient().populateCommittedFiles(*data);
    QVERIFY(Utils::anyOf(data->committedFiles, [&](const CommitData::StateFilePair &entry) {
        return entry.second == file;
    }));
    SubmitFileModel model;
    for (const auto &[state, path] : data->committedFiles)
        model.addFile(path, {}, path == file ? Unchecked : Checked, state.toInt());

    QVERIFY((repo / other).writeFileContents("another staged change\n"));
    QVERIFY(succeeds({"add", "--", other}));
    const auto index = gitClient().createAmendIndex(
        repo, data->amendHash, FilePath::fromString(directory.filePath("amend-index")));
    QVERIFY_RESULT(index);
    if (scenario == "staged") {
        QVERIFY((repo / file).writeFileContents("staged only\n"));
        QVERIFY(succeeds({"--literal-pathspecs", "add", "--", file}));
    }
    if (scenario == "metadata") {
        const auto indexFile = repo / ".git/index";
        const auto beforeRewrite = indexFile.fileContents();
        QVERIFY_RESULT(beforeRewrite);
        const QByteArray entries = git({"ls-files", "--stage", "-z"}).rawStdOut();
        QVERIFY(succeeds({"update-index", "--index-version", "4"}));
        const auto afterRewrite = indexFile.fileContents();
        QVERIFY_RESULT(afterRewrite);
        QVERIFY(*beforeRewrite != *afterRewrite);
        QCOMPARE(git({"ls-files", "--stage", "-z"}).rawStdOut(), entries);
    }
    QVERIFY((repo / file).writeFileContents("working tree\n"));
    const FilePath message = repo / "message.txt";
    QVERIFY(message.writeFileContents("Amended commit\n"));
    const QString before = git({"rev-parse", "HEAD"}).cleanedStdOut();
    const QByteArray indexBefore = git({"ls-files", "--stage", "-z"}).rawStdOut();
    const bool success = gitClient().addAndCommit(repo, {}, AmendCommit, data->amendHash,
                                                  message, &model, &*index);
    QCOMPARE((repo / file).fileContents().value_or(QByteArray()), QByteArray("working tree\n"));
    QVERIFY(!(repo / ".git/index.lock").exists());
    if (scenario == "staged" || scenario == "rejected") {
        QVERIFY(!success);
        QCOMPARE(git({"rev-parse", "HEAD"}).cleanedStdOut(), before);
        QCOMPARE(git({"ls-files", "--stage", "-z"}).rawStdOut(), indexBefore);
        return;
    }

    QVERIFY(success);
    QVERIFY(git({"rev-parse", "HEAD"}).cleanedStdOut() != before);
    if (scenario == "root")
        QVERIFY(!succeeds({"cat-file", "-e", "HEAD:" + file}));
    else
        QCOMPARE(git({"show", "HEAD:" + file}).rawStdOut(), QByteArray("parent\n"));
    QCOMPARE(git({"show", "HEAD:" + other}).rawStdOut(), QByteArray("another staged change\n"));
    QVERIFY(git({"diff", "--cached", "--name-only"}).rawStdOut().isEmpty());
}

void GitTest::testDiffFileResolving_data()
{
    QTest::addColumn<QByteArray>("header");
    QTest::addColumn<QByteArray>("fileName");

    QTest::newRow("New") << QByteArray(
            "diff --git a/src/plugins/git/giteditor.cpp b/src/plugins/git/giteditor.cpp\n"
            "new file mode 100644\n"
            "index 0000000..40997ff\n"
            "--- /dev/null\n"
            "+++ b/src/plugins/git/giteditor.cpp\n"
            "@@ -0,0 +1,281 @@\n\n")
        << QByteArray("src/plugins/git/giteditor.cpp");
    QTest::newRow("Deleted") << QByteArray(
            "diff --git a/src/plugins/git/giteditor.cpp b/src/plugins/git/giteditor.cpp\n"
            "deleted file mode 100644\n"
            "index 40997ff..0000000\n"
            "--- a/src/plugins/git/giteditor.cpp\n"
            "+++ /dev/null\n"
            "@@ -1,281 +0,0 @@\n\n")
        << QByteArray("src/plugins/git/giteditor.cpp");
    QTest::newRow("Normal") << QByteArray(
            "diff --git a/src/plugins/git/giteditor.cpp b/src/plugins/git/giteditor.cpp\n"
            "index 69e0b52..8fc974d 100644\n"
            "--- a/src/plugins/git/giteditor.cpp\n"
            "+++ b/src/plugins/git/giteditor.cpp\n"
            "@@ -49,6 +49,8 @@\n\n")
        << QByteArray("src/plugins/git/giteditor.cpp");
}

void GitTest::testDiffFileResolving()
{
    VcsBaseEditorWidget::testDiffFileResolving(dd->commitTextEditorFactory);
}

void GitTest::testShowDiffAlgorithms()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    QVERIFY((repo / "file.txt").writeFileContents("original\n"));
    QVERIFY(runGit({"add", "file.txt"}));
    QVERIFY(runGit({"commit", "-m", "initial"}));
    QVERIFY((repo / "file.txt").writeFileContents("changed\n"));
    QVERIFY(runGit({"commit", "-am", "change"}));

    QtcSettings *settings = ICore::settings();
    const Key algorithmKey("DiffEditor/DiffAlgorithm");
    const bool hadAlgorithm = settings->contains(algorithmKey);
    const QVariant previousAlgorithm = settings->value(algorithmKey);
    settings->setValue(algorithmKey, "patience");
    QPointer<IDocument> document;
    const QScopeGuard cleanup([&] {
        if (document)
            EditorManager::closeDocuments({document}, false);
        if (hadAlgorithm)
            settings->setValue(algorithmKey, previousAlgorithm);
        else
            settings->remove(algorithmKey);
    });

    VcsOutputWindow::instance()->clearContents();
    gitClient().show(repo, "HEAD");
    IEditor *editor = EditorManager::currentEditor();
    QVERIFY(editor);
    document = editor->document();
    auto comboBox = editor->toolBar()->findChild<QComboBox *>("DiffEditorAlgorithmComboBox");
    QVERIFY(comboBox);
    QCOMPARE(comboBox->currentText(), QString("Patience"));
    QSignalSpy reloaded(document, &IDocument::reloadFinished);
    QTRY_VERIFY(!reloaded.isEmpty());
    QVERIFY(reloaded.last().first().toBool());

    QVERIFY(comboBox->isVisible());
    QCOMPARE(comboBox->currentText(), QString("Patience"));
    const auto output = [] {
        return VcsOutputWindow::instance()->outputWindows().first()->toPlainText();
    };
    QVERIFY(output().contains("--patience"));
    const auto selectAlgorithm = [&](const QString &name) {
        VcsOutputWindow::instance()->clearContents();
        reloaded.clear();
        comboBox->setCurrentIndex(comboBox->findText(name));
    };

    selectAlgorithm("Default");
    QTRY_VERIFY(!reloaded.isEmpty());
    QVERIFY(reloaded.last().first().toBool());
    QVERIFY(!output().contains("--patience"));
    QVERIFY(!output().contains("--histogram"));
    QVERIFY(!output().contains("--diff-algorithm=myers"));
    QCOMPARE(settings->value(algorithmKey).toString(), QString("default"));
    selectAlgorithm("Myers");
    QTRY_VERIFY(!reloaded.isEmpty());
    QVERIFY(reloaded.last().first().toBool());
    QVERIFY(output().contains("--diff-algorithm=myers"));
    QVERIFY(!output().contains("--patience"));
    QVERIFY(!output().contains("--histogram"));

    selectAlgorithm("Histogram");
    QTRY_VERIFY(!reloaded.isEmpty());
    QVERIFY(reloaded.last().first().toBool());
    QVERIFY(output().contains("--histogram"));
    QVERIFY(!output().contains("--patience"));
    QVERIFY(EditorManager::closeDocuments({document}, false));
    document = nullptr;
    VcsOutputWindow::instance()->clearContents();
    gitClient().show(repo, "HEAD");
    editor = EditorManager::currentEditor();
    QVERIFY(editor);
    document = editor->document();
    QSignalSpy reopened(document, &IDocument::reloadFinished);
    QTRY_VERIFY(!reopened.isEmpty());
    QVERIFY(reopened.last().first().toBool());
    QVERIFY(output().contains("--histogram"));
    comboBox = editor->toolBar()->findChild<QComboBox *>("DiffEditorAlgorithmComboBox");
    QVERIFY(comboBox);
    QCOMPARE(comboBox->currentText(), QString("Histogram"));
}

void GitTest::testRebaseAction()
{
    auto editor = qobject_cast<VcsBaseEditor *>(dd->rebaseEditorFactory.createEditor());
    QVERIFY(editor);
    const QScopeGuard deleteEditor([editor] { delete editor; });
    auto widget = qobject_cast<GitEditorWidget *>(editor->editorWidget());
    QVERIFY(widget);
    widget->setReadOnly(false);
    widget->show();
    widget->setFocus();

    const auto setCursor = [widget](int position) {
        QTextCursor cursor(widget->document());
        cursor.setPosition(position);
        widget->setMultiTextCursor(MultiTextCursor({cursor}));
    };
    const auto setSelection = [widget](int start, int end) {
        QTextCursor cursor(widget->document());
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        widget->setMultiTextCursor(MultiTextCursor({cursor}));
    };
    const auto setReversedSelection = [widget](int start, int end) {
        QTextCursor cursor(widget->document());
        cursor.setPosition(end);
        cursor.setPosition(start, QTextCursor::KeepAnchor);
        widget->setMultiTextCursor(MultiTextCursor({cursor}));
    };
    const auto press = [widget](Qt::Key key, const QString &text) {
        QKeyEvent event(QEvent::KeyPress, key, {}, text);
        QCoreApplication::sendEvent(widget, &event);
    };

    const QString todo = "pick abc\nreword def\nsquash ghi\n";

    // Replace one action at a single cursor.
    widget->setPlainText(todo);
    setCursor(0);
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "edit abc\nreword def\nsquash ghi\n");

    // Replace actions on several complete lines.
    widget->setPlainText(todo);
    setSelection(0, todo.indexOf("squash"));
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "edit abc\nedit def\nsquash ghi\n");

    // Replace actions in a reversed full-line selection.
    widget->setPlainText(todo);
    setReversedSelection(0, todo.indexOf("squash"));
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "edit abc\nedit def\nsquash ghi\n");

    // Replace every valid action line in the selection.
    widget->setPlainText(todo);
    const QTextBlock lastBlock = widget->document()->findBlockByNumber(2);
    setSelection(0, lastBlock.position() + lastBlock.text().size());
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "edit abc\nedit def\nedit ghi\n");

    // A partial-line selection uses normal editor replacement behavior.
    widget->setPlainText(todo);
    setSelection(1, todo.indexOf("squash"));
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "pesquash ghi\n");

    // A selection containing a comment uses normal editor replacement behavior.
    const QString todoWithComment = todo + "# comment\n";
    widget->setPlainText(todoWithComment);
    setSelection(0, todoWithComment.size() - 1);
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "e\n");

    // An unrelated key uses normal editor replacement behavior.
    widget->setPlainText(todo);
    setSelection(0, todo.indexOf("reword"));
    press(Qt::Key_Z, "z");
    QCOMPARE(widget->toPlainText(), "zreword def\nsquash ghi\n");

    // Keep deletion available for selected text.
    widget->setPlainText(todo);
    setSelection(0, todo.indexOf('\n'));
    press(Qt::Key_Delete, {});
    QCOMPARE(widget->toPlainText(), "\nreword def\nsquash ghi\n");

    // Keep backspace available for selected text.
    widget->setPlainText(todo);
    setSelection(0, todo.indexOf('\n'));
    press(Qt::Key_Backspace, {});
    QCOMPARE(widget->toPlainText(), "\nreword def\nsquash ghi\n");

    // Replace actions at independent cursors without a selection.
    widget->setPlainText(todo);
    QTextCursor firstCursor(widget->document());
    QTextCursor thirdCursor(widget->document());
    thirdCursor.setPosition(todo.indexOf("squash"));
    widget->setMultiTextCursor(MultiTextCursor({firstCursor, thirdCursor}));
    press(Qt::Key_E, "e");
    QCOMPARE(widget->toPlainText(), "edit abc\nreword def\nedit ghi\n");
}

void GitTest::testLogResolving()
{
    QByteArray data(
                "commit 50a6b54c03219ad74b9f3f839e0321be18daeaf6 (HEAD, origin/master)\n"
                "Merge: 3587b51 bc93ceb\n"
                "Author: Junio C Hamano <gitster@pobox.com>\n"
                "Date:   Fri Jan 25 12:53:31 2013 -0800\n"
                "\n"
                "   Merge branch 'for-junio' of git://bogomips.org/git-svn\n"
                "    \n"
                "    * 'for-junio' of git://bogomips.org/git-svn:\n"
                "      git-svn: Simplify calculation of GIT_DIR\n"
                "      git-svn: cleanup sprintf usage for uppercasing hex\n"
                "\n"
                "commit 3587b513bafd7a83d8c816ac1deed72b5e3a27e9\n"
                "Author: Junio C Hamano <gitster@pobox.com>\n"
                "Date:   Fri Jan 25 12:52:55 2013 -0800\n"
                "\n"
                "    Update draft release notes to 1.8.2\n"
                "    \n"
                "    Signed-off-by: Junio C Hamano <gitster@pobox.com>\n"
                );

    VcsBaseEditorWidget::testLogResolving(dd->logEditorFactory, data,
                            "50a6b54c - Merge branch 'for-junio' of git://bogomips.org/git-svn",
                            "3587b513 - Update draft release notes to 1.8.2");

    const QByteArray reflogData(
                "50a6b54 (HEAD -> feature, tag: v1.8.2) HEAD@{0}: commit: "
                "Update draft release notes to 1.8.2\n"
                "3587b51 HEAD@{1}: checkout: moving from master to feature");
    VcsBaseEditorWidget::testLogResolving(dd->reflogEditorFactory, reflogData,
                            "50a6b54 - (HEAD -> feature, tag: v1.8.2) HEAD@{0}: commit: "
                            "Update draft release notes to 1.8.2",
                            "3587b51 - HEAD@{1}: checkout: moving from master to feature");
}

void GitTest::testLargeLogOutput()
{
    auto *editor = qobject_cast<VcsBaseEditor *>(dd->logEditorFactory.createEditor());
    QVERIFY(editor);
    auto *widget = qobject_cast<GitEditorWidget *>(editor->editorWidget());
    QVERIFY(widget);

    const QString prefix(9999, 'x');
    const QString suffix(30000, 'y');
    const QString input = prefix + "\x1b[31mred\x1b[0m\n" + suffix;
    const QString expected = prefix + "red\n" + suffix;

    widget->setPlainText(input);
    QVERIFY(widget->document()->toPlainText().size() < expected.size());
    while (widget->m_logTimer.isActive()) {
        widget->m_logTimer.stop();
        widget->appendLogText();
    }
    QCOMPARE(widget->document()->toPlainText(), expected);

    QTextCursor cursor(widget->document());
    cursor.setPosition(prefix.size() + 1);
    QCOMPARE(cursor.charFormat().foreground().color(), QColor(170, 0, 0));

    widget->setPlainText(input);
    QVERIFY(widget->m_logTimer.isActive());
    widget->textDocument()->setPlainText("replacement");
    QVERIFY(!widget->m_logTimer.isActive());
    QVERIFY(widget->m_logText.isEmpty());
    QCOMPARE(widget->document()->toPlainText(), QString("replacement"));

    widget->m_logTimer.setInterval(1000);
    widget->setPlainText("short log");
    QCOMPARE(widget->m_logTimer.interval(), 10);
    delete editor;
}

void GitTest::testLinkBoundaries()
{
    VcsBaseEditorWidget::testLinkBoundaries(dd->logEditorFactory);
}

class RemoteTest {
public:
    RemoteTest() = default;
    explicit RemoteTest(const QString &url): m_url(url) {}

    inline RemoteTest &protocol(const QString &p) { m_protocol = p; return *this; }
    inline RemoteTest &userName(const QString &u) { m_userName = u; return *this; }
    inline RemoteTest &host(const QString &h) { m_host = h; return *this; }
    inline RemoteTest &port(quint16 p) { m_port = p; return *this; }
    inline RemoteTest &path(const QString &p) { m_path = p; return *this; }
    inline RemoteTest &isLocal(bool l) { m_isLocal = l; return *this; }
    inline RemoteTest &isValid(bool v) { m_isValid = v; return *this; }

    const QString m_url;
    QString m_protocol;
    QString m_userName;
    QString m_host;
    QString m_path;
    quint16 m_port = 0;
    bool    m_isLocal = false;
    bool    m_isValid = true;
};

} // Git::Internal

Q_DECLARE_METATYPE(Git::Internal::RemoteTest)

namespace Git::Internal {

void GitTest::testGitRemote_data()
{
    QTest::addColumn<RemoteTest>("rt");

    QTest::newRow("http-no-user")
            << RemoteTest("http://code.qt.io/qt-creator/qt-creator.git")
               .protocol("http")
               .host("code.qt.io")
               .path("/qt-creator/qt-creator.git");
    QTest::newRow("https-with-port")
            << RemoteTest("https://code.qt.io:80/qt-creator/qt-creator.git")
               .protocol("https")
               .host("code.qt.io")
               .port(80)
               .path("/qt-creator/qt-creator.git");
    QTest::newRow("invalid-port")
            << RemoteTest("https://code.qt.io:99999/qt-creator/qt-creator.git")
               .protocol("https")
               .host("code.qt.io")
               .path("/qt-creator/qt-creator.git")
               .isValid(false);
    QTest::newRow("ssh-user-foo")
            << RemoteTest("ssh://foo@codereview.qt-project.org:29418/qt-creator/qt-creator.git")
               .protocol("ssh")
               .userName("foo")
               .host("codereview.qt-project.org")
               .port(29418)
               .path("/qt-creator/qt-creator.git");
    QTest::newRow("ssh-github")
            << RemoteTest("git@github.com:qt-creator/qt-creator.git")
               .userName("git")
               .host("github.com")
               .path("qt-creator/qt-creator.git");
    QTest::newRow("local-file-protocol")
            << RemoteTest("file:///tmp/myrepo.git")
               .protocol("file")
               .path("/tmp/myrepo.git")
               .isLocal(true);
    QTest::newRow("local-absolute-path-unix")
            << RemoteTest("/tmp/myrepo.git")
               .protocol("file")
               .path("/tmp/myrepo.git")
               .isLocal(true);
    if (HostOsInfo::isWindowsHost()) {
        QTest::newRow("local-absolute-path-unix")
                << RemoteTest("c:/git/myrepo.git")
                   .protocol("file")
                   .path("c:/git/myrepo.git")
                   .isLocal(true);
    }
    QTest::newRow("local-relative-path-children")
            << RemoteTest("./git/myrepo.git")
               .protocol("file")
               .path("./git/myrepo.git")
               .isLocal(true);
    QTest::newRow("local-relative-path-parent")
            << RemoteTest("../myrepo.git")
               .protocol("file")
               .path("../myrepo.git")
               .isLocal(true);
}

void GitTest::testGitRemote()
{
    QFETCH(RemoteTest, rt);

    const GitRemote remote = GitRemote(rt.m_url);

    if (!rt.m_isLocal) {
        // local repositories must exist to be valid, so skip the test
        QCOMPARE(remote.isValid, rt.m_isValid);
    }

    QCOMPARE(remote.protocol, rt.m_protocol);
    QCOMPARE(remote.userName, rt.m_userName);
    QCOMPARE(remote.host,     rt.m_host);
    QCOMPARE(remote.port,     rt.m_port);
    QCOMPARE(remote.path,     rt.m_path);
}

void GitTest::testInlineDiffFile()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    const FilePath file = repo / "a%2Fb.txt";
    QVERIFY(file.writeFileContents("one\ntwo\nthree\n"));
    QVERIFY(runGit({"add", "a%2Fb.txt"}));
    QVERIFY(runGit({"commit", "-m", "initial"}));
    QVERIFY(file.writeFileContents("one\ntwo changed\nthree\n"));

    gitClient().inlineDiffFile(repo, "a%2Fb.txt");
    Core::IEditor *diffEditor = EditorManager::currentEditor();
    QVERIFY(diffEditor);
    QCOMPARE(diffEditor->document()->displayName(), QString("Diff a%2Fb.txt (Unstaged)"));
    TextEditor::TextEditorWidget *diffWidget = DiffEditor::inlineDiffEditorWidget(diffEditor);
    QVERIFY(diffWidget);
    QCOMPARE(diffWidget->findChildren<BaselineBlame *>().size(), 1);
    QPointer<BaselineBlame> baselineBlame = diffWidget->findChild<BaselineBlame *>();

    // Reopening reuses the editor and must not attach another blame controller.
    gitClient().inlineDiffFile(repo, "a%2Fb.txt");
    QCOMPARE(EditorManager::currentEditor(), diffEditor);
    QCOMPARE(diffWidget->findChildren<BaselineBlame *>().size(), 1);

    // the index baseline offers stage and revert buttons per hunk
    QList<QAbstractButton *> buttons;
    QTRY_VERIFY((buttons = diffWidget->findChildren<QAbstractButton *>(),
                 buttons.size() == 2));
    QVERIFY(!buttons.first()->icon().isNull());
    QVERIFY(!buttons.last()->icon().isNull());

    // staging the hunk moves the change to the index and empties the diff
    buttons.first()->click();
    QTRY_VERIFY(diffWidget->findChildren<QAbstractButton *>().isEmpty());
    QTRY_VERIFY(gitClient().vcsSynchronousExec(repo, {"diff", "--cached"})
                    .cleanedStdOut().contains("+two changed"));

    // staging also works from a diff against another revision: it applies
    // the editor's state of the hunk's lines to the index
    QTextCursor cursor(diffWidget->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText("four\n");
    gitClient().inlineDiffFileAgainst(repo, "a%2Fb.txt", "HEAD");
    QTRY_COMPARE(EditorManager::currentEditor()->document()->displayName(),
                 QString("Diff a%2Fb.txt (Unstaged vs. HEAD)"));
    // two hunks, but only the unstaged "four" gets buttons; the already
    // staged "two changed" offers no actions
    QTRY_VERIFY((buttons = diffWidget->findChildren<QAbstractButton *>(),
                 buttons.size() == 2));
    buttons.first()->click(); // stage button of the unstaged hunk
    QTRY_VERIFY(gitClient().vcsSynchronousExec(repo, {"diff", "--cached"})
                    .cleanedStdOut().contains("+four"));
    // afterwards nothing is unstaged, so no hunk offers actions anymore
    QTRY_VERIFY(diffWidget->findChildren<QAbstractButton *>().isEmpty());

    // staging a block that ends on a last line without trailing newline
    // needs "no newline at end of file" markers in the patch
    cursor.movePosition(QTextCursor::End);
    cursor.insertText("five");
    QTRY_VERIFY((buttons = diffWidget->findChildren<QAbstractButton *>(),
                 buttons.size() == 2));
    buttons.first()->click();
    QTRY_VERIFY(gitClient().vcsSynchronousExec(repo, {"diff", "--cached"})
                    .cleanedStdOut().contains("+five"));
    // ... also on the removal side, against index contents without newline
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(" and more");
    QTRY_VERIFY((buttons = diffWidget->findChildren<QAbstractButton *>(),
                 buttons.size() == 2));
    buttons.first()->click();
    QTRY_VERIFY(gitClient().vcsSynchronousExec(repo, {"diff", "--cached"})
                    .cleanedStdOut().contains("+five and more"));

    Core::IDocument *sourceDocument = Core::DocumentModel::documentForFilePath(file);
    QVERIFY(sourceDocument);
    cursor.movePosition(QTextCursor::Start);
    diffWidget->setTextCursor(cursor); // leave a blame timer pending while the editor closes
    QVERIFY(EditorManager::closeDocuments({sourceDocument}, false));
    QTRY_VERIFY(!baselineBlame);
}

void GitTest::testInlineDiffModePreference()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    const FilePath file = repo / "file.txt";
    QVERIFY(file.writeFileContents("base\n"));
    QVERIFY(runGit({"add", "file.txt"}));
    QVERIFY(runGit({"commit", "-m", "initial"}));
    QVERIFY(file.writeFileContents("changed\n"));

    const bool previousValue = settings().useInlineDiffEditor();
    const QScopeGuard restoreSetting([previousValue] {
        settings().useInlineDiffEditor.setValue(previousValue);
    });
    settings().useInlineDiffEditor.setValue(false);

    gitClient().inlineDiffFile(repo, "file.txt");
    QTRY_VERIFY(EditorManager::currentEditor());
    QVERIFY(!DiffEditor::inlineDiffEditorWidget(EditorManager::currentEditor()));

    gitClient().inlineDiffFileAgainst(repo, "file.txt", "HEAD");
    QTRY_VERIFY(EditorManager::currentEditor());
    QVERIFY(!DiffEditor::inlineDiffEditorWidget(EditorManager::currentEditor()));

    QVERIFY(runGit({"add", "file.txt"}));
    gitClient().inlineDiffStagedFile(repo, "file.txt");
    QTRY_VERIFY(EditorManager::currentEditor());
    QVERIFY(!DiffEditor::inlineDiffEditorWidget(EditorManager::currentEditor()));

    QVERIFY(runGit({"commit", "-m", "second"}));
    gitClient().inlineDiffRevisions(repo, file, "HEAD", "file.txt", "HEAD~", "file.txt");
    QTRY_VERIFY(EditorManager::currentEditor()->document()->displayName().contains("HEAD~"));
    QVERIFY(!DiffEditor::inlineDiffEditorWidget(EditorManager::currentEditor()));

    const auto editor = EditorManager::currentDocument();
    if (editor)
        EditorManager::closeDocuments({editor}, false);
}

// Builds a repo whose file.txt is left unmerged: "base" is committed first,
// then "local" on the current branch and "side" on the merged branch.
static void createConflictedRepo(const FilePath &repo, const QByteArray &local = "local\n",
                                 const QStringList &files = {"file.txt"},
                                 const QByteArray &commonSuffix = {})
{
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    for (const QString &file : files)
        QVERIFY((repo / file).writeFileContents("base\n" + commonSuffix));
    QVERIFY(runGit(QStringList{"add"} + files));
    QVERIFY(runGit({"commit", "-m", "initial"}));
    QVERIFY(runGit({"checkout", "-b", "side"}));
    for (const QString &file : files)
        QVERIFY((repo / file).writeFileContents("side\n" + commonSuffix));
    QVERIFY(runGit({"commit", "-am", "side"}));
    QVERIFY(runGit({"checkout", "-"}));
    for (const QString &file : files)
        QVERIFY((repo / file).writeFileContents(local + commonSuffix));
    QVERIFY(runGit({"commit", "-am", "local"}));
    QVERIFY(!runGit({"merge", "side"})); // conflicts
}

void GitTest::testInlineDiffConflictedFile()
{
    // conflicts are resolved in the normal text editor, so the inline diff of
    // an unmerged file shows the plain diff against "ours" with no conflict
    // resolution controls
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    createConflictedRepo(repo);
    const FilePath file = repo / "file.txt";

    gitClient().inlineDiffFile(repo, "file.txt");
    QTRY_COMPARE(EditorManager::currentEditor()->document()->displayName(),
                 QString("Diff file.txt (Unstaged)"));
    Core::IEditor *diffEditor = EditorManager::currentEditor();
    TextEditor::TextEditorWidget *diffWidget = DiffEditor::inlineDiffEditorWidget(diffEditor);
    QVERIFY(diffWidget);
    // an unmerged path has no stage 0; the diff compares against "ours" and
    // must not report an unavailable baseline
    QVERIFY(!diffEditor->document()->infoBar()->containsInfo(
        Utils::Id("DiffEditor.InlineDiff.BaselineError")));
    // the conflict markers differ from "ours", so a hunk with controls shows
    // up once the baseline arrived and the diff is computed
    QTRY_VERIFY(!diffWidget->findChildren<QAbstractButton *>().isEmpty());
    // ... but no conflict resolution controls: those belong to the normal
    // text editor, see testConflictedFileInTextEditor()
    QVERIFY(diffWidget
                ->findChildren<QLabel *>(
                    QLatin1StringView(TextEditor::MERGE_CONFLICT_CHOICES_OBJECT_NAME))
                .isEmpty());

    Core::IDocument *sourceDocument = Core::DocumentModel::documentForFilePath(file);
    QVERIFY(sourceDocument);
    QVERIFY(EditorManager::closeDocuments({sourceDocument}, false));
}

void GitTest::testConflictedFileInTextEditor()
{
    // opening a conflicted file gives a normal text editor with a row of
    // resolution links above each conflict
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    createConflictedRepo(repo);
    const FilePath file = repo / "file.txt";

    Core::IEditor *editor = EditorManager::openEditor(file);
    QVERIFY(editor);
    TextEditor::TextEditorWidget *widget = TextEditor::TextEditorWidget::fromEditor(editor);
    QVERIFY(widget);
    // the conflict scan is debounced, so the links only turn up in a moment
    const QString objectName = QLatin1StringView(TextEditor::MERGE_CONFLICT_CHOICES_OBJECT_NAME);
    QTRY_COMPARE(widget->findChildren<QLabel *>(objectName).size(), 1);

    QVERIFY(EditorManager::closeDocuments({editor->document()}, false));
}

void GitTest::testGraphModelRepositorySwitch()
{
    const auto createRepo = [](const FilePath &repo, const QString &subject) -> bool {
        const auto runGit = [repo](const QStringList &arguments) {
            return gitClient().vcsSynchronousExec(repo, arguments).result()
                   == ProcessResult::FinishedWithSuccess;
        };
        if (!runGit({"init", "."}) || !runGit({"config", "user.email", "test@test"})
            || !runGit({"config", "user.name", "test"})
            || !runGit({"config", "commit.gpgsign", "false"})) {
            return false;
        }
        const FilePath file = repo / "file.txt";
        if (!file.writeFileContents("one\n") || !runGit({"add", "file.txt"})
            || !runGit({"commit", "-m", "initial"})) {
            return false;
        }
        // The files of a root commit are only listed with --root, so the commit
        // the test expands is the second one.
        return bool(file.writeFileContents("one\ntwo\n"))
               && runGit({"commit", "-a", "-m", subject});
    };

    QTemporaryDir firstDir;
    QTemporaryDir secondDir;
    QVERIFY(firstDir.isValid());
    QVERIFY(secondDir.isValid());
    const FilePath first = FilePath::fromString(firstDir.path());
    const FilePath second = FilePath::fromString(secondDir.path());
    QVERIFY(createRepo(first, "first repository"));
    QVERIFY(createRepo(second, "second repository"));

    GitGraphModel model;
    model.refresh(first);
    QTRY_COMPARE(model.rowCount(), 2);

    // expanding a commit adds its changed files as child rows
    const QModelIndex commit = model.index(0, 0);
    QVERIFY(model.canFetchMore(commit));
    model.fetchMore(commit);
    QTRY_COMPARE(model.rowCount(commit), 1);

    // switching the repository must not drop those rows behind the view's back
    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
    model.refresh(second);
    QCOMPARE(resetSpy.count(), 1);
    QCOMPARE(model.rowCount(), 0);

    QTRY_COMPARE(model.rowCount(), 2);
    QCOMPARE(model.index(0, 0).data().toString(), QString("second repository"));

    // refreshing the same repository keeps the rows, and with them the state
    // the view holds for them
    model.refresh(second);
    QCOMPARE(resetSpy.count(), 1);
    QCOMPARE(model.rowCount(), 2);
}

void GitTest::testBranchModelDetachedHead_data()
{
    QTest::addColumn<QString>("remoteBranch");
    QTest::addColumn<int>("tagType");
    QTest::addColumn<bool>("showTags");
    QTest::newRow("origin") << QString("origin/21.0") << 0 << false;
    QTest::newRow("gerrit") << QString("gerrit/21.0") << 0 << false;
    QTest::newRow("lightweight-tag") << QString() << 1 << true;
    QTest::newRow("annotated-tag") << QString() << 2 << true;
    QTest::newRow("lightweight-tag-at-remote-tip") << QString("origin/21.0") << 1 << true;
    QTest::newRow("annotated-tag-at-remote-tip") << QString("gerrit/21.0") << 2 << true;
    QTest::newRow("hidden-tag-at-remote-tip") << QString("origin/21.0") << 1 << false;
    QTest::newRow("hidden-tag") << QString() << 2 << false;
}

void GitTest::testBranchModelDetachedHead()
{
    QFETCH(QString, remoteBranch);
    QFETCH(int, tagType);
    QFETCH(bool, showTags);
    const bool previousShowTags = settings().showTags();
    const QScopeGuard restoreShowTags([previousShowTags] {
        settings().showTags.setValue(previousShowTags);
    });
    settings().showTags.setValue(showTags);
    const QString remoteRef = "refs/remotes/" + remoteBranch;
    const QString tagName = "v21.0.0";
    const QString tagRef = "refs/tags/" + tagName;
    const bool tagSelected = tagType && showTags;
    const QString expectedName = tagSelected ? tagName
                                            : remoteBranch.isEmpty() ? QString("HEAD") : remoteBranch;

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "-b", "main"}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    QVERIFY(runGit({"config", "tag.gpgsign", "false"}));
    QVERIFY(runGit({"commit", "--allow-empty", "-m", "initial"}));
    if (!remoteBranch.isEmpty())
        QVERIFY(runGit({"update-ref", remoteRef, "HEAD"}));
    if (tagType == 1)
        QVERIFY(runGit({"tag", tagName}));
    else if (tagType == 2)
        QVERIFY(runGit({"tag", "-a", tagName, "-m", "release"}));

    BranchModel model;
    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
    const auto refresh = [&] {
        resetSpy.clear();
        model.refresh(repo);
        QTRY_VERIFY(!resetSpy.isEmpty() && model.currentBranch().isValid());
    };

    refresh();
    QCOMPARE(model.fullName(model.currentBranch()), QString("main"));
    QVERIFY(model.isLocal(model.currentBranch()));

    QVERIFY(runGit({"checkout", remoteBranch.isEmpty() ? tagRef : remoteRef}));
    refresh();
    QCOMPARE(model.fullName(model.currentBranch()), expectedName);
    QCOMPARE(model.isHead(model.currentBranch()), expectedName == "HEAD");
    QCOMPARE(model.isTag(model.currentBranch()), tagSelected);
    QVERIFY(!model.isLocal(model.currentBranch()));

    QVERIFY((repo / "untracked.txt").writeFileContents("untracked\n"));
    refresh();
    QCOMPARE(model.fullName(model.currentBranch()), expectedName);
    QCOMPARE(model.isTag(model.currentBranch()), tagSelected);

    QVERIFY(runGit({"commit", "--allow-empty", "-m", "detached commit"}));
    refresh();
    QVERIFY(model.isHead(model.currentBranch()));
    QCOMPARE(model.fullName(model.currentBranch()), QString("HEAD"));

    QVERIFY(runGit({"checkout", "main"}));
    if (!remoteBranch.isEmpty())
        QVERIFY(runGit({"update-ref", "-d", remoteRef}));
    if (tagType)
        QVERIFY(runGit({"tag", "-d", tagName}));
    QVERIFY(runGit({"checkout", "--detach", "main"}));
    refresh();
    QVERIFY(model.isHead(model.currentBranch()));
}

class CheckoutTestProject final : public ProjectExplorer::Project
{
public:
    explicit CheckoutTestProject(const FilePath &path) : Project("text/plain", path)
    {
        setType("Git.CheckoutTestProject");
        setDisplayName("Checkout test");
    }

    bool needsConfiguration() const final { return false; }

    using Project::fromMap;
};

void GitTest::testBranchModelCheckoutSelection_data()
{
    QTest::addColumn<QString>("selectedName");
    QTest::addColumn<bool>("withProject");
    for (const bool withProject : {false, true}) {
        const QByteArray suffix = withProject ? "-project" : "-no-project";
        QTest::newRow(QByteArray("gerrit" + suffix).constData())
            << QString("gerrit/main") << withProject;
        QTest::newRow(QByteArray("origin" + suffix).constData())
            << QString("origin/main") << withProject;
        QTest::newRow(QByteArray("lightweight-tag" + suffix).constData())
            << QString("a-release") << withProject;
        QTest::newRow(QByteArray("annotated-tag" + suffix).constData())
            << QString("z-release") << withProject;
    }
}

void GitTest::testBranchModelCheckoutSelection()
{
    QFETCH(QString, selectedName);
    QFETCH(bool, withProject);
    QtcSettings *userSettings = ICore::settings();
    const Key checkoutKey("Git.LastCheckoutRef");
    const Key promptKey("DoNotAskAgain/Git.CreateLocalBranchOnCheckout");
    const QVariant previousPrompt = userSettings->value(promptKey);
    const bool previousShowTags = settings().showTags();
    const QScopeGuard restoreSettings([=] {
        userSettings->setValueWithDefault(promptKey, previousPrompt);
        settings().showTags.setValue(previousShowTags);
    });
    userSettings->setValue(promptKey, true);
    settings().showTags.setValue(true);

    QTemporaryDir temporaryDir;
    QTemporaryDir otherTemporaryDir;
    QVERIFY(temporaryDir.isValid());
    QVERIFY(otherTemporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const FilePath otherRepo = FilePath::fromString(otherTemporaryDir.path());
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "-b", "main"}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    QVERIFY(runGit({"config", "tag.gpgsign", "false"}));
    QVERIFY(runGit({"commit", "--allow-empty", "-m", "initial"}));
    const QString initialHash
        = gitClient().vcsSynchronousExec(repo, {"rev-parse", "HEAD"}).cleanedStdOut().trimmed();
    QVERIFY(runGit({"remote", "add", "origin", repo.path()}));
    QVERIFY(runGit({"remote", "add", "gerrit", repo.path()}));
    QVERIFY(runGit({"update-ref", "refs/remotes/origin/main", "HEAD"}));
    QVERIFY(runGit({"update-ref", "refs/remotes/gerrit/main", "HEAD"}));
    QVERIFY(runGit({"tag", "a-release"}));
    QVERIFY(runGit({"tag", "-a", "z-release", "-m", "release"}));
    QVERIFY(runGit({"tag", "zz-release"}));
    QVERIFY(runGit({"clone", repo.path(), otherRepo.path()}));
    QCOMPARE(gitClient().vcsSynchronousExec(otherRepo, {"checkout", "--detach", "HEAD"}).result(),
             ProcessResult::FinishedWithSuccess);

    QPointer<CheckoutTestProject> project;
    const QPointer<ProjectExplorer::Project> previousStartupProject
        = ProjectExplorer::ProjectManager::startupProject();
    const QScopeGuard removeProject([&] {
        if (project)
            ProjectExplorer::ProjectManager::removeProject(project);
        if (previousStartupProject)
            ProjectExplorer::ProjectManager::setStartupProject(previousStartupProject);
    });
    if (withProject) {
        project = new CheckoutTestProject(repo / "checkout.creator");
        ProjectExplorer::ProjectManager::addProject(project);
    }

    BranchModel model;
    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
    const auto refresh = [&](const FilePath &directory) {
        resetSpy.clear();
        model.refresh(directory);
        QTRY_VERIFY(!resetSpy.isEmpty() && model.currentBranch().isValid());
    };
    const auto findRef = [&](const QString &name) {
        const QModelIndexList matches = model.match(
            model.index(0, 0), Qt::EditRole, name, 1, Qt::MatchExactly | Qt::MatchRecursive);
        return matches.isEmpty() ? QModelIndex() : matches.first();
    };
    refresh(repo);
    const QModelIndex selected = findRef(selectedName);
    QVERIFY(selected.isValid());
    const QString selectedRef = model.fullName(selected, true);
    const bool selectedTag = model.isTag(selected);
    const QString originalRefHash = gitClient().vcsSynchronousExec(
        repo, {"rev-parse", selectedRef}).cleanedStdOut().trimmed();

    bool done = false;
    ProcessResult result = ProcessResult::StartFailed;
    const auto onCheckoutDone = [&](const CommandResult &commandResult) {
        result = commandResult.result();
        done = true;
    };
    model.checkoutBranch(selected, onCheckoutDone);
    QTRY_VERIFY(done);
    QCOMPARE(result, ProcessResult::FinishedWithSuccess);
    QTRY_COMPARE(model.fullName(model.currentBranch()), selectedName);
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), selectedName);
    QCOMPARE(model.isTag(model.currentBranch()), selectedTag);

    if (withProject) {
        QCOMPARE(project->namedSettings(checkoutKey).toStringList(),
                 (QStringList{repo.toSettings().toString(), selectedRef, initialHash}));
        Store savedProject;
        project->toMap(savedProject);
        ProjectExplorer::ProjectManager::removeProject(project);
        project = new CheckoutTestProject(repo / "checkout.creator");
        QString error;
        QCOMPARE(project->fromMap(savedProject, &error), ProjectExplorer::Project::RestoreResult::Ok);
        ProjectExplorer::ProjectManager::addProject(project);
        QCOMPARE(project->namedSettings(checkoutKey).toStringList(),
                 (QStringList{repo.toSettings().toString(), selectedRef, initialHash}));
    }
    {
        BranchModel reopened;
        QSignalSpy reopenedSpy(&reopened, &QAbstractItemModel::modelReset);
        reopened.refresh(repo);
        QTRY_VERIFY(!reopenedSpy.isEmpty() && reopened.currentBranch().isValid());
        QCOMPARE(reopened.fullName(reopened.currentBranch()),
                 withProject ? selectedName : QString("zz-release"));
    }
    refresh(otherRepo);
    QCOMPARE(model.fullName(model.currentBranch()), QString("zz-release"));
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), selectedName);

    settings().showTags.setValue(false);
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()),
             selectedTag ? QString("origin/main") : selectedName);
    settings().showTags.setValue(true);
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), selectedName);

    const QString failedName = selectedName == "origin/main" ? "gerrit/main" : "origin/main";
    const QModelIndex failedIndex = findRef(failedName);
    QVERIFY(failedIndex.isValid());
    const QString failedRef = model.fullName(failedIndex, true);
    QVERIFY(runGit({"update-ref", "-d", failedRef}));
    done = false;
    model.checkoutBranch(failedIndex, onCheckoutDone);
    QTRY_VERIFY(done);
    QVERIFY(result != ProcessResult::FinishedWithSuccess);
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), selectedName);
    QVERIFY(runGit({"update-ref", failedRef, initialHash}));

    QVERIFY(runGit({"commit", "--allow-empty", "-m", "detached commit"}));
    const QString detachedHash
        = gitClient().vcsSynchronousExec(repo, {"rev-parse", "HEAD"}).cleanedStdOut().trimmed();
    refresh(repo);
    QVERIFY(model.isHead(model.currentBranch()));
    if (project)
        QVERIFY(project->namedSettings(checkoutKey).isNull());
    QVERIFY(runGit({"checkout", "--detach", initialHash}));
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), QString("zz-release"));
    done = false;
    model.checkoutBranch(findRef(selectedName), onCheckoutDone);
    QTRY_VERIFY(done);
    QCOMPARE(result, ProcessResult::FinishedWithSuccess);
    QVERIFY(runGit({"update-ref", selectedRef, detachedHash}));
    refresh(repo);
    QVERIFY(model.fullName(model.currentBranch(), true) != selectedRef);
    QVERIFY(runGit({"update-ref", "-d", selectedRef}));
    refresh(repo);
    QVERIFY(model.fullName(model.currentBranch(), true) != selectedRef);

    QVERIFY(runGit({"checkout", "main"}));
    QVERIFY(runGit({"update-ref", selectedRef, originalRefHash}));
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), QString("main"));
    if (project)
        QVERIFY(project->namedSettings(checkoutKey).isNull());
    QVERIFY(runGit({"checkout", "--detach", initialHash}));
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), QString("zz-release"));
    done = false;
    model.checkoutBranch(findRef(selectedName), onCheckoutDone);
    QTRY_VERIFY(done);
    QCOMPARE(result, ProcessResult::FinishedWithSuccess);
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), selectedName);
    done = false;
    model.checkoutBranch(findRef("main"), onCheckoutDone);
    QTRY_VERIFY(done);
    QCOMPARE(result, ProcessResult::FinishedWithSuccess);
    QVERIFY(runGit({"checkout", "--detach", initialHash}));
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()), QString("zz-release"));

    if (!selectedTag) {
        done = false;
        model.checkoutBranch(findRef(selectedName), onCheckoutDone);
        QTRY_VERIFY(done);
        QCOMPARE(result, ProcessResult::FinishedWithSuccess);
        refresh(repo);
        QCOMPARE(model.fullName(model.currentBranch()), selectedName);

        userSettings->setValue(promptKey, false);
        const auto acceptedBranchDialog = std::make_shared<bool>(false);
        const auto handledQuestion = GuiTest::onNextDialog([acceptedBranchDialog](QWidget *widget) {
            auto message = qobject_cast<QMessageBox *>(widget);
            QVERIFY(message);
            GuiTest::onNextDialog([acceptedBranchDialog](QWidget *widget) {
                auto dialog = qobject_cast<QDialog *>(widget);
                QVERIFY(dialog);
                auto nameEdit = dialog->findChild<QLineEdit *>();
                QVERIFY(nameEdit);
                nameEdit->setText("local-checkout");
                auto buttons = dialog->findChild<QDialogButtonBox *>();
                QVERIFY(buttons);
                QVERIFY(buttons->button(QDialogButtonBox::Ok)->isEnabled());
                buttons->button(QDialogButtonBox::Ok)->click();
                *acceptedBranchDialog = true;
            });
            message->button(QMessageBox::Yes)->click();
        });
        done = false;
        model.checkoutBranch(findRef(selectedName), onCheckoutDone);
        QTRY_VERIFY(done);
        QVERIFY(*handledQuestion);
        QVERIFY(*acceptedBranchDialog);
        QCOMPARE(result, ProcessResult::FinishedWithSuccess);
        QCOMPARE(gitClient().synchronousCurrentLocalBranch(repo), QString("local-checkout"));
        if (project)
            QVERIFY(project->namedSettings(checkoutKey).isNull());
        QVERIFY(runGit({"checkout", "--detach", initialHash}));
        refresh(repo);
        QCOMPARE(model.fullName(model.currentBranch()), QString("zz-release"));
    }

    userSettings->setValue(promptKey, true);
    auto transient = std::make_unique<BranchModel>();
    QSignalSpy transientSpy(transient.get(), &QAbstractItemModel::modelReset);
    transient->refresh(repo);
    QTRY_VERIFY(!transientSpy.isEmpty() && transient->currentBranch().isValid());
    const QModelIndexList matches = transient->match(
        transient->index(0, 0), Qt::EditRole, selectedName, 1,
        Qt::MatchExactly | Qt::MatchRecursive);
    QVERIFY(!matches.isEmpty());
    done = false;
    transient->checkoutBranch(matches.first(), onCheckoutDone);
    transient.reset();
    QTRY_VERIFY(done);
    QCOMPARE(result, ProcessResult::FinishedWithSuccess);
    refresh(repo);
    QCOMPARE(model.fullName(model.currentBranch()),
             withProject ? selectedName : QString("zz-release"));
}

void GitTest::testWorkingDirectoryForShow()
{
    const auto runGit = [](const FilePath &directory, const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(directory, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };

    QTemporaryDir temporaryDir;
    QTemporaryDir submoduleSourceDir;
    QTemporaryDir unrelatedDir;
    QTemporaryDir repoToolDir;
    QVERIFY(temporaryDir.isValid());
    QVERIFY(submoduleSourceDir.isValid());
    QVERIFY(unrelatedDir.isValid());
    QVERIFY(repoToolDir.isValid());

    const FilePath repository = FilePath::fromString(temporaryDir.path()).canonicalPath();
    const FilePath submoduleSource = FilePath::fromString(submoduleSourceDir.path()).canonicalPath();
    QVERIFY(runGit(submoduleSource, {"init", "."}));
    QVERIFY(runGit(submoduleSource, {"config", "user.email", "test@test"}));
    QVERIFY(runGit(submoduleSource, {"config", "user.name", "test"}));
    QVERIFY(runGit(submoduleSource, {"config", "commit.gpgsign", "false"}));
    QVERIFY((submoduleSource / "file.txt").writeFileContents("submodule\n"));
    QVERIFY(runGit(submoduleSource, {"add", "file.txt"}));
    QVERIFY(runGit(submoduleSource, {"commit", "-m", "initial"}));

    QVERIFY(runGit(repository, {"init", "."}));
    QVERIFY(runGit(repository, {"-c", "protocol.file.allow=always", "submodule", "add",
                                submoduleSource.toUrlishString(), "submodule"}));

    const FilePath sourceDirectory = repository / "src";
    QVERIFY(sourceDirectory.ensureWritableDir());
    const FilePath unrelatedRebaseApply = FilePath::fromString(unrelatedDir.path())
                                          / "rebase-apply";
    const FilePath unrelatedRebaseMerge = FilePath::fromString(unrelatedDir.path())
                                          / "rebase-merge";
    const FilePath rebaseDirectory = repository / ".git/rebase-merge";
    const FilePath submoduleRebaseDirectory = repository / ".git/modules/submodule/rebase-merge";
    QVERIFY(unrelatedRebaseApply.ensureWritableDir());
    QVERIFY(unrelatedRebaseMerge.ensureWritableDir());
    QVERIFY(rebaseDirectory.ensureWritableDir());
    QVERIFY(submoduleRebaseDirectory.ensureWritableDir());

    const FilePath unrelatedPath = FilePath::fromString(unrelatedDir.path()).canonicalPath();
    const FilePath repoToolRoot = FilePath::fromString(repoToolDir.path()).canonicalPath();
    const FilePath repoToolMetadata = repoToolRoot
                                      / ".repo/projects/sources/meta-qt5.git";
    const FilePath repoToolRebaseApply = repoToolMetadata / "rebase-apply";
    const FilePath repoToolRebaseMerge = repoToolMetadata / "rebase-merge";
    const FilePath repoToolWorktree = repoToolRoot / "sources/meta-qt5";
    QVERIFY(repoToolMetadata.parentDir().ensureWritableDir());
    QVERIFY(repoToolWorktree.ensureWritableDir());
    QVERIFY(runGit(repoToolWorktree, {"init", "--separate-git-dir",
                                      repoToolMetadata.nativePath(), "."}));
    QVERIFY(repoToolRebaseApply.ensureWritableDir());
    QVERIFY(repoToolRebaseMerge.ensureWritableDir());
    QVERIFY(!runGit(repoToolRebaseApply, {"rev-parse", "--show-toplevel"}));
    QVERIFY(!runGit(repoToolRebaseMerge, {"rev-parse", "--show-toplevel"}));
    QVERIFY(runGit(repoToolWorktree, {"rev-parse", "--show-toplevel"}));

    const auto verifyWorkingDirectory = [](const FilePath &source, const FilePath &expected) {
        QCOMPARE(gitClient().workingDirectoryForShow(source), expected);
    };

    // A normal repository resolves to its worktree.
    verifyWorkingDirectory(sourceDirectory,          repository);
    verifyWorkingDirectory(rebaseDirectory,          repository);
    verifyWorkingDirectory(submoduleRebaseDirectory, repository / "submodule");

    // Non-Git directories, including rebase directories, remain unchanged.
    verifyWorkingDirectory(unrelatedPath,             unrelatedPath);
    verifyWorkingDirectory(unrelatedRebaseApply,      unrelatedRebaseApply);
    verifyWorkingDirectory(unrelatedRebaseMerge,      unrelatedRebaseMerge);

    // Android's repo-tool metadata maps back to the corresponding worktree.
    verifyWorkingDirectory(repoToolRebaseApply,       repoToolWorktree);
    verifyWorkingDirectory(repoToolRebaseMerge,       repoToolWorktree);

    // The repo-tool mapping is restricted to rebase directories.
    verifyWorkingDirectory(repoToolMetadata,          repoToolMetadata);
}

void GitTest::testRevisionFilenameCollision()
{
    const auto runGit = [](const FilePath &directory, const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(directory, arguments).result()
        == ProcessResult::FinishedWithSuccess;
    };

    QTemporaryDir temporaryDirectory;
    QVERIFY(temporaryDirectory.isValid());
    const FilePath repository = FilePath::fromString(temporaryDirectory.path());
    QVERIFY(runGit(repository, {"init", "."}));
    QVERIFY(runGit(repository, {"config", "user.email", "test@test"}));
    QVERIFY(runGit(repository, {"config", "user.name", "test"}));
    QVERIFY(runGit(repository, {"config", "commit.gpgsign", "false"}));
    const FilePath ordinaryFile = repository / "ordinary.txt";
    QVERIFY(ordinaryFile.writeFileContents("content\n"));
    QVERIFY(runGit(repository, {"add", ordinaryFile.fileName()}));
    QVERIFY(runGit(repository, {"commit", "-m", "initial"}));

    const QString revision = gitClient()
                                  .vcsSynchronousExec(repository, {"rev-parse", "HEAD"})
                                  .cleanedStdOut()
                                  .trimmed();
    QVERIFY(revision.size() >= 8);
    const QString filename = revision.left(8);
    const FilePath collidingFile = repository / filename;
    QVERIFY(collidingFile.writeFileContents("not a revision\n"));
    QVERIFY(runGit(repository, {"add", filename}));
    QVERIFY(runGit(repository, {"commit", "-m", "add colliding file"}));

    VcsOutputLineParser parser;
    QVERIFY(!parser.handleFileLink(repository, filename));
    QVERIFY(!Core::DocumentModel::documentForFilePath(collidingFile));
    QVERIFY(parser.handleVcsLink(repository, filename));
    QVERIFY(!Core::DocumentModel::documentForFilePath(collidingFile));
}

void GitTest::testShowMergeParents_data()
{
    QTest::addColumn<bool>("octopus");
    QTest::newRow("two-parents") << false;
    QTest::newRow("three-parents") << true;
}

void GitTest::testShowMergeParents()
{
    QFETCH(bool, octopus);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path()).canonicalPath();
    const auto runGit = [&repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "-b", "main"}));
    QVERIFY(runGit({"config", "user.name", "Merge Tester"}));
    QVERIFY(runGit({"config", "user.email", "merge@test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    QVERIFY(runGit({"commit", "--allow-empty", "-m", "Base"}));
    QVERIFY(runGit({"tag", "-a", "v1", "-m", "Initial release"}));
    QVERIFY(runGit({"checkout", "-b", "feature"}));
    QVERIFY((repository / "feature.txt").writeFileContents("feature contribution\n"));
    QVERIFY(runGit({"add", "feature.txt"}));
    QVERIFY(runGit({"commit", "-m", "Feature"}));
    if (octopus) {
        QVERIFY(runGit({"checkout", "-b", "another", "main"}));
        QVERIFY((repository / "another.txt").writeFileContents("another contribution\n"));
        QVERIFY(runGit({"add", "another.txt"}));
        QVERIFY(runGit({"commit", "-m", "Another feature"}));
    }
    QVERIFY(runGit({"checkout", "main"}));
    QVERIFY((repository / "main.txt").writeFileContents("main contribution\n"));
    QVERIFY(runGit({"add", "main.txt"}));
    QVERIFY(runGit({"commit", "-m", "Main"}));
    QStringList mergeArgs{"merge", "--no-ff", "-m", "Merge feature", "feature"};
    if (octopus)
        mergeArgs.append("another");
    QVERIFY(runGit(mergeArgs));

    const QString revision = gitClient().vcsSynchronousExec(repository, {"rev-parse", "HEAD"})
                                 .cleanedStdOut().trimmed();
    QVERIFY(!revision.isEmpty());
    gitClient().show(repository, revision);
    IEditor *editor = EditorManager::currentEditor();
    QVERIFY(editor && editor->document()->displayName().startsWith("Git Show"));
    const QScopeGuard closeEditor([editor] { EditorManager::closeEditors({editor}, false); });

    QSignalSpy reloadFinished(editor->document(), &IDocument::reloadFinished);
    QComboBox *selector = nullptr;
    QTRY_VERIFY((selector = editor->toolBar()->findChild<QComboBox *>("GitShowMergeParent")));
    QTRY_COMPARE(selector->count(), octopus ? 3 : 2);
    QCOMPARE(selector->currentIndex(), 0);
    const auto containsLine = [editor](const QString &line) {
        for (const auto *widget : editor->widget()->findChildren<TextEditorWidget *>()) {
            if (widget->toPlainText().contains(line))
                return true;
        }
        return false;
    };
    QTRY_VERIFY(containsLine("feature contribution"));
    QVERIFY(!containsLine("main contribution"));
    QTRY_COMPARE(reloadFinished.size(), 1);
    QTRY_VERIFY(containsLine("Follows: v1"));
    const auto metadataQueryCounts = [] {
        const QString output = VcsOutputWindow::instance()->outputWindows().constFirst()->toPlainText();
        return QList<qsizetype>{output.count("--contains"), output.count("--abbrev=0"),
                                output.count("--parents")};
    };
    const auto initialQueryCounts = metadataQueryCounts();
    QVERIFY(Utils::allOf(initialQueryCounts, [](qsizetype count) { return count > 0; }));
    QVERIFY(selector->isEnabled());
    selector->setCurrentIndex(1);
    QVERIFY(!selector->isEnabled());
    QTRY_VERIFY(selector->isEnabled());
    QTRY_VERIFY(containsLine("main contribution"));
    QVERIFY(!containsLine("feature contribution"));
    if (octopus) {
        selector->setCurrentIndex(2);
        QTRY_VERIFY(selector->isEnabled());
        QTRY_VERIFY(containsLine("feature contribution"));
        QVERIFY(!containsLine("another contribution"));
    }
    selector->setCurrentIndex(0);
    QTRY_VERIFY(selector->isEnabled());
    QTRY_VERIFY(containsLine(octopus ? "another contribution" : "feature contribution"));
    QVERIFY(!containsLine("main contribution"));
    QVERIFY(containsLine("Follows: v1"));
    QCOMPARE(metadataQueryCounts(), initialQueryCounts);

    gitClient().show(repository, "v1");
    IEditor *tagEditor = EditorManager::currentEditor();
    QVERIFY(tagEditor && tagEditor != editor);
    const QScopeGuard closeTagEditor([tagEditor] {
        EditorManager::closeEditors({tagEditor}, false);
    });
    QSignalSpy tagReloadFinished(tagEditor->document(), &IDocument::reloadFinished);
    QTRY_COMPARE(tagReloadFinished.size(), 1);
    QVERIFY(tagReloadFinished.first().first().toBool());
    QVERIFY(Utils::anyOf(tagEditor->widget()->findChildren<TextEditorWidget *>(),
                         [](const TextEditorWidget *widget) {
        return widget->toPlainText().contains("Initial release");
    }));
    QComboBox *tagSelector = tagEditor->toolBar()->findChild<QComboBox *>("GitShowMergeParent");
    QVERIFY(tagSelector);
    QVERIFY(!tagSelector->isVisible());
}

void GitTest::testBlameSyntaxHighlighting()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path()).canonicalPath();
    const auto runGit = [&repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.name", "Blame Tester (QA)"}));
    QVERIFY(runGit({"config", "user.email", "blame@test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    const QByteArray source = "/* open\n\n   return deadbeef is a comment */\n\treturn 42;\n";
    const QString cppName = "source.cpp";
    const QString unknownName = "source.qtc-unknown-blame-syntax";
    QVERIFY((repository / cppName).writeFileContents(source));
    QVERIFY((repository / unknownName).writeFileContents(source));
    QVERIFY(runGit({"add", "--", cppName, unknownName}));
    QVERIFY(runGit({"commit", "--date=2020-01-01T00:00:00+0000", "-m", "Initial source"}));
    QVERIFY((repository / cppName).writeFileContents(
        "/* open\nint middle = 1;\n   return deadbeef is a comment */\n\treturn 42;\n"));
    QVERIFY(runGit({"add", "--", cppName}));
    QVERIFY(runGit({"commit", "--date=2022-01-01T00:00:00+0000", "-m", "Middle source"}));
    QVERIFY((repository / cppName).writeFileContents(
        "/* open\nint middle = 1;\n   return deadbeef is a comment */\n\treturn 43;\n"));
    QVERIFY(runGit({"add", "--", cppName}));
    QVERIFY(runGit({"commit", "--date=2024-01-01T00:00:00+0000", "-m", "Newest source"}));

    auto &setting = settings().blameSyntaxHighlighting;
    const QScopeGuard restoreSetting([previous = setting()] {
        settings().blameSyntaxHighlighting.setValue(previous);
        settings().writeSettings();
    });
    setting.setValue(true);

    const auto foreground = [](const QTextBlock &block, int column) {
        for (const QTextLayout::FormatRange &range : block.layout()->formats()) {
            if (column >= range.start && column < range.start + range.length)
                return range.format.foreground().color();
        }
        return QColor();
    };

    gitClient().annotate(repository, cppName, 1);
    IEditor *editor = EditorManager::currentEditor();
    QVERIFY(editor);
    auto *widget = qobject_cast<GitEditorWidget *>(TextEditorWidget::fromEditor(editor));
    QVERIFY(widget);
    const QScopeGuard closeEditor([editor] { EditorManager::closeEditors({editor}, false); });
    QVERIFY(widget->editorConfig());
    auto *syntax = widget->editorConfig()->findChild<QAction *>("GitBlameSyntaxHighlighting");
    QVERIFY(syntax);
    QVERIFY(syntax->isChecked());

    QTRY_VERIFY(widget->document()->findBlockByNumber(2).text().endsWith("return deadbeef is a comment */"));
    const QTextBlock comment = widget->document()->findBlockByNumber(2);
    const QTextBlock keyword = comment.next();
    const int commentColumn = comment.text().lastIndexOf("return");
    const int keywordColumn = keyword.text().lastIndexOf("return");
    QVERIFY(commentColumn > 0);
    QVERIFY(keywordColumn > 0);
    const auto fontSettings = TextEditor::globalFontSettings().data();
    QTRY_COMPARE(foreground(comment, commentColumn),
                 fontSettings.toTextCharFormat(TextEditor::C_COMMENT).foreground().color());
    QTRY_COMPARE(foreground(keyword, keywordColumn),
                 fontSettings.toTextCharFormat(TextEditor::C_KEYWORD).foreground().color());
    const QColor commitColor = foreground(keyword, 0);
    QVERIFY(commitColor.isValid());
    const QTextBlock oldest = widget->document()->firstBlock();
    const QTextBlock middle = oldest.next();
    const double background = Utils::StyleHelper::luminance(
        fontSettings.toTextCharFormat(TextEditor::C_TEXT).background().color()) + 0.05;
    const auto readable = [background](const QColor &color) {
        const double foreground = Utils::StyleHelper::luminance(color) + 0.05;
        return color.isValid() && qMax(background / foreground, foreground / background) >= 4.5;
    };
    QTRY_VERIFY(readable(foreground(oldest, 0)));
    QVERIFY(readable(foreground(middle, 0)));
    QVERIFY(readable(commitColor));
    QVERIFY(foreground(oldest, 0) != foreground(middle, 0));
    QVERIFY(foreground(middle, 0) != commitColor);
    QTextCursor hover(comment);
    hover.setPosition(comment.position() + 1);
    QVERIFY(!widget->changeUnderCursor(hover).isEmpty());
    hover.setPosition(comment.position() + comment.text().lastIndexOf("deadbeef") + 1);
    QVERIFY(widget->changeUnderCursor(hover).isEmpty());
    QSignalSpy reloads(editor->document(), &IDocument::reloadFinished);

    gitClient().annotate(repository, unknownName, 1);
    IEditor *unknownEditor = EditorManager::currentEditor();
    QVERIFY(unknownEditor && unknownEditor != editor);
    const QScopeGuard closeUnknown([unknownEditor] {
        EditorManager::closeEditors({unknownEditor}, false);
    });
    auto *unknownWidget = qobject_cast<GitEditorWidget *>(TextEditorWidget::fromEditor(unknownEditor));
    QVERIFY(unknownWidget);
    QVERIFY(unknownWidget->editorConfig());
    auto *unknownSyntax = unknownWidget->editorConfig()->findChild<QAction *>(
        "GitBlameSyntaxHighlighting");
    QVERIFY(unknownSyntax && unknownSyntax->isChecked());
    QTRY_VERIFY(unknownWidget->document()->findBlockByNumber(3).text().endsWith("return 42;"));
    const QTextBlock unknownBlock = unknownWidget->document()->findBlockByNumber(3);
    QTRY_VERIFY(foreground(unknownBlock, 0).isValid());
    QCOMPARE(foreground(unknownBlock, unknownBlock.text().lastIndexOf("return")),
             foreground(unknownBlock, 0));

    syntax->trigger();
    QVERIFY(!syntax->isChecked());
    QVERIFY(!unknownSyntax->isChecked());
    // An incremental pass can run before the queued full rehighlight.
    QTextCursor tail(widget->document());
    tail.movePosition(QTextCursor::End);
    tail.insertText(" ");
    QTRY_COMPARE(foreground(keyword, keywordColumn), commitColor);
    syntax->trigger();
    QVERIFY(unknownSyntax->isChecked());
    QTRY_COMPARE(foreground(keyword, keywordColumn),
                 fontSettings.toTextCharFormat(TextEditor::C_KEYWORD).foreground().color());
    QCOMPARE(foreground(keyword, 0), commitColor);
    QVERIFY(reloads.isEmpty());
}

void GitTest::testDiffEditorBlameAnnotation()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path()).canonicalPath();
    const auto runGit = [&repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.name", "Blame Tester"}));
    QVERIFY(runGit({"config", "user.email", "blame@test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    const FilePath sourceFile = repository / "source.cpp";
    QVERIFY(sourceFile.writeFileContents("old line\n"));
    QVERIFY(runGit({"add", "source.cpp"}));
    QVERIFY(runGit({"commit", "-m", "Initial line"}));
    QVERIFY(sourceFile.writeFileContents("new line\n"));
    QVERIFY(runGit({"add", "source.cpp"}));
    QVERIFY(runGit({"commit", "-m", "Changed line"}));
    const QString revision = gitClient().vcsSynchronousExec(repository, {"rev-parse", "HEAD"})
                                 .cleanedStdOut().trimmed();
    QVERIFY(!revision.isEmpty());

    const bool previousInstantBlame = settings().instantBlame();
    const bool previousShowSubject = settings().instantBlameShowSubject();
    const QScopeGuard restoreSettings([previousInstantBlame, previousShowSubject] {
        settings().instantBlame.setValue(previousInstantBlame);
        settings().instantBlameShowSubject.setValue(previousShowSubject);
    });
    settings().instantBlame.setValue(true);
    settings().instantBlameShowSubject.setValue(true);
    struct QueueBlocker {
        QPointer<QBarrier> barrier;
        bool canceled = false;
    };
    const auto blocker = std::make_shared<QueueBlocker>();
    const QScopeGuard unblockQueue([blocker] {
        blocker->canceled = true;
        if (blocker->barrier)
            blocker->barrier->stopWithResult(DoneResult::Success);
    });
    gitClient().enqueueTask(QBarrierTask([blocker](QBarrier &barrier) {
        if (blocker->canceled)
            return SetupResult::StopWithSuccess;
        blocker->barrier = &barrier;
        return SetupResult::Continue;
    }));
    QTRY_VERIFY(blocker->barrier && blocker->barrier->isRunning());
    gitClient().show(repository, revision);

    QPointer<IDocument> openDiffDocument;
    const QScopeGuard closeDiffDocument([&openDiffDocument] {
        if (openDiffDocument)
            EditorManager::closeDocuments({openDiffDocument.data()}, false);
    });

    IEditor *editor = nullptr;
    QTRY_VERIFY(([&] {
        editor = EditorManager::currentEditor();
        return editor && editor->document()
               && editor->document()->displayName().startsWith("Git Show");
    })());
    openDiffDocument = editor->document();

    TextEditorWidget *sourceWidget = nullptr;
    QTextBlock changedLine;
    QTRY_VERIFY(([&] {
        for (TextEditorWidget *widget : editor->widget()->findChildren<TextEditorWidget *>()) {
            for (QTextBlock block = widget->document()->begin(); block.isValid();
                 block = block.next()) {
                if (block.text() == "+new line" || block.text() == "new line") {
                    sourceWidget = widget;
                    changedLine = block;
                    return true;
                }
            }
        }
        return false;
    })());
    sourceWidget->setTextCursor(QTextCursor(changedLine));

    QTRY_VERIFY(([&] {
        for (TextMark *mark : sourceWidget->textDocument()->marks()) {
            if (mark->category().id == Id(Constants::TEXT_MARK_CATEGORY_BLAME)
                && mark->lineAnnotation().contains("Blame Tester")
                && mark->lineAnnotation().contains("Changed line")
                && mark->toolTip().contains("Changed line")
                && mark->toolTip().contains("blameParent")
                && mark->toolTip().contains(revision.left(8))) {
                return true;
            }
        }
        return false;
    })());

    TextEditorWidget *oldWidget = nullptr;
    QTextBlock oldLine;
    QTRY_VERIFY(([&] {
        for (TextEditorWidget *widget : editor->widget()->findChildren<TextEditorWidget *>()) {
            for (QTextBlock block = widget->document()->begin(); block.isValid();
                 block = block.next()) {
                if (block.text() == "-old line" || block.text() == "old line") {
                    oldWidget = widget;
                    oldLine = block;
                    return true;
                }
            }
        }
        return false;
    })());
    oldWidget->setTextCursor(QTextCursor(oldLine));
    QTRY_VERIFY(([&] {
        for (TextMark *mark : oldWidget->textDocument()->marks()) {
            if (mark->category().id == Id(Constants::TEXT_MARK_CATEGORY_BLAME)
                && mark->lineAnnotation().contains("Blame Tester")
                && mark->lineAnnotation().contains("Initial line")
                && mark->toolTip().contains("Initial line")
                && mark->toolTip().contains("blameParent")) {
                return true;
            }
        }
        return false;
    })());
    QVERIFY(blocker->barrier && blocker->barrier->isRunning());
    blocker->barrier->stopWithResult(DoneResult::Success);
    QTRY_VERIFY(!blocker->barrier);
    QVERIFY(EditorManager::closeDocuments({editor->document()}, false));
    openDiffDocument = nullptr;

    const QString currentBranch = gitClient().vcsSynchronousExec(repository,
        {"symbolic-ref", "--short", "HEAD"}).cleanedStdOut().trimmed();
    QVERIFY(runGit({"checkout", "-b", "conflicting", "HEAD^"}));
    QVERIFY(sourceFile.writeFileContents("incoming line\n"));
    QVERIFY(runGit({"commit", "-am", "Incoming change"}));
    QVERIFY(runGit({"checkout", currentBranch}));
    QVERIFY(!runGit({"merge", "conflicting"}));
    QVERIFY((repository / ".git/MERGE_HEAD").exists());
    QVERIFY(sourceFile.writeFileContents("working tree line\n"));
    gitClient().diffFile(repository, "source.cpp");
    editor = nullptr;
    QTRY_VERIFY(([&] {
        editor = EditorManager::currentEditor();
        return editor && editor->document()
               && editor->document()->displayName().startsWith("Git Diff");
    })());
    openDiffDocument = editor->document();

    TextEditorWidget *workingTreeWidget = nullptr;
    QTextBlock workingTreeLine;
    QTRY_VERIFY(([&] {
        for (TextEditorWidget *widget : editor->widget()->findChildren<TextEditorWidget *>()) {
            for (QTextBlock block = widget->document()->begin(); block.isValid();
                 block = block.next()) {
                if (block.text() == "+working tree line" || block.text() == "working tree line") {
                    workingTreeWidget = widget;
                    workingTreeLine = block;
                    return true;
                }
            }
        }
        return false;
    })());
    workingTreeWidget->setTextCursor(QTextCursor(workingTreeLine));
    QTRY_VERIFY(([&] {
        for (TextMark *mark : workingTreeWidget->textDocument()->marks()) {
            if (mark->category().id == Id(Constants::TEXT_MARK_CATEGORY_BLAME)
                && mark->lineAnnotation() == "Modified locally") {
                return true;
            }
        }
        return false;
    })());
    QVERIFY(EditorManager::closeDocuments({editor->document()}, false));
    openDiffDocument = nullptr;
}

void GitTest::testFileLinkResolution()
{
    const auto runGit = [](const FilePath &directory, const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(directory, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };

    QTemporaryDir temporaryDirectory;
    QVERIFY(temporaryDirectory.isValid());
    const FilePath baseDirectory = FilePath::fromString(temporaryDirectory.path());
    const FilePath repository = baseDirectory / "repository";
    QVERIFY(QDir().mkpath(repository.toFSPathString()));
    QVERIFY(runGit(repository, {"init", "."}));

    const FilePath repositoryFile = repository / "file.txt";
    QVERIFY(repositoryFile.writeFileContents("repository file\n"));
    const FilePath externalFile = baseDirectory / "external.txt";
    QVERIFY(externalFile.writeFileContents("external file\n"));

    VcsOutputLineParser parser;
    VcsOutputLineParser::FileLink fileLink
        = parser.filePathForLink(repository, repositoryFile.fileName());
    QCOMPARE(fileLink.filePath, repositoryFile);
    QVERIFY(fileLink.versionControl);
    QCOMPARE(fileLink.topLevel, repository);

    const FilePath repositorySubdirectory = repository / "subdirectory";
    QVERIFY(QDir().mkpath(repositorySubdirectory.toFSPathString()));
    fileLink = parser.filePathForLink(repositorySubdirectory, "../file.txt");
    QCOMPARE(fileLink.filePath, repositoryFile);
    QVERIFY(fileLink.versionControl);
    QCOMPARE(fileLink.topLevel, repository);

    const FilePath tildeDirectory = repository / "~";
    QVERIFY(QDir().mkpath(tildeDirectory.toFSPathString()));
    const FilePath tildeFile = tildeDirectory / "literal.txt";
    QVERIFY(tildeFile.writeFileContents("literal tilde path\n"));
    fileLink = parser.filePathForLink(repository, "~/literal.txt");
    QCOMPARE(fileLink.filePath, tildeFile);
    QVERIFY(fileLink.versionControl);
    QCOMPARE(fileLink.topLevel, repository);

    const FilePath missingFile = repository / "missing.txt";
    fileLink = parser.filePathForLink(repository, missingFile.fileName());
    QCOMPARE(fileLink.filePath, missingFile);
    QVERIFY(fileLink.versionControl);
    QCOMPARE(fileLink.topLevel, repository);

    const FilePath nestedRepository = repository / "nested";
    QVERIFY(QDir().mkpath(nestedRepository.toFSPathString()));
    QVERIFY(runGit(nestedRepository, {"init", "."}));
    const FilePath nestedFile = nestedRepository / "nested.txt";
    QVERIFY(nestedFile.writeFileContents("nested repository file\n"));
    fileLink = parser.filePathForLink(repository, "nested/nested.txt");
    QCOMPARE(fileLink.filePath, nestedFile);
    QVERIFY(fileLink.versionControl);
    QCOMPARE(fileLink.topLevel, nestedRepository);

    fileLink = parser.filePathForLink(repository, externalFile.path());
    QCOMPARE(fileLink.filePath, externalFile);
    QVERIFY(!fileLink.versionControl);
    QVERIFY(fileLink.topLevel.isEmpty());

    fileLink = parser.filePathForLink(repositorySubdirectory, "../../external.txt");
    QCOMPARE(fileLink.filePath, externalFile);
    QVERIFY(!fileLink.versionControl);
    QVERIFY(fileLink.topLevel.isEmpty());

    const FilePath otherRepository = baseDirectory / "other-repository";
    QVERIFY(QDir().mkpath(otherRepository.toFSPathString()));
    QVERIFY(runGit(otherRepository, {"init", "."}));
    const FilePath otherRepositoryFile = otherRepository / "other.txt";
    QVERIFY(otherRepositoryFile.writeFileContents("other repository file\n"));
    fileLink = parser.filePathForLink(repository, otherRepositoryFile.path());
    QCOMPARE(fileLink.filePath, otherRepositoryFile);
    QVERIFY(fileLink.versionControl);
    QCOMPARE(fileLink.topLevel, otherRepository);

    const FilePath unrelatedDirectory = baseDirectory / "unrelated";
    QVERIFY(QDir().mkpath(unrelatedDirectory.toFSPathString()));
    fileLink = parser.filePathForLink(unrelatedDirectory, repositoryFile.path());
    QVERIFY(fileLink.filePath.isEmpty());
    QVERIFY(!fileLink.versionControl);
    QVERIFY(fileLink.topLevel.isEmpty());
}

void GitTest::testFileLinkContextMenu()
{
    const auto runGit = [](const FilePath &directory, const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(directory, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };

    QTemporaryDir temporaryDirectory;
    QVERIFY(temporaryDirectory.isValid());
    const FilePath repository = FilePath::fromString(temporaryDirectory.path());
    QVERIFY(runGit(repository, {"init", "."}));

    const FilePath file = repository / "file.txt";
    QVERIFY(file.writeFileContents("content\n"));

    VcsOutputLineParser parser;
    QMenu menu;
    parser.fillFileLinkContextMenu(&menu, repository, file.fileName());

    const QList<QAction *> actions = Utils::filtered(menu.actions(), [](const QAction *action) {
        return !action->isSeparator();
    });
    QCOMPARE(actions.size(), 4);
    QVERIFY(actions.first()->text().contains(file.nativePath()));
    for (const QAction *action : actions.sliced(1))
        QVERIFY(action->text().contains(file.fileName()));

    const FilePath revisionFile = repository / "deadbeef";
    QVERIFY(revisionFile.writeFileContents("not a revision\n"));
    menu.clear();
    parser.fillFileLinkContextMenu(&menu, repository, revisionFile.fileName());
    QVERIFY(menu.actions().isEmpty());

    menu.clear();
    parser.fillFileLinkContextMenu(&menu, repository, "missing.txt");
    QVERIFY(menu.actions().isEmpty());
}

static QStringList underlinedTexts(const QTextDocument *document)
{
    QStringList texts;
    for (QTextBlock block = document->firstBlock(); block.isValid(); block = block.next()) {
        const QList<QTextLayout::FormatRange> ranges = block.layout()->formats();
        for (const QTextLayout::FormatRange &range : ranges) {
            if (TextEditor::SyntaxHighlighter::isSpellingError(range.format))
                texts.append(block.text().mid(range.start, range.length));
        }
    }
    return texts;
}

void GitTest::testRebaseActionSelection()
{
    GitEditorWidget widget;
    widget.setTextDocument(
        QSharedPointer<TextDocument>::create(Constants::GIT_REBASE_EDITOR_ID));

    const auto selectText = [&widget](const QString &text, int start, int end) {
        widget.setPlainText(text);
        QTextCursor cursor(widget.document());
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        widget.setMultiTextCursor(MultiTextCursor({cursor}));
    };

    const QString todo = "pick abc subject\n";
    selectText(todo, todo.indexOf("subject"), todo.indexOf("subject") + 7);
    QTest::keyClick(&widget, Qt::Key_P);
    QCOMPARE(widget.toPlainText(), QString("pick abc p\n"));

    selectText(todo, 0, todo.size() - 1);
    QTest::keyClick(&widget, Qt::Key_Z);
    QCOMPARE(widget.toPlainText(), QString("z\n"));

    selectText(todo, 0, todo.size() - 1);
    QTest::keyClick(&widget, Qt::Key_R);
    QCOMPARE(widget.toPlainText(), QString("reword abc subject\n"));

    const QString twoTodos = todo + "fixup def next\n";
    selectText(twoTodos, 0, twoTodos.size() - 1);
    QTest::keyClick(&widget, Qt::Key_R);
    QCOMPARE(widget.toPlainText(), QString("reword abc subject\nreword def next\n"));

    const QString withComment = todo + "# help\n";
    selectText(withComment, todo.size(), withComment.size() - 1);
    QTest::keyClick(&widget, Qt::Key_P);
    QCOMPARE(widget.toPlainText(), QString("pick abc subject\np\n"));
}

void GitTest::testSubmitMessageCommentCleanup()
{
    for (const QString &marker : {QString("#"), QString(";")}) {
        GitSubmitEditorWidget widget;
        const QString message = "Merge branch 'topic'\n\n" + marker
                                + " Conflicts:\n" + marker + "\tfile.cpp\n";
        widget.setDescriptionText(message);
        CommitData data(SimpleCommit);
        data.commentMarker = marker;
        widget.initialize({}, data);
        QCOMPARE(widget.descriptionText(), QString("Merge branch 'topic'\n"));
        QCOMPARE(widget.descriptionEdit()->toPlainText(), message);
    }
}

void GitTest::testSubmitMessageSpellCheck()
{
    // the submit editor of the commit and amend dialogs underlines typos in
    // the message, but leaves the identifiers and paths a message is full of
    const QString language = VcsBase::Internal::submitMessageSpellCheckLanguage();
    if (language.isEmpty())
        QSKIP("Spell checking of submit messages is turned off");
    if (TextEditor::globalFontSettings().data().toTextCharFormat(TextEditor::C_SPELL_ERROR)
            .underlineStyle() == QTextCharFormat::NoUnderline) {
        QSKIP("The color scheme in use does not underline spelling errors");
    }

    GitSubmitEditorWidget widget;
    widget.setDescriptionText("This sentence has a mispelled word");
    QCOMPARE(underlinedTexts(widget.descriptionEdit()->document()), QStringList{"mispelled"});

    widget.setDescriptionText("Rename mispelledFunction in src/libs/utils/spellcheckr.cpp");
    QCOMPARE(underlinedTexts(widget.descriptionEdit()->document()), QStringList());
}

class CommitMessageAiProvider final : public AiProvider
{
public:
    CommitMessageAiProvider()
        : AiProvider("Test.CommitMessageAiProvider", "Commit Message")
    {
        AiTarget target;
        target.id = "write";
        target.displayName = "Write Commit Message";
        target.supportsHeadless = true;
        setTargets({target});
    }

    void execute(const AiRequest &request, const AiTargetSelection &, AiResponse *response) final
    {
        requests.append(request);
        connect(response, &AiResponse::cancelRequested, this, [this] { ++cancelRequests; });
        if (answer)
            response->reportFinished(answerText);
    }

    QList<AiRequest> requests;
    bool answer = true;
    QString answerText = "```\nAdd a second line\n\nAnd a new file.\n```\n";
    int cancelRequests = 0;
};

static QDialog *visibleCommitMessageDialog()
{
    for (QWidget *topLevel : QApplication::topLevelWidgets()) {
        if (auto dialog = qobject_cast<QDialog *>(topLevel); dialog && dialog->isVisible())
            return dialog;
    }
    return nullptr;
}

static void acceptCommitMessageTarget()
{
    QDialog *dialog = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((dialog = visibleCommitMessageDialog()), 10000);
    auto list = dialog->findChild<QListWidget *>();
    QVERIFY(list);
    const QList<QListWidgetItem *> items = list->findItems("Write Commit Message",
                                                           Qt::MatchExactly);
    QCOMPARE(items.size(), 1);
    list->setCurrentItem(items.first());
    dialog->accept();
}

const char generateCommitMessageTask[] = "VcsBase.GenerateCommitMessage";

// The changes of the checked files reach the AI, and its answer replaces the
// message, as an edit that can be undone.
void GitTest::testGenerateCommitMessage_data()
{
    QTest::addColumn<bool>("initialCommit");
    QTest::addColumn<bool>("emptyAnswer");
    QTest::newRow("with history") << false << false;
    // There is no HEAD to diff against yet.
    QTest::newRow("initial commit") << true << false;
    // Keeps the draft and its trailers.
    QTest::newRow("empty answer") << false << true;
}

void GitTest::testGenerateCommitMessage()
{
    QFETCH(bool, initialCommit);
    QFETCH(bool, emptyAnswer);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    const auto run = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(run({"init", "-b", "main", "."}));
    QVERIFY(run({"config", "user.email", "test@test"}));
    QVERIFY(run({"config", "user.name", "test"}));
    // The description gets a patch, whatever the user configured for diffs.
    QVERIFY(run({"config", "color.ui", "always"}));
    QVERIFY(run({"config", "diff.external", "echo external diff tool"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("first line\n")));
    QVERIFY(bool((repository / "unchecked.txt").writeFileContents("kept\n")));
    QVERIFY(run({"add", "file.txt", "unchecked.txt"}));
    if (!initialCommit)
        QVERIFY(run({"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("first line\nsecond line\n")));
    QVERIFY(bool((repository / "new.txt").writeFileContents("brand new\n")));
    QVERIFY(run({"add", "new.txt"}));
    QVERIFY(bool((repository / "unchecked.txt").writeFileContents("left out\n")));

    const Result<CommitData> data = gitClient().getCommitData(SimpleCommit, repository);
    QVERIFY2(data, data ? "" : qPrintable(data.error()));

    CommitMessageAiProvider provider;
    if (emptyAnswer)
        provider.answerText = "```\n```\n";
    GitSubmitEditor editor;
    editor.setCommitData(*data);
    editor.setCheckScriptWorkingDirectory(repository);
    auto widget = qobject_cast<VcsBase::SubmitEditorWidget *>(editor.widget());
    QVERIFY(widget);
    VcsBase::SubmitFileModel *model = widget->fileModel();
    QVERIFY(model);
    QStringList listedFiles;
    for (int row = 0; row < model->rowCount(); ++row)
        listedFiles << model->file(row);
    listedFiles.removeDuplicates();
    listedFiles.sort();
    QCOMPARE(listedFiles, QStringList({"file.txt", "new.txt", "unchecked.txt"}));
    for (int row = 0; row < model->rowCount(); ++row)
        model->setChecked(row, !model->file(row).contains("unchecked"));
    widget->setDescriptionText("Draft\n\nChange-Id: I0123\n");

    auto generate = widget->findChild<QToolButton *>("generateCommitMessageButton");
    QVERIFY(generate);
    QVERIFY(!generate->isHidden());
    // On the line of the title of the description, at the right edge of the editor,
    // not where the commit button is expected.
    widget->resize(800, 600);
    widget->show();
    QVERIFY(QTest::qWaitForWindowExposed(widget));
    const QRect buttonRect(generate->mapTo(widget, QPoint()), generate->size());
    const QRect editRect(widget->descriptionEdit()->mapTo(widget, QPoint()),
                         widget->descriptionEdit()->size());
    QCOMPARE(buttonRect.right(), editRect.right());
    QVERIFY(buttonRect.bottom() < editRect.top());
    widget->hide();
    QSignalSpy started(Core::ProgressManager::instance(), &Core::ProgressManager::taskStarted);
    QSignalSpy ended(Core::ProgressManager::instance(),
                     &Core::ProgressManager::allTasksFinished);
    generate->click();
    // The run shows its progress in the status bar until it ends.
    QVERIFY(started.contains({QVariant::fromValue(Id(generateCommitMessageTask))}));

    acceptCommitMessageTarget();
    if (QTest::currentTestFailed())
        return;

    if (emptyAnswer) {
        QTRY_VERIFY(ended.contains({QVariant::fromValue(Id(generateCommitMessageTask))}));
        QCOMPARE(provider.requests.size(), 1);
        QCOMPARE(widget->descriptionText(), "Draft\n\nChange-Id: I0123\n");
        return;
    }
    QTRY_COMPARE(widget->descriptionText(), "Add a second line\n\nAnd a new file.\n");
    QTRY_VERIFY(ended.contains({QVariant::fromValue(Id(generateCommitMessageTask))}));
    QCOMPARE(provider.requests.size(), 1);
    const AiRequest &request = provider.requests.first();
    QCOMPARE(request.mode, AiRequest::Headless);
    QCOMPARE(request.workingDirectory, repository);
    const auto contextText = [&request](const QString &name) {
        for (const AiContextItem &item : request.context) {
            if (item.name == name)
                return item.text;
        }
        return QString();
    };
    const QString diff = contextText("Diff");
    QVERIFY2(diff.contains("+second line"), qPrintable(diff));
    QVERIFY2(diff.contains("+brand new"), qPrintable(diff));
    QVERIFY2(!diff.contains("left out"), qPrintable(diff));
    QVERIFY2(!diff.contains('\x1b'), qPrintable(diff));
    QVERIFY2(!diff.contains("external diff tool"), qPrintable(diff));
    QVERIFY(contextText("Draft").contains("Change-Id: I0123"));

    widget->descriptionEdit()->undo();
    QCOMPARE(widget->descriptionText(), "Draft\n\nChange-Id: I0123\n");
}

// Canceling the progress in the status bar cancels the request, and leaves the
// message as it was.
void GitTest::testCancelCommitMessageGeneration()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    const auto run = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(run({"init", "-b", "main", "."}));
    QVERIFY(run({"config", "user.email", "test@test"}));
    QVERIFY(run({"config", "user.name", "test"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("first line\n")));
    QVERIFY(run({"add", "file.txt"}));

    const Result<CommitData> data = gitClient().getCommitData(SimpleCommit, repository);
    QVERIFY2(data, data ? "" : qPrintable(data.error()));

    CommitMessageAiProvider provider;
    provider.answer = false;
    GitSubmitEditor editor;
    editor.setCommitData(*data);
    editor.setCheckScriptWorkingDirectory(repository);
    auto widget = qobject_cast<VcsBase::SubmitEditorWidget *>(editor.widget());
    QVERIFY(widget);
    widget->setDescriptionText("Draft\n");
    auto generate = widget->findChild<QToolButton *>("generateCommitMessageButton");
    QVERIFY(generate);

    QSignalSpy ended(Core::ProgressManager::instance(),
                     &Core::ProgressManager::allTasksFinished);
    generate->click();
    QCOMPARE(generate->toolTip(), "Cancel");
    // While it runs, the button shows a spinner instead of its icon.
    auto spinner = generate->findChild<QWidget *>("aiTaskButtonSpinner");
    QVERIFY(spinner);
    QVERIFY(spinner->isVisibleTo(generate));
    QVERIFY(generate->icon().isNull());
    acceptCommitMessageTarget();
    if (QTest::currentTestFailed())
        return;
    QTRY_COMPARE(provider.requests.size(), 1);

    Core::ProgressManager::cancelTasks(generateCommitMessageTask);
    QTRY_VERIFY(ended.contains({QVariant::fromValue(Id(generateCommitMessageTask))}));
    QTRY_COMPARE(provider.cancelRequests, 1);
    QVERIFY(generate->toolTip() != "Cancel");
    QVERIFY(!spinner->isVisibleTo(generate));
    QVERIFY(!generate->icon().isNull());
    QCOMPARE(widget->descriptionText(), "Draft\n");
}

static bool createAsyncBranchTestRepository(const FilePath &repository)
{
    const auto run = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    return run({"init", "-b", "main", "."})
           && run({"config", "user.email", "test@test"})
           && run({"config", "user.name", "test"})
           && bool((repository / "file.txt").writeFileContents("test\n"))
           && run({"add", "file.txt"})
           && run({"-c", "commit.gpgsign=false", "commit", "-m", "initial"});
}

static QModelIndex findAsyncBranchTestRef(BranchModel &model, const QString &ref,
                                         const QModelIndex &parent = {})
{
    for (int row = 0; row < model.rowCount(parent); ++row) {
        const QModelIndex index = model.index(row, 0, parent);
        if (model.isLeaf(index) && model.fullName(index, true) == ref)
            return index;
        const QModelIndex child = findAsyncBranchTestRef(model, ref, index);
        if (child.isValid())
            return child;
    }
    return {};
}

void GitTest::testBranchViewStatusLayout()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    QVERIFY(createAsyncBranchTestRepository(repository));
    const auto run = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(run({"branch", "x"}));
    QVERIFY(run({"remote", "add", "origin", "."}));
    QVERIFY(run({"update-ref", "refs/remotes/origin/main", "HEAD"}));
    QVERIFY(run({"branch", "--set-upstream-to=origin/main", "main"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("test\nlocal\n")));
    QVERIFY(run({"add", "file.txt"}));
    QVERIFY(run({"-c", "commit.gpgsign=false", "commit", "-m", "local change"}));

    BranchView view;
    auto *tree = view.findChild<QTreeView *>();
    QVERIFY(tree);
    auto *proxy = qobject_cast<QAbstractProxyModel *>(tree->model());
    QVERIFY(proxy);
    auto *model = qobject_cast<BranchModel *>(proxy->sourceModel());
    QVERIFY(model);
    const FilePath originalRepository = model->repository();
    const QScopeGuard restoreRepository([&] {
        QSignalSpy finished(model, &BranchModel::refreshFinished);
        model->refresh(originalRepository);
        QTRY_VERIFY(!finished.isEmpty());
    });
    view.resize(800, 500);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    model->refresh(repository);
    const auto mainIndex = [&] { return findAsyncBranchTestRef(*model, "refs/heads/main"); };
    const auto shortIndex = [&] { return findAsyncBranchTestRef(*model, "refs/heads/x"); };
    QTRY_VERIFY(mainIndex().isValid());
    QTRY_COMPARE(mainIndex().data(BranchModel::AheadRole).toInt(), 1);
    QCOMPARE(mainIndex().data(BranchModel::BehindRole).toInt(), 0);
    QCOMPARE(mainIndex().data(BranchModel::BranchNameRole).toString(), QString("main"));
    const QFont currentFont = mainIndex().data(Qt::FontRole).value<QFont>().resolve(tree->font());
    QCOMPARE(currentFont.pointSizeF(), tree->font().pointSizeF());
    QCOMPARE(currentFont.pixelSize(), tree->font().pixelSize());
    QCOMPARE(currentFont.family(), tree->font().family());
    QTRY_VERIFY(mainIndex().data(Qt::ToolTipRole).toString().contains("local change"));
    const QString tip = mainIndex().data(Qt::ToolTipRole).toString();
    QVERIFY(tip.contains("Tracking: origin/main"));
    QVERIFY(tip.contains("Ahead: 1"));
    QVERIFY(tip.contains("Behind: 0"));
    QVERIFY(tip.contains("\n\n"));
    QVERIFY(tree->isColumnHidden(1));
    QCOMPARE(tree->selectionBehavior(), QAbstractItemView::SelectRows);
    const auto rowHeight = [&](const QModelIndex &source) {
        return tree->visualRect(proxy->mapFromSource(source)).height();
    };
    QTRY_VERIFY(rowHeight(mainIndex()) > rowHeight(shortIndex()));
    const int wideHeight = rowHeight(mainIndex());
    view.resize(130, 500);
    QTRY_VERIFY(rowHeight(mainIndex()) > wideHeight);
    QCOMPARE(tree->header()->sectionSize(0), tree->viewport()->width());
    view.resize(800, 500);
    QTRY_COMPARE(rowHeight(mainIndex()), wideHeight);
    const QModelIndex selected = proxy->mapFromSource(mainIndex());
    tree->setCurrentIndex(selected);
    QVERIFY(tree->selectionModel()->isSelected(selected));

    // Custom painting must leave the painter state and neighboring pixels intact.
    QImage image(180, 120, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    const QFont originalFont = painter.font();
    const QPen originalPen = painter.pen();
    QStyleOptionViewItem option;
    option.initFrom(tree);
    option.widget = tree;
    option.rect = QRect(40, 20, 15, 70);
    option.state |= QStyle::State_Selected;
    tree->itemDelegate()->paint(&painter, option, selected);
    QCOMPARE(painter.font(), originalFont);
    QCOMPARE(painter.pen(), originalPen);
    QVERIFY(!painter.hasClipping());
    painter.end();
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (!option.rect.contains(x, y))
                QCOMPARE(image.pixelColor(x, y).alpha(), 0);
        }
    }

    image.fill(Qt::transparent);
    painter.begin(&image);
    option.rect = QRect(20, 20, 150, 30);
    option.state &= ~QStyle::State_Selected;
    tree->itemDelegate()->paint(&painter, option, proxy->mapFromSource(shortIndex()));
    painter.end();
    const int markerX = option.rect.left() + StyleHelper::SpacingTokens::PaddingHS
                        + StyleHelper::SpacingTokens::GapHXxs / 2;
    QCOMPARE(image.pixelColor(markerX, option.rect.center().y()),
             image.pixelColor(option.rect.left() + 1, option.rect.center().y()));
}

void GitTest::testBranchModelAsyncCommands()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    QVERIFY(createAsyncBranchTestRepository(repository));
    auto model = std::make_unique<BranchModel>();
    model->refresh(repository);
    QTRY_VERIFY(model->currentBranch().isValid());
    QAbstractItemModelTester modelTester(model.get());
    QString addedRef;
    int completions = 0;
    model->addBranch("nested/one/two", false, model->currentBranch(),
                     [&](const QModelIndex &index) {
        addedRef = model->fullName(index, true);
        ++completions;
    });
    QTRY_COMPARE(completions, 1);
    QCOMPARE(addedRef, QString("refs/heads/nested/one/two"));
    model->renameBranch("nested/one/two", "renamed");
    model->refresh(repository);
    QTRY_VERIFY(findAsyncBranchTestRef(*model, "refs/heads/renamed").isValid());
    const auto run = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(run({"config", "color.branch", "always"}));
    QVERIFY(run({"config", "column.branch", "always"}));
    bool merged = false;
    bool queryDone = false;
    model->branchIsMerged(findAsyncBranchTestRef(*model, "refs/heads/renamed"), [&](bool value) {
        merged = value;
        queryDone = true;
    });
    QTRY_VERIFY(queryDone);
    QVERIFY(merged);
    model->removeBranch(findAsyncBranchTestRef(*model, "refs/heads/renamed"));
    QTRY_VERIFY(!findAsyncBranchTestRef(*model, "refs/heads/renamed").isValid());
    queryDone = false;
    model->branchIsMerged(model->currentBranch(), [&](bool value) {
        merged = value;
        queryDone = true;
    });
    QTRY_VERIFY(queryDone);
    QVERIFY(!merged);

    QVERIFY(run({"remote", "add", "origin", "."}));
    QVERIFY(run({"update-ref", "refs/remotes/origin/main", "HEAD"}));
    QVERIFY(run({"tag", "original-tag"}));
    const bool previousShowTags = settings().showTags();
    const QScopeGuard restoreShowTags([previousShowTags] {
        settings().showTags.setValue(previousShowTags);
    });
    settings().showTags.setValue(true);
    model->refresh(repository);
    QTRY_VERIFY(findAsyncBranchTestRef(*model, "refs/tags/original-tag").isValid());
    model->renameTag("original-tag", "renamed-tag");
    QTRY_VERIFY(findAsyncBranchTestRef(*model, "refs/tags/renamed-tag").isValid()
                && !findAsyncBranchTestRef(*model, "refs/tags/original-tag").isValid());
    model->removeTag(findAsyncBranchTestRef(*model, "refs/tags/renamed-tag"));
    QTRY_VERIFY(!findAsyncBranchTestRef(*model, "refs/tags/renamed-tag").isValid());
    model->setRemoteTracking(findAsyncBranchTestRef(*model, "refs/remotes/origin/main"));
    QTRY_COMPARE(model->tracking(model->currentBranch()), QString("origin/main"));
    model->setRemoteTracking({});
    QTRY_VERIFY(model->tracking(model->currentBranch()).isEmpty());

    const QString initialTip = model->currentBranch().data(Qt::ToolTipRole).toString();
    QVERIFY(!initialTip.isEmpty());
    QTRY_VERIFY(model->currentBranch().data(Qt::ToolTipRole).toString().contains("initial"));

    model->addBranch("main", false, {}, [&](const QModelIndex &index) {
        QVERIFY(!index.isValid());
        ++completions;
    });
    QTRY_COMPARE(completions, 2);
    // A queued mutation must still finish after its initiating model is closed.
    model->renameBranch("main", "survived");
    model.reset();
    bool barrierDone = false;
    gitClient().enqueueCommand({
        .workingDirectory = repository,
        .arguments = {"rev-parse", "--verify", "refs/heads/survived"},
        .commandHandler = [&](const CommandResult &result) {
            QCOMPARE(result.result(), ProcessResult::FinishedWithSuccess);
            barrierDone = true;
        },
    });
    QTRY_VERIFY(barrierDone);
}

void GitTest::testBranchModelMergedDuringRefresh_data()
{
    QTest::addColumn<bool>("switchRepository");
    QTest::newRow("deferred refresh") << false;
    QTest::newRow("repository switch") << true;
}

void GitTest::testBranchModelMergedDuringRefresh()
{
    QFETCH(bool, switchRepository);
    QTemporaryDir directory;
    QTemporaryDir otherDirectory;
    QVERIFY(directory.isValid());
    QVERIFY(otherDirectory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    const FilePath other = FilePath::fromString(otherDirectory.path());
    QVERIFY(createAsyncBranchTestRepository(repository));
    QVERIFY(createAsyncBranchTestRepository(other));
    QVERIFY(gitClient().vcsSynchronousExec(repository, {"branch", "topic"}).result()
            == ProcessResult::FinishedWithSuccess);
    BranchModel model;
    model.refresh(repository);
    QTRY_VERIFY(findAsyncBranchTestRef(model, "refs/heads/topic").isValid());
    QSignalSpy resultReady(&model, &BranchModel::refreshResultReady);
    model.refresh(repository, BranchModel::ShowError::No, BranchModel::RefreshMode::Force);
    model.setRefreshBlocked(true);
    auto unblock = qScopeGuard([&model] { model.setRefreshBlocked(false); });
    QTRY_COMPARE(resultReady.count(), 1);
    bool finished = false;
    bool merged = false;
    model.branchIsMerged(findAsyncBranchTestRef(model, "refs/heads/topic"), [&](bool value) {
        merged = value;
        finished = true;
    });
    if (switchRepository)
        model.refresh(other);
    model.setRefreshBlocked(false);
    unblock.dismiss();
    QTRY_VERIFY(finished);
    QCOMPARE(merged, !switchRepository);
}

void GitTest::testBranchModelCreateOldBranch()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    QVERIFY(createAsyncBranchTestRepository(repository));
    Process oldCommit;
    Environment environment = Environment::systemEnvironment();
    environment.set("GIT_AUTHOR_DATE", "2001-01-01T12:00:00+0000");
    environment.set("GIT_COMMITTER_DATE", "2001-01-01T12:00:00+0000");
    oldCommit.setEnvironment(environment);
    oldCommit.setWorkingDirectory(repository);
    oldCommit.setCommand({gitClient().vcsBinary(repository),
                          {"-c", "commit.gpgsign=false", "commit", "--allow-empty", "-m", "old"}});
    oldCommit.runBlocking();
    QCOMPARE(oldCommit.result(), ProcessResult::FinishedWithSuccess);
    const auto run = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(run({"tag", "old"}));
    QVERIFY(run({"-c", "commit.gpgsign=false", "commit", "--allow-empty", "-m", "recent"}));
    for (int i = 0; i < 5; ++i)
        QVERIFY(run({"branch", QString("recent-%1").arg(i)}));
    const bool showTags = settings().showTags();
    const QScopeGuard restore([showTags] { settings().showTags.setValue(showTags); });
    settings().showTags.setValue(true);
    BranchModel model;
    model.refresh(repository);
    QTRY_VERIFY(findAsyncBranchTestRef(model, "refs/tags/old").isValid());
    QVERIFY(!model.oldBranchesIncluded());
    bool completed = false;
    bool valid = false;
    model.addBranch("created-from-old", false, findAsyncBranchTestRef(model, "refs/tags/old"),
                    [&](const QModelIndex &index) {
        valid = index.isValid();
        completed = true;
    });
    QTRY_VERIFY(completed);
    QVERIFY(valid);
    QVERIFY(findAsyncBranchTestRef(model, "refs/heads/created-from-old").isValid());
}

void GitTest::testBranchDateDisplay_data()
{
    QTest::addColumn<QString>("language");
    QTest::addColumn<QString>("age");
    for (const QString &language : {QString("de_DE"), QString("ja_JP")}) {
        for (const QString &age : {QString("today"), QString("this-year"), QString("older")})
            QTest::newRow(qPrintable(language + '-' + age)) << language << age;
    }
}

void GitTest::testBranchDateDisplay()
{
    QFETCH(QString, language);
    QFETCH(QString, age);
    const QDate today = QDate::currentDate();
    QDateTime commitTime = QDateTime::currentDateTime();
    QDate date = today;
    if (age == "this-year") {
        date = QDate(today.year(), 10, 3);
        if (date == today)
            date = date.addDays(1);
    } else if (age == "older") {
        date = today.addYears(-1);
    }
    commitTime.setDate(date);
    commitTime.setTime(QTime(12, 34));
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    QVERIFY(createAsyncBranchTestRepository(repository));
    Process commit;
    Environment environment = Environment::systemEnvironment();
    environment.set("GIT_AUTHOR_DATE", commitTime.toString(Qt::ISODate));
    environment.set("GIT_COMMITTER_DATE", commitTime.toString(Qt::ISODate));
    commit.setEnvironment(environment);
    commit.setWorkingDirectory(repository);
    commit.setCommand({gitClient().vcsBinary(repository),
                       {"-c", "commit.gpgsign=false", "commit", "--allow-empty", "-m", "dated"}});
    commit.runBlocking();
    QCOMPARE(commit.result(), ProcessResult::FinishedWithSuccess);
    const QLocale previous;
    const QScopeGuard restoreLocale([previous] { QLocale::setDefault(previous); });
    const QLocale locale(language);
    QLocale::setDefault(locale);
    BranchModel model;
    model.refresh(repository);
    QTRY_VERIFY(model.currentBranch().isValid());
    const QString actual = model.currentBranch().siblingAtColumn(1).data().toString();
    const auto expected = [&](const QDate &reference) {
        if (date == reference)
            return locale.toString(commitTime.time(), QString("HH:mm"));
        if (date.year() == reference.year())
            return locale.toString(date, QString("MMM d"));
        return date.toString("yyyy-MM-dd");
    };
    QVERIFY2(actual == expected(today) || actual == expected(QDate::currentDate()), qPrintable(actual));
}

void GitTest::testBranchModelAsyncRefresh_data()
{
    QTest::addColumn<QString>("scenario");
    QTest::newRow("blocked") << QString("blocked");
    QTest::newRow("repository-switch") << QString("switch");
    QTest::newRow("return-to-repository") << QString("return");
    QTest::newRow("refresh-failure") << QString("failure");
}

void GitTest::testBranchModelAsyncRefresh()
{
    QFETCH(QString, scenario);
    QTemporaryDir directory;
    QTemporaryDir otherDirectory;
    QVERIFY(directory.isValid());
    QVERIFY(otherDirectory.isValid());
    const FilePath repository = FilePath::fromString(directory.path());
    const FilePath other = FilePath::fromString(otherDirectory.path());
    QVERIFY(createAsyncBranchTestRepository(repository));
    QVERIFY(createAsyncBranchTestRepository(other));
    BranchModel model;
    model.refresh(repository);
    QTRY_VERIFY(model.currentBranch().isValid());
    bool movedGitDir = false;
    const QScopeGuard restoreGitDir([&] {
        if (movedGitDir)
            QVERIFY(QDir(directory.path()).rename("saved.git", ".git"));
    });
    if (scenario == "failure") {
        connect(&model, &BranchModel::refreshStarted, &model, [&] {
            if (!movedGitDir)
                movedGitDir = QDir(directory.path()).rename(".git", "saved.git");
        });
    } else if (scenario != "return") {
        model.setRefreshBlocked(true);
    }
    int completions = 0;
    bool validIndex = false;
    model.addBranch("created", false, model.currentBranch(), [&](const QModelIndex &index) {
        validIndex = index.isValid();
        ++completions;
    });
    if (scenario == "switch")
        model.refresh(other);
    if (scenario == "return") {
        model.refresh(other);
        model.setRefreshBlocked(true);
        model.refresh(repository);
    }
    bool barrierDone = false;
    gitClient().enqueueCommand({
        .workingDirectory = other,
        .arguments = {"rev-parse", "HEAD"},
        .commandHandler = [&](const CommandResult &) { barrierDone = true; },
    });
    QTRY_VERIFY(barrierDone);
    if (scenario == "blocked" || scenario == "return") {
        QCOMPARE(completions, 0);
        model.setRefreshBlocked(false);
        QTRY_COMPARE(completions, 1);
        QVERIFY(validIndex);
    } else {
        QTRY_COMPARE(completions, 1);
        QVERIFY(!validIndex);
        if (scenario == "switch") {
            model.setRefreshBlocked(false);
            QTRY_COMPARE(model.repository(), other);
            QVERIFY(!findAsyncBranchTestRef(model, "refs/heads/created").isValid());
        } else {
            QVERIFY(movedGitDir);
        }
    }
}

void GitTest::testSharedBranchViews()
{
    const bool previousShowTags = settings().showTags();
    const auto createRepo = [](const FilePath &repo, const QString &branch) {
        const auto runGit = [repo](const QStringList &arguments) {
            return gitClient().vcsSynchronousExec(repo, arguments).result()
                   == ProcessResult::FinishedWithSuccess;
        };
        return runGit({"init", "-b", "main", "."})
               && runGit({"config", "user.email", "test@test"})
               && runGit({"config", "user.name", "test"})
               && bool((repo / "file.txt").writeFileContents("test\n"))
               && runGit({"add", "file.txt"})
               && runGit({"-c", "commit.gpgsign=false", "commit", "-m", "initial"})
               && runGit({"branch", branch});
    };

    QTemporaryDir firstDir;
    QTemporaryDir secondDir;
    QVERIFY(firstDir.isValid());
    QVERIFY(secondDir.isValid());
    const FilePath first = FilePath::fromString(firstDir.path());
    const FilePath second = FilePath::fromString(secondDir.path());
    QVERIFY(createRepo(first, "first-only"));
    QVERIFY(createRepo(second, "second-only"));
    QVERIFY(gitClient().vcsSynchronousExec(
                second, {"update-ref", "refs/remotes/origin/remote-only", "HEAD"})
                .result() == ProcessResult::FinishedWithSuccess);

    BranchView firstView;
    BranchView secondView;
    auto firstProxy = qobject_cast<QAbstractProxyModel *>(firstView.findChild<QTreeView *>()->model());
    auto secondProxy = qobject_cast<QAbstractProxyModel *>(secondView.findChild<QTreeView *>()->model());
    QVERIFY(firstProxy);
    QVERIFY(secondProxy);
    QCOMPARE(firstProxy->sourceModel(), secondProxy->sourceModel());
    auto model = qobject_cast<BranchModel *>(firstProxy->sourceModel());
    QVERIFY(model);
    const FilePath originalRepository = model->repository();
    const QScopeGuard restoreRepository([model, originalRepository] {
        QSignalSpy finished(model, &BranchModel::refreshFinished);
        model->refresh(originalRepository, BranchModel::ShowError::No,
                       BranchModel::RefreshMode::Force);
        QTRY_VERIFY(!finished.isEmpty());
    });
    const bool originalCheckoutRefreshEnabled = model->checkoutRefreshEnabled();
    const QScopeGuard restoreCheckoutRefresh([model, originalCheckoutRefreshEnabled] {
        model->setCheckoutRefreshEnabled(originalCheckoutRefreshEnabled);
    });
    model->setCheckoutRefreshEnabled(true);
    const QScopeGuard restoreShowTags([previousShowTags] {
        settings().showTags.setValue(previousShowTags);
    });
    QAbstractItemModelTester modelTester(model, QAbstractItemModelTester::FailureReportingMode::QtTest);

    model->setRepository(first);
    QTRY_VERIFY(model->localBranchNames().contains("first-only"));
    QCOMPARE(model->repository(), first);
    QCOMPARE(firstView.findChild<ElidingLabel *>()->text(), first.toUserOutput());
    QCOMPARE(secondView.findChild<ElidingLabel *>()->text(), first.toUserOutput());

    model->setRepository(second);
    QTRY_VERIFY(model->localBranchNames().contains("second-only"));
    QVERIFY(!model->localBranchNames().contains("first-only"));
    QCOMPARE(firstView.findChild<ElidingLabel *>()->text(), second.toUserOutput());
    QCOMPARE(secondView.findChild<ElidingLabel *>()->text(), second.toUserOutput());

    QSignalSpy resultReadySpy(model, &BranchModel::refreshResultReady);
    QSignalSpy refreshFinishedSpy(model, &BranchModel::refreshFinished);
    QSignalSpy resetDuringBlockedRefreshSpy(model, &QAbstractItemModel::modelReset);
    connect(model, &BranchModel::refreshStarted, model, [model] {
        model->setRefreshBlocked(true);
    }, Qt::SingleShotConnection);
    model->refresh(second, BranchModel::ShowError::No, BranchModel::RefreshMode::Force);
    QTRY_COMPARE(resultReadySpy.size(), 1);
    QCOMPARE(resetDuringBlockedRefreshSpy.count(), 0);
    QCOMPARE(refreshFinishedSpy.count(), 0);
    model->refresh(second, BranchModel::ShowError::No, BranchModel::RefreshMode::IfChanged);
    model->setRefreshBlocked(false);
    QTRY_COMPARE(resultReadySpy.size(), 2);
    QTRY_COMPARE(resetDuringBlockedRefreshSpy.count(), 1);
    QCOMPARE(refreshFinishedSpy.count(), 1);
    refreshFinishedSpy.clear();

    auto firstTree = firstView.findChild<QTreeView *>();
    auto secondTree = secondView.findChild<QTreeView *>();
    QVERIFY(firstTree);
    QVERIFY(secondTree);
    const QModelIndex localBranchesIndex = model->index(0, 0);
    const QModelIndex remoteBranchesIndex = model->index(1, 0);
    const QModelIndex firstRemoteBranches = firstProxy->mapFromSource(remoteBranchesIndex);
    const QModelIndex firstSelection = firstProxy->mapFromSource(
        model->index(1, 0, localBranchesIndex));
    const QModelIndex secondSelection = secondProxy->mapFromSource(
        model->index(0, 0, localBranchesIndex));
    QVERIFY(firstSelection.isValid());
    QVERIFY(secondSelection.isValid());
    firstTree->setCurrentIndex(firstSelection);
    secondTree->setCurrentIndex(secondSelection);
    firstTree->selectionModel()->select(firstSelection, QItemSelectionModel::ClearAndSelect);
    secondTree->selectionModel()->select(secondSelection, QItemSelectionModel::ClearAndSelect);
    firstTree->collapse(firstRemoteBranches);
    QCOMPARE(model->fullName(firstProxy->mapToSource(firstTree->currentIndex())),
             QString("second-only"));
    QCOMPARE(model->fullName(secondProxy->mapToSource(secondTree->currentIndex())), QString("main"));
    model->refreshCurrentRepository();
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    const QModelIndex refreshedRemoteBranches = model->index(1, 0);
    QVERIFY(!firstTree->isExpanded(firstProxy->mapFromSource(refreshedRemoteBranches)));
    QVERIFY(secondTree->isExpanded(secondProxy->mapFromSource(refreshedRemoteBranches)));
    QCOMPARE(model->fullName(firstProxy->mapToSource(firstTree->currentIndex())),
             QString("second-only"));
    QCOMPARE(model->fullName(secondProxy->mapToSource(secondTree->currentIndex())), QString("main"));

    QSignalSpy forcedRefreshSpy(model, &BranchModel::modelReset);
    model->setRefreshBlocked(true);
    auto unblockForcedRefresh = qScopeGuard([model] {
        model->setRefreshBlocked(false);
    });
    model->refresh(second, BranchModel::ShowError::Yes, BranchModel::RefreshMode::Force);
    model->refresh(second, BranchModel::ShowError::No, BranchModel::RefreshMode::IfChanged);
    model->setRefreshBlocked(false);
    unblockForcedRefresh.dismiss();
    QTRY_COMPARE(forcedRefreshSpy.count(), 1);

    QModelIndex checkoutIndex;
    const QModelIndex localBranches = model->index(0, 0);
    for (int row = 0; row < model->rowCount(localBranches); ++row) {
        const QModelIndex candidate = model->index(row, 0, localBranches);
        if (model->fullName(candidate) == "second-only") {
            checkoutIndex = candidate;
            break;
        }
    }
    QVERIFY(checkoutIndex.isValid());
    model->checkoutBranch(checkoutIndex);
    QTRY_COMPARE(model->fullName(model->currentBranch()), QString("second-only"));

    QVERIFY(gitClient().vcsSynchronousExec(second,
                                          {"update-ref", "refs/remotes/origin/remote-only", "HEAD"})
                .result() == ProcessResult::FinishedWithSuccess);
    QVERIFY(gitClient().vcsSynchronousExec(second,
                                          {"update-ref", "refs/remotes/origin/zzz-same-commit", "HEAD"})
                .result() == ProcessResult::FinishedWithSuccess);
    model->refresh(second, BranchModel::ShowError::Yes, BranchModel::RefreshMode::Force);
    const auto findBranch = [model](const QString &name) {
        std::function<QModelIndex(const QModelIndex &)> find = [&](const QModelIndex &parent) {
            for (int row = 0; row < model->rowCount(parent); ++row) {
                const QModelIndex index = model->index(row, 0, parent);
                if (model->fullName(index, true) == name)
                    return index;
                if (const QModelIndex child = find(index); child.isValid())
                    return child;
            }
            return QModelIndex{};
        };
        return find({});
    };
    QTRY_VERIFY(findBranch("refs/remotes/origin/remote-only").isValid());
    bool checkoutCompleted = false;
    QtcSettings *userSettings = ICore::settings();
    const Key promptKey("DoNotAskAgain/Git.CreateLocalBranchOnCheckout");
    const QVariant previousPrompt = userSettings->value(promptKey);
    const QScopeGuard restorePrompt([=] {
        userSettings->setValueWithDefault(promptKey, previousPrompt);
    });
    userSettings->setValue(promptKey, true);
    model->checkoutBranch(findBranch("refs/remotes/origin/remote-only"),
                          [&](const CommandResult &result) {
        checkoutCompleted = result.result() == ProcessResult::FinishedWithSuccess;
    });
    QTRY_VERIFY(checkoutCompleted);
    QTRY_COMPARE(model->fullName(model->currentBranch(), true),
                 QString("refs/remotes/origin/remote-only"));
    QCOMPARE(firstProxy->mapFromSource(model->currentBranch()).data(Qt::FontRole).value<QFont>().bold(),
             true);
    QCOMPARE(secondProxy->mapFromSource(model->currentBranch()).data(Qt::FontRole).value<QFont>().bold(),
             true);
    QSignalSpy remoteRefreshSpy(model, &QAbstractItemModel::modelReset);
    model->refreshCurrentRepository();
    QTRY_COMPARE(remoteRefreshSpy.count(), 1);
    QTRY_COMPARE(model->fullName(model->currentBranch(), true),
                 QString("refs/remotes/origin/remote-only"));
    const QModelIndex localAgain = findBranch("refs/heads/second-only");
    QVERIFY(localAgain.isValid());
    model->checkoutBranch(localAgain);
    QTRY_COMPARE(model->fullName(model->currentBranch(), true), QString("refs/heads/second-only"));

    model->setRefreshBlocked(true);
    auto unblockPendingRefresh = qScopeGuard([model] {
        model->setRefreshBlocked(false);
    });
    model->setRepository(first);
    QCOMPARE(model->repository(), second);
    model->setTagsIncluded(!settings().showTags());
    QCOMPARE(model->repository(), second);
    model->refreshIfSame(second); // An old-repository notification must not replace the switch.
    model->refreshCurrentRepository(); // Refresh action still targets the pending repository.
    model->setRefreshBlocked(false);
    unblockPendingRefresh.dismiss();
    QTRY_VERIFY(model->localBranchNames().contains("first-only"));
}

void GitTest::testBranchViewVisibility()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("test\n")));
    QVERIFY(runGit({"add", "file.txt"}));
    QVERIFY(runGit({"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));
    QVERIFY(runGit({"branch", "visible-test"}));

    BranchViewFactory *factory = nullptr;
    for (Core::INavigationWidgetFactory *candidate : Core::INavigationWidgetFactory::allNavigationFactories()) {
        if (candidate->id() == Constants::GIT_BRANCH_VIEW_ID) {
            factory = static_cast<BranchViewFactory *>(candidate);
            break;
        }
    }
    QVERIFY(factory);

    Core::INavigationWidgetFactory *navigationFactory = factory;
    const Core::NavigationView firstNavigation = navigationFactory->createWidget();
    std::unique_ptr<BranchView> firstView(static_cast<BranchView *>(firstNavigation.widget));
    const auto firstButtonsCleanup = qScopeGuard([&] {
        qDeleteAll(firstNavigation.dockToolBarWidgets);
    });
    auto tree = firstView->findChild<QTreeView *>();
    QVERIFY(tree);
    auto model = qobject_cast<BranchModel *>(
        qobject_cast<QAbstractProxyModel *>(tree->model())->sourceModel());
    QVERIFY(model);
    const FilePath originalRepository = model->repository();
    const QScopeGuard restoreRepository([factory, model, originalRepository] {
        QSignalSpy finished(model, &BranchModel::refreshFinished);
        factory->refresh(originalRepository);
        model->setRepository(originalRepository);
        QTRY_VERIFY(!finished.isEmpty());
    });

    factory->refresh(repository);
    QCOMPARE(model->repository(), originalRepository); // Hidden views do not fetch refs.
    firstView->show();
    QTRY_VERIFY(model->localBranchNames().contains("visible-test"));

    const QModelIndex localBranches = tree->model()->index(0, 0);
    QVERIFY(localBranches.isValid());
    tree->collapse(localBranches);
    tree->selectionModel()->setCurrentIndex(localBranches, QItemSelectionModel::ClearAndSelect);
    QCOMPARE(tree->selectionModel()->currentIndex(), localBranches);
    QSignalSpy resetSpy(model, &QAbstractItemModel::modelReset);
    QSignalSpy refreshSpy(model, &BranchModel::refreshStarted);

    const Core::NavigationView secondNavigation = navigationFactory->createWidget();
    std::unique_ptr<BranchView> secondView(static_cast<BranchView *>(secondNavigation.widget));
    const auto secondButtonsCleanup = qScopeGuard([&] {
        qDeleteAll(secondNavigation.dockToolBarWidgets);
    });
    secondView->show();
    QCOMPARE(refreshSpy.count(), 0);
    QCOMPARE(resetSpy.count(), 0);
    QVERIFY(!tree->isExpanded(localBranches));
    QCOMPARE(tree->selectionModel()->currentIndex(), localBranches);

    firstView->hide();
    secondView->hide();
    IEditor *editor = EditorManager::openEditor(repository / "file.txt");
    QVERIFY(editor);
    const QScopeGuard closeEditor([editor] {
        EditorManager::closeEditors({editor}, false);
    });
    QTRY_COMPARE(currentState().topLevel(), repository);

    factory->refresh({});
    QCOMPARE(model->repository(), repository); // The last hidden view keeps its cached model.
    firstView->show();
    QVERIFY(model->repository().isEmpty());
}

void GitTest::testBranchRefreshError()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("Requires a POSIX shell wrapper for Git.");

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("test\n")));
    QVERIFY(runGit({"add", "file.txt"}));
    QVERIFY(runGit({"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));
    const FilePath gitExecutable = settings().gitExecutable().value_or(FilePath{});
    QVERIFY(!gitExecutable.isEmpty());
    const FilePath wrapper = repository / "git-wrapper";
    const QByteArray script = "#!/bin/sh\n"
                              "for arg in \"$@\"; do\n"
                              "  if [ \"$arg\" = for-each-ref ]; then\n"
                              "    echo 'forced ref failure' >&2\n"
                              "    exit 23\n"
                              "  fi\n"
                              "done\n"
                              "exec '" + gitExecutable.path().toUtf8() + "' \"$@\"\n";
    QVERIFY(bool(wrapper.writeFileContents(script)));
    QVERIFY(QFile::setPermissions(wrapper.toFSPathString(),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner));
    const auto restoreGit = qScopeGuard([gitExecutable] {
        settings().resolvedBinPath = gitExecutable;
    });
    settings().resolvedBinPath = wrapper;
    settings().tryResolve = false;

    auto output = VcsOutputWindow::instance()->outputWindows().first();
    output->clear();
    BranchModel model;
    QSignalSpy refreshStartedSpy(&model, &BranchModel::refreshStarted);
    QSignalSpy refreshFinishedSpy(&model, &BranchModel::refreshFinished);
    model.refresh(repository, BranchModel::ShowError::Yes);
    QTRY_VERIFY(output->toPlainText().contains("Cannot run \"git for-each-ref\""));
    if (!output->toPlainText().contains("Cannot run \"git for-each-ref\""))
        qDebug() << "Branch refresh output:" << output->toPlainText();
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshFinishedSpy.takeFirst().at(0).toBool(), false);

    const QString outputAfterFailure = output->toPlainText();
    model.refresh(repository, BranchModel::ShowError::No, BranchModel::RefreshMode::IfChanged);
    QCOMPARE(refreshStartedSpy.size(), 2);
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshFinishedSpy.takeFirst().at(0).toBool(), false);
    QCOMPARE(output->toPlainText(), outputAfterFailure);
}

void GitTest::testBranchViewRefreshErrorOnRepositoryChange()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("Requires a POSIX shell wrapper for Git.");

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path()) / "repository";
    const FilePath failingRepository = FilePath::fromString(temporaryDir.path()) / "failing";
    QVERIFY(repository.createDir());
    QVERIFY(failingRepository.createDir());
    const auto runGit = [](const FilePath &workingDirectory, const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(workingDirectory, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit(repository, {"init", "."}));
    QVERIFY(runGit(repository, {"config", "user.email", "test@test"}));
    QVERIFY(runGit(repository, {"config", "user.name", "test"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("test\n")));
    QVERIFY(runGit(repository, {"add", "file.txt"}));
    QVERIFY(runGit(repository, {"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));
    QVERIFY(runGit(repository, {"branch", "visible-test"}));
    QVERIFY(runGit(failingRepository, {"init", "."}));
    QVERIFY(runGit(failingRepository, {"config", "user.email", "test@test"}));
    QVERIFY(runGit(failingRepository, {"config", "user.name", "test"}));
    QVERIFY(bool((failingRepository / "file.txt").writeFileContents("test\n")));
    QVERIFY(runGit(failingRepository, {"add", "file.txt"}));
    QVERIFY(runGit(failingRepository, {"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));

    BranchViewFactory *factory = nullptr;
    for (Core::INavigationWidgetFactory *candidate : Core::INavigationWidgetFactory::allNavigationFactories()) {
        if (candidate->id() == Constants::GIT_BRANCH_VIEW_ID) {
            factory = static_cast<BranchViewFactory *>(candidate);
            break;
        }
    }
    QVERIFY(factory);
    Core::INavigationWidgetFactory *navigationFactory = factory;
    const Core::NavigationView navigation = navigationFactory->createWidget();
    std::unique_ptr<BranchView> view(static_cast<BranchView *>(navigation.widget));
    const auto buttonsCleanup = qScopeGuard([&] { qDeleteAll(navigation.dockToolBarWidgets); });
    auto tree = view->findChild<QTreeView *>();
    QVERIFY(tree);
    auto proxy = qobject_cast<QAbstractProxyModel *>(tree->model());
    QVERIFY(proxy);
    BranchModel *model = qobject_cast<BranchModel *>(proxy->sourceModel());
    QVERIFY(model);
    const FilePath originalRepository = model->repository();
    const FilePath gitExecutable = settings().gitExecutable().value_or(FilePath{});
    QVERIFY(!gitExecutable.isEmpty());
    const bool tryResolve = settings().tryResolve;
    const QScopeGuard restore([factory, model, originalRepository, gitExecutable, tryResolve] {
        settings().resolvedBinPath = gitExecutable;
        settings().tryResolve = tryResolve;
        QSignalSpy finished(model, &BranchModel::refreshFinished);
        factory->refresh(originalRepository);
        QTRY_VERIFY(!finished.isEmpty());
    });

    QSignalSpy initialRefreshFinishedSpy(model, &BranchModel::refreshFinished);
    factory->refresh(repository);
    view->show();
    QTRY_VERIFY(model->localBranchNames().contains("visible-test"));
    QTRY_COMPARE(initialRefreshFinishedSpy.size(), 1);
    QCOMPARE(initialRefreshFinishedSpy.takeFirst().at(0).toBool(), true);

    const FilePath wrapper = FilePath::fromString(temporaryDir.path()) / "git-wrapper";
    const QByteArray script = "#!/bin/sh\n"
                              "for arg in \"$@\"; do\n"
                              "  if [ \"$arg\" = for-each-ref ]; then\n"
                              "    echo 'forced ref failure' >&2\n"
                              "    exit 23\n"
                              "  fi\n"
                              "done\n"
                              "exec '" + gitExecutable.path().toUtf8() + "' \"$@\"\n";
    QVERIFY(bool(wrapper.writeFileContents(script)));
    QVERIFY(QFile::setPermissions(wrapper.toFSPathString(),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner));
    settings().resolvedBinPath = wrapper;
    settings().tryResolve = false;

    QCOMPARE(model->repository(), repository);
    auto output = VcsOutputWindow::instance()->outputWindows().first();
    output->clear();
    QSignalSpy refreshResultReadySpy(model, &BranchModel::refreshResultReady);
    QSignalSpy refreshStartedSpy(model, &BranchModel::refreshStarted);
    QSignalSpy refreshFinishedSpy(model, &BranchModel::refreshFinished);
    factory->refresh(failingRepository);
    QCOMPARE(refreshStartedSpy.size(), 1);
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshResultReadySpy.takeFirst().at(0).toBool(), false);
    QVERIFY(output->toPlainText().contains("Cannot run \"git for-each-ref\""));
    QCOMPARE(refreshFinishedSpy.takeFirst().at(0).toBool(), false);

    const QString outputAfterFailure = output->toPlainText();
    factory->refresh(failingRepository);
    QCOMPARE(refreshStartedSpy.size(), 2);
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshFinishedSpy.takeFirst().at(0).toBool(), false);
    QCOMPARE(output->toPlainText(), outputAfterFailure);
}

void GitTest::testBranchRefreshIfChanged()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "-b", "main", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("test\n")));
    QVERIFY(runGit({"add", "file.txt"}));
    QVERIFY(runGit({"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));

    BranchModel model;
    QSignalSpy refreshStartedSpy(&model, &BranchModel::refreshStarted);
    QSignalSpy refreshFinishedSpy(&model, &BranchModel::refreshFinished);
    model.refresh(repository, BranchModel::ShowError::No,
                  BranchModel::RefreshMode::IfChanged);
    QCOMPARE(refreshStartedSpy.size(), 1);

    model.refresh(repository, BranchModel::ShowError::No,
                  BranchModel::RefreshMode::IfChanged);
    QCOMPARE(refreshStartedSpy.size(), 1);
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshFinishedSpy.first().at(0).toBool(), true);
}

void GitTest::testBranchRefreshRetry()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repository = FilePath::fromString(temporaryDir.path());

    BranchModel model;
    QSignalSpy refreshFinishedSpy(&model, &BranchModel::refreshFinished);
    model.refresh(repository, BranchModel::ShowError::No);
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshFinishedSpy.takeFirst().at(0).toBool(), false);

    const auto runGit = [repository](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repository, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "-b", "main", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(bool((repository / "file.txt").writeFileContents("test\n")));
    QVERIFY(runGit({"add", "file.txt"}));
    QVERIFY(runGit({"-c", "commit.gpgsign=false", "commit", "-m", "initial"}));

    model.setRepository(repository);
    QTRY_COMPARE(refreshFinishedSpy.size(), 1);
    QCOMPARE(refreshFinishedSpy.takeFirst().at(0).toBool(), true);
    QVERIFY(model.localBranchNames().contains("main"));
}

void GitTest::testMergeEditorBlameAnnotation()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repo = FilePath::fromString(directory.path()).canonicalPath();
    const FilePath file = repo / "file.txt";
    createConflictedRepo(repo, "local\n", {"file.txt"}, "unchanged\n");

    const bool previousBlame = settings().instantBlame();
    const bool previousSubject = settings().instantBlameShowSubject();
    const bool previousMergeTool = settings().useInternalMergeTool();
    const auto restore = qScopeGuard([=] {
        settings().instantBlame.setValue(previousBlame);
        settings().instantBlameShowSubject.setValue(previousSubject);
        settings().useInternalMergeTool.setValue(previousMergeTool);
    });
    settings().instantBlame.setValue(false);
    settings().instantBlameShowSubject.setValue(true);
    settings().useInternalMergeTool.setValue(true);

    gitClient().merge(repo, {"file.txt"});
    IEditor *editor = EditorManager::currentEditor();
    QVERIFY(editor);
    const auto cleanup = qScopeGuard([editor, file] {
        EditorManager::closeDocuments({editor->document()}, false);
        if (IDocument *document = DocumentModel::documentForFilePath(file))
            EditorManager::closeDocuments({document}, false);
    });
    QWidget *widget = editor->widget();
    QTRY_VERIFY(widget->findChild<TextEditorWidget *>("MergeEditor.Incoming"));
    const auto current = widget->findChild<TextEditorWidget *>("MergeEditor.Current");
    const auto incoming = widget->findChild<TextEditorWidget *>("MergeEditor.Incoming");
    QVERIFY(current);

    const auto annotation = [](TextEditorWidget *pane, int line = 1) {
        for (const TextMark *mark : pane->textDocument()->marks()) {
            if (mark->category().id == Id(Constants::TEXT_MARK_CATEGORY_BLAME)
                && mark->lineNumber() == line) {
                return mark->lineAnnotation();
            }
        }
        return QString();
    };
    settings().instantBlame.setValue(true);
    QTRY_VERIFY(annotation(current).endsWith("local"));
    QTRY_VERIFY(annotation(incoming).endsWith("side"));

    const QRect currentLine = current->cursorRect(QTextCursor(current->document()->begin()));
    const QPoint removedLine(currentLine.left() + 2,
                             currentLine.top() - currentLine.height() / 2);
    QVERIFY(current->viewport()->rect().contains(removedLine));
    const int halfWidth = current->viewport()->width() / 2;
    const QRect annotationArea(halfWidth, removedLine.y() - 2, halfWidth, 5);
    const QImage before = current->viewport()->grab(annotationArea).toImage();
    QTest::mouseClick(current->viewport(), Qt::LeftButton, Qt::NoModifier, removedLine);
    QTRY_VERIFY(current->viewport()->grab(annotationArea).toImage() != before);
    const auto baseAnnotationAvailable = [&] {
        QHelpEvent hover(QEvent::ToolTip, removedLine, current->viewport()->mapToGlobal(removedLine));
        QApplication::sendEvent(current->viewport(), &hover);
        return Utils::anyOf(QApplication::topLevelWidgets(), [](QWidget *window) {
            return window->isVisible() && (window->windowFlags() & Qt::WindowType_Mask) == Qt::ToolTip
                   && Utils::anyOf(window->findChildren<QLabel *>(), [](QLabel *label) {
                          const QString text = label->text();
                          return text.contains(">initial</p>")
                                 && text.contains("href=\"diffParent\"")
                                 && !text.contains("href=\"copyHash\"")
                                 && !text.contains("href=\"revert\"");
                      })
                   && Utils::anyOf(window->findChildren<QToolButton *>(), [](QToolButton *button) {
                          return button->toolTip() == "Copy Hash to Clipboard";
                      });
        });
    };
    QTRY_VERIFY(baseAnnotationAvailable());
    QVERIFY(annotation(current).isEmpty());
    QVERIFY(annotation(incoming).isEmpty());
    QTest::mouseClick(current->viewport(), Qt::LeftButton, Qt::NoModifier, currentLine.center());
    QTRY_VERIFY(annotation(current).endsWith("local"));
    QTRY_VERIFY(annotation(incoming).endsWith("side"));

    const auto result = widget->findChild<TextEditorWidget *>("MergeEditor.Result");
    QVERIFY(result);
    result->gotoLine(2);
    QTRY_VERIFY(annotation(result, 2).endsWith("initial"));
    result->gotoLine(1);
    QVERIFY(annotation(result, 2).isEmpty());
    QVERIFY(annotation(result).isEmpty());

    const auto showBase = editor->toolBar()->findChild<QAction *>("MergeEditor.ShowBase");
    QVERIFY(showBase);
    QVERIFY(showBase->isEnabled());
    showBase->trigger();
    const auto base = widget->findChild<TextEditorWidget *>("MergeEditor.Base");
    QVERIFY(base);
    QVERIFY(base->isReadOnly());
    QCOMPARE(base->toPlainText(), "base\nunchanged\n");
    QTRY_VERIFY(annotation(base).endsWith("initial"));

    settings().instantBlame.setValue(false);
    QVERIFY(annotation(current).isEmpty());
    QVERIFY(annotation(incoming).isEmpty());
    QVERIFY(annotation(base).isEmpty());
}

void GitTest::testMergeEditorFromFileLists_data()
{
    QTest::addColumn<QString>("entryPoint");
    QTest::newRow("commit-window") << QString("commit");
    QTest::newRow("changes-view") << QString("changes");
    QTest::newRow("conflict-dialog") << QString("dialog");
}

void GitTest::testMergeEditorFromFileLists()
{
    QFETCH(QString, entryPoint);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repo = FilePath::fromString(directory.path());
    const QStringList files{"file.txt", "second.txt"};
    createConflictedRepo(repo, "local\n", files);
    // The Creator preference must take precedence over Git's external tool.
    QVERIFY(gitClient().vcsSynchronousExec(repo, {"config", "merge.tool", "missing-tool"}).result()
            == ProcessResult::FinishedWithSuccess);
    const bool previous = settings().useInternalMergeTool();
    const auto restore = qScopeGuard([previous] {
        settings().useInternalMergeTool.setValue(previous);
    });
    settings().useInternalMergeTool.setValue(true);
    QList<QPointer<Core::IDocument>> opened;
    const auto cleanup = qScopeGuard([&opened, repo, files] {
        for (const QPointer<Core::IDocument> &document : opened) {
            if (document)
                EditorManager::closeDocuments({document}, false);
        }
        for (const QString &file : files) {
            if (Core::IDocument *document = Core::DocumentModel::documentForFilePath(repo / file))
                EditorManager::closeDocuments({document}, false);
        }
    });
    if (entryPoint == "commit") {
        GitSubmitEditor submit;
        CommitData data;
        data.panelInfo.repository = repo;
        for (const QString &file : files)
            data.files.append({UnmergedFile | ModifiedFile, file});
        submit.setCommitData(data);
        submit.diffSelectedRows({0, 1});
    } else if (entryPoint == "changes") {
        for (const QString &file : files)
            dd->diffChangedFile(repo, file, VcsFileStatus::Section::Conflicted);
    } else {
        bool enabled = false;
        QTimer::singleShot(0, this, [&enabled] {
            auto dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            for (QAbstractButton *button : dialog->buttons()) {
                if (button->text().contains("Merge Tool")) {
                    enabled = button->isEnabled();
                    if (enabled)
                        button->click();
                    else
                        dialog->reject();
                    return;
                }
            }
            dialog->reject();
        });
        gitClient().handleMergeConflicts(repo, {}, files, "merge");
        QVERIFY(enabled);
    }
    for (const QString &file : files) {
        IEditor *editor = Utils::findOrDefault(
            Core::DocumentModel::editorsForOpenedDocuments(), [&file](IEditor *candidate) {
                return candidate->document()->displayName() == file + " (Merge)";
            });
        QVERIFY(editor);
        opened.append(editor->document());
        QTRY_VERIFY(editor->widget()->findChild<QToolButton *>("MergeEditor.Conflict.0.Current"));
        // Opening the same conflict again must keep its existing merge editor.
        gitClient().merge(repo, {file});
        QCOMPARE(EditorManager::currentEditor(), editor);
        QCOMPARE((repo / file).fileContents().value_or(QByteArray()).count("<<<<<<<"), 1);
    }
}

void GitTest::testMergeEditorTextSwitching_data()
{
    QTest::addColumn<bool>("crlf");
    QTest::newRow("LF") << false;
    QTest::newRow("CRLF") << true;
}

void GitTest::testMergeEditorTextSwitching()
{
    QFETCH(bool, crlf);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repo = FilePath::fromString(directory.path()).canonicalPath();
    createConflictedRepo(repo);
    const FilePath file = repo / "file.txt";
    const auto contents = file.fileContents();
    QVERIFY(contents);
    QByteArray diskText = *contents;
    diskText.replace("\r\n", "\n");
    const QString editorText = QString::fromUtf8(diskText);
    if (crlf)
        diskText.replace("\n", "\r\n");
    QVERIFY(file.writeFileContents(diskText));
    QList<QPointer<Core::IDocument>> opened;
    const auto cleanup = qScopeGuard([&opened, file] {
        for (const QPointer<Core::IDocument> &document : opened) {
            if (document)
                EditorManager::closeDocuments({document}, false);
        }
        if (Core::IDocument *document = Core::DocumentModel::documentForFilePath(file))
            EditorManager::closeDocuments({document}, false);
    });
    gitClient().openMergeEditor(repo, "file.txt");
    IEditor *mergeEditor = EditorManager::currentEditor();
    QVERIFY(mergeEditor);
    opened.append(mergeEditor->document());
    auto result = mergeEditor->widget()->findChild<TextEditor::TextEditorWidget *>("MergeEditor.Result");
    QVERIFY(result);
    QTRY_VERIFY(result->findChild<QToolButton *>("MergeEditor.Conflict.0.Current"));
    QTextCursor cursor(result->document());
    cursor.insertText("from merge\n");
    auto textAction = mergeEditor->toolBar()->findChild<QAction *>("MergeEditor.EditAsText");
    QVERIFY(textAction);
    textAction->trigger();
    auto textEditor = qobject_cast<TextEditor::BaseTextEditor *>(EditorManager::currentEditor());
    QVERIFY(textEditor);
    QCOMPARE(textEditor->document()->filePath(), file);
    QCOMPARE(textEditor->editorWidget()->toPlainText(), "from merge\n" + editorText);
    QVERIFY(textEditor->document()->isModified());
    QCOMPARE(textEditor->editorWidget()->textCursor().blockNumber(), 1);
    QCOMPARE(file.fileContents().value_or(QByteArray()), diskText);
    cursor = QTextCursor(textEditor->editorWidget()->document());
    cursor.insertText("from text\n");

    // Explicitly switching back works independently of the default tool preference.
    const bool previous = settings().useInternalMergeTool();
    const auto restore = qScopeGuard([previous] {
        settings().useInternalMergeTool.setValue(previous);
    });
    settings().useInternalMergeTool.setValue(false);
    Command *command = ActionManager::command("Git.OpenMergeEditor");
    QVERIFY(command);
    QTRY_VERIFY(command->action()->isEnabled());
    command->action()->trigger();
    QTRY_VERIFY(EditorManager::currentEditor() != textEditor);
    mergeEditor = EditorManager::currentEditor();
    opened.append(mergeEditor->document());
    result = mergeEditor->widget()->findChild<TextEditor::TextEditorWidget *>("MergeEditor.Result");
    QVERIFY(result);
    QVERIFY(result->toPlainText().startsWith("from text\nfrom merge\n"));
    QTRY_VERIFY(result->findChild<QToolButton *>("MergeEditor.Conflict.0.Current"));
    result->findChild<QToolButton *>("MergeEditor.Conflict.0.Current")->click();
    mergeEditor->toolBar()->findChild<QAction *>("MergeEditor.EditAsText")->trigger();
    QCOMPARE(EditorManager::currentEditor(), textEditor);
    QCOMPARE(textEditor->editorWidget()->toPlainText(), QString("from text\nfrom merge\nlocal\n"));
    QVERIFY(textEditor->document()->isModified());
    QCOMPARE(file.fileContents().value_or(QByteArray()), diskText);
    QVERIFY(!gitClient().vcsSynchronousExec(repo, {"ls-files", "--unmerged"}).cleanedStdOut().isEmpty());
}

void GitTest::testMergeEditorTextSwitchingAfterSourceClosed()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repo = FilePath::fromString(directory.path());
    createConflictedRepo(repo);
    const FilePath file = repo / "file.txt";
    const QByteArray diskText = file.fileContents().value_or(QByteArray());
    QList<QPointer<Core::IDocument>> opened;
    const auto cleanup = qScopeGuard([&opened, file] {
        for (const QPointer<Core::IDocument> &document : opened) {
            if (document)
                EditorManager::closeDocuments({document}, false);
        }
        if (Core::IDocument *document = Core::DocumentModel::documentForFilePath(file))
            EditorManager::closeDocuments({document}, false);
    });

    gitClient().openMergeEditor(repo, "file.txt");
    IEditor *mergeEditor = EditorManager::currentEditor();
    QVERIFY(mergeEditor);
    QPointer<IEditor> mergeEditorGuard = mergeEditor;
    opened.append(mergeEditor->document());
    auto result = mergeEditor->widget()->findChild<TextEditor::TextEditorWidget *>(
        "MergeEditor.Result");
    QVERIFY(result);
    QTRY_VERIFY(result->findChild<QToolButton *>("MergeEditor.Conflict.0.Current"));
    result->findChild<QToolButton *>("MergeEditor.Conflict.0.Current")->click();

    Core::IDocument *sourceDocument = Core::DocumentModel::documentForFilePath(file);
    QVERIFY(sourceDocument);
    QVERIFY(EditorManager::closeDocuments({sourceDocument}, false));

    auto textAction = mergeEditor->toolBar()->findChild<QAction *>("MergeEditor.EditAsText");
    QVERIFY(textAction);
    textAction->trigger();
    auto textEditor = qobject_cast<TextEditor::BaseTextEditor *>(EditorManager::currentEditor());
    QVERIFY(textEditor);
    QCOMPARE(textEditor->document()->filePath(), file);
    QCOMPARE(textEditor->editorWidget()->toPlainText(), "local\n");
    QVERIFY(textEditor->document()->isModified());
    QCOMPARE(file.fileContents().value_or(QByteArray()), diskText);
    QVERIFY(mergeEditorGuard.isNull());
}

void GitTest::testMergeWithoutToolOpensMergeEditor_data()
{
    QTest::addColumn<QString>("operation");
    QTest::newRow("merge") << QString("merge");
    QTest::newRow("rebase") << QString("rebase");
    QTest::newRow("cherry-pick") << QString("cherry-pick");
    QTest::newRow("revert") << QString("revert");
}

void GitTest::testMergeWithoutToolOpensMergeEditor()
{
    QFETCH(QString, operation);
    const bool atomicSaveWasDisabled = FileUtils::atomicSaveDisabled();
    const auto restoreAtomicSave = qScopeGuard([atomicSaveWasDisabled] {
        FileUtils::setAtomicSaveDisabled(atomicSaveWasDisabled);
    });
    FileUtils::setAtomicSaveDisabled(true);
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const QByteArray local = "local \x1b[31mred\x1b[0m\n";
    createConflictedRepo(repo, local);
    if (operation != "merge") {
        QVERIFY(gitClient().vcsSynchronousExec(repo, {"merge", "--abort"}).result()
                == ProcessResult::FinishedWithSuccess);
        const QStringList arguments = operation == "revert"
                                          ? QStringList{"revert", "side"}
                                          : QStringList{operation, "side"};
        QVERIFY(gitClient().vcsSynchronousExec(repo, arguments).result()
                != ProcessResult::FinishedWithSuccess);
    }
    const FilePath file = repo / "file.txt";
    const auto conflictedContents = file.fileContents();
    QVERIFY(conflictedContents);
    QVERIFY(file.writeFileContents(QByteArray("??????\n") + *conflictedContents));

    // An explicitly empty repository setting takes precedence over a possible
    // user-wide merge tool, making the fallback deterministic.
    QVERIFY(gitClient().vcsSynchronousExec(repo, {"config", "merge.tool", ""}).result()
            == ProcessResult::FinishedWithSuccess);
    gitClient().merge(repo);

    QTRY_VERIFY(EditorManager::currentEditor()
                && EditorManager::currentEditor()->document()->displayName()
                       == QString("file.txt (Merge)"));
    QToolBar *toolBar = qobject_cast<QToolBar *>(EditorManager::currentEditor()->toolBar());
    QVERIFY(toolBar);
    QAction *useCurrent = Utils::findOrDefault(toolBar->actions(), [](QAction *action) {
        return action->text() == "Use Current";
    });
    QAction *markResolved = Utils::findOrDefault(toolBar->actions(), [](QAction *action) {
        return action->text() == "Mark Resolved";
    });
    QVERIFY(useCurrent);
    QVERIFY(markResolved);
    QTRY_VERIFY(useCurrent->isEnabled());
    const QString incomingRef = QString::fromLatin1(operation == "merge" ? "MERGE_HEAD"
                                : operation == "rebase" ? "REBASE_HEAD"
                                : operation == "cherry-pick" ? "CHERRY_PICK_HEAD"
                                : "Parent of the commit being reverted");
    QVERIFY(Utils::anyOf(EditorManager::currentEditor()->widget()->findChildren<QLabel *>(),
                         [](QLabel *label) {
        return label->text().startsWith("Current:") && label->text().contains("HEAD");
    }));
    QVERIFY(Utils::anyOf(EditorManager::currentEditor()->widget()->findChildren<QLabel *>(),
                         [&incomingRef](QLabel *label) {
        return label->text().startsWith("Incoming:") && label->text().contains(incomingRef);
    }));
    useCurrent->trigger();
    QTRY_VERIFY(markResolved->isEnabled());
    markResolved->trigger();
    QTRY_VERIFY(!markResolved->isEnabled());
    QTRY_VERIFY(gitClient().vcsSynchronousExec(repo, {"ls-files", "--unmerged"})
                    .cleanedStdOut().isEmpty());
    QCOMPARE(file.fileContents().value_or(QByteArray()), QByteArray("??????\n") + (operation == "rebase" ? QByteArray("side\n") : local));
    QVERIFY(EditorManager::closeDocuments({EditorManager::currentDocument()}, false));
}

void GitTest::testMergeEditorStagesGitHunks_data()
{
    QTest::addColumn<QByteArray>("base");
    QTest::addColumn<QByteArray>("ours");
    QTest::addColumn<QByteArray>("theirs");
    QTest::addColumn<bool>("changeMode");
    QTest::newRow("trimmed")
        << QByteArray("header\r\nbase\r\nfooter\r\n")
        << QByteArray("header\r\nleading\r\nours\r\ntrailing\r\nfooter\r\n")
        << QByteArray("header\r\nleading\r\nincoming  \r\ntrailing\r\nfooter\r\n")
        << !HostOsInfo::isWindowsHost();
    QTest::newRow("joined")
        << QByteArray("header\nbase one\ncommon\nbase two\nfooter\n")
        << QByteArray("header\nours one\ncommon\nours two\nfooter\n")
        << QByteArray("header\nincoming one\ncommon\nincoming two  \nfooter\n")
        << false;
}

void GitTest::testMergeEditorStagesGitHunks()
{
    QFETCH(QByteArray, base);
    QFETCH(QByteArray, ours);
    QFETCH(QByteArray, theirs);
    QFETCH(bool, changeMode);
    const QByteArray editedContents = theirs.contains("\r\n") ? QByteArray("edited\r\n")
                                                                 : QByteArray("edited\n");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath repo = FilePath::fromString(directory.path());
    const auto runGit = [repo](const QStringList &args) {
        return gitClient().vcsSynchronousExec(repo, args, RunFlag::NoOutput);
    };
    const auto ok = [&runGit](const QStringList &args) {
        return runGit(args).result() == ProcessResult::FinishedWithSuccess;
    };
    const FilePath file = repo / "file.txt";
    QVERIFY(ok({"init", "-b", "main", "."}));
    QVERIFY(ok({"config", "user.email", "test@test"}));
    QVERIFY(ok({"config", "user.name", "test"}));
    QVERIFY(ok({"config", "commit.gpgsign", "false"}));
    QVERIFY(ok({"config", "core.autocrlf", "false"}));
    QVERIFY(ok({"config", "merge.conflictStyle", "merge"}));
    QVERIFY(ok({"config", "merge.tool", ""}));
    QVERIFY((repo / ".gitattributes").writeFileContents("file.txt -text whitespace\n"));
    QVERIFY(file.writeFileContents(base));
    QVERIFY(ok({"add", "."}));
    QVERIFY(ok({"commit", "-m", "base"}));
    QVERIFY(ok({"checkout", "-b", "side"}));
    QVERIFY(file.writeFileContents(theirs));
    QVERIFY(ok({"commit", "-am", "side"}));
    QVERIFY(ok({"checkout", "main"}));
    QVERIFY(file.writeFileContents(ours));
    QVERIFY(ok({"add", "file.txt"}));
    if (changeMode) {
        QVERIFY(file.setPermissions(file.permissions() | QFile::ExeOwner));
        QVERIFY(ok({"update-index", "--chmod=+x", "file.txt"}));
    }
    QVERIFY(ok({"commit", "-m", "current"}));
    QVERIFY(!ok({"merge", "side"}));
    const QByteArray conflicted = file.fileContents().value_or(QByteArray());
    QCOMPARE(conflicted.count("<<<<<<< "), 1);

    gitClient().merge(repo);
    QTRY_VERIFY(EditorManager::currentEditor()
                && EditorManager::currentEditor()->document()->displayName() == "file.txt (Merge)");
    IEditor *editor = EditorManager::currentEditor();
    const auto toolbar = qobject_cast<QToolBar *>(editor->toolBar());
    QVERIFY(toolbar);
    const auto action = [toolbar](const QString &text) {
        return Utils::findOrDefault(toolbar->actions(), [&text](QAction *item) {
            return item->text() == text;
        });
    };
    QAction *useIncoming = action("Use Incoming");
    QAction *markResolved = action("Mark Resolved");
    QVERIFY(useIncoming);
    QVERIFY(markResolved);
    QTRY_VERIFY(useIncoming->isEnabled());
    useIncoming->trigger();
    auto *resultWidget = editor->widget()->findChild<TextEditorWidget *>("MergeEditor.Result");
    QVERIFY(resultWidget);
    QTRY_VERIFY(!resultWidget->toPlainText().contains("<<<<<<< "));
    QTRY_VERIFY(markResolved->isEnabled());
    markResolved->trigger();
    QTRY_VERIFY(runGit({"ls-files", "--unmerged"}).cleanedStdOut().isEmpty());
    QCOMPARE(runGit({"show", ":file.txt"}).rawStdOut(), theirs);
    QTextCursor resultCursor(resultWidget->document());
    resultCursor.select(QTextCursor::Document);
    resultCursor.insertText("edited\n");
    QCOMPARE(resultWidget->toPlainText(), QString("edited\n"));
    QTRY_VERIFY(editor->document()->isModified());
    QTRY_VERIFY(markResolved->isEnabled());
    markResolved->trigger();
    QTRY_COMPARE(file.fileContents().value_or(QByteArray()), editedContents);
    QTRY_VERIFY(runGit({"ls-files", "--unmerged"}).cleanedStdOut().isEmpty());
    QTRY_COMPARE(runGit({"show", ":file.txt"}).rawStdOut(), editedContents);
    const QString stage = runGit({"ls-files", "--stage", "--", "file.txt"}).cleanedStdOut();
    QVERIFY(stage.startsWith(changeMode ? "100755 " : "100644 "));
    QVERIFY(EditorManager::closeDocuments({editor->document()}, false));
}

void GitTest::testAddFileHandler()
{
    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repo](const QStringList &arguments) {
        return gitClient().vcsSynchronousExec(repo, arguments).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY((repo / "file.txt").writeFileContents("content\n"));

    bool callbackCalled = false;
    bool succeeded = false;
    gitClient().addFile(
        repo, "file.txt", [&callbackCalled, &succeeded](const CommandResult &result) {
            callbackCalled = true;
            succeeded = result.result() == ProcessResult::FinishedWithSuccess;
        });
    QTRY_VERIFY(callbackCalled);
    QVERIFY(succeeded);
    QCOMPARE(gitClient().vcsSynchronousExec(repo, {"diff", "--cached", "--name-only"})
                 .cleanedStdOut()
                 .trimmed(),
             QString("file.txt"));
}

void GitTest::testGerritEscape_data()
{
    QTest::addColumn<QString>("focusWidget");
    QTest::newRow("query") << QString("query");
    QTest::newRow("filter") << QString("filter");
    QTest::newRow("changes") << QString("changes");
}

void GitTest::testGerritEscape()
{
    QFETCH(QString, focusWidget);
    using namespace Gerrit::Internal;

    GerritDialog dialog(std::make_shared<GerritServer>(), {}, ICore::dialogParent());
    QAction competingEscape(&dialog);
    competingEscape.setShortcut(QKeySequence(Qt::Key_Escape));
    competingEscape.setShortcutContext(Qt::ApplicationShortcut);
    dialog.addAction(&competingEscape);
    QSignalSpy rejected(&dialog, &QDialog::rejected);
    QSignalSpy activated(&competingEscape, &QAction::triggered);

    QWidget *widget = dialog.findChild<QWidget *>(focusWidget);
    QVERIFY(widget);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    dialog.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&dialog));
    widget->setFocus();
    QTRY_VERIFY(widget->hasFocus());
    QTest::keyClick(widget, Qt::Key_Escape);
    QCOMPARE(rejected.count(), 1);
    QCOMPARE(activated.count(), 0);
    QVERIFY(!dialog.isVisible());
}

void GitTest::testGerritFiltering()
{
    using namespace Gerrit::Internal;

    auto server = std::make_shared<GerritServer>();
    server->host = "invalid-command";
    GerritDialog dialog(server, {});
    auto model = dialog.findChild<GerritModel *>();
    auto tree = dialog.findChild<QTreeView *>();
    auto proxy = dialog.findChild<QSortFilterProxyModel *>();
    QVERIFY(model);
    QVERIFY(tree);
    QVERIFY(proxy);

    auto filter = dialog.findChild<FancyLineEdit *>("filter");
    QVERIFY(filter);

    const FilePath ssh = gerritSettings().ssh;
    const auto restoreSsh = qScopeGuard([ssh] { gerritSettings().ssh = ssh; });
    // Run Git in place of SSH to complete the query without contacting a server.
    gerritSettings().ssh = gitClient().vcsBinary({});
    QVERIFY(!gerritSettings().ssh.isEmpty());
    dialog.refresh();
    QTRY_COMPARE(model->state(), GerritModel::Idle);

    const auto createItem = [](int number, const QString &text) {
        auto item = new QStandardItem(QString::number(number));
        auto change = std::make_shared<GerritChange>();
        change->number = number;
        item->setData(QVariant::fromValue(change), GerritModel::GerritChangeRole);
        item->setData(text, GerritModel::FilterRole);
        return item;
    };
    auto parent = createItem(200, "parent child");
    parent->appendRow(createItem(201, "child"));
    model->appendRow(parent);
    model->appendRow(createItem(100, "other"));
    model->refreshStateChanged(false);

    QCOMPARE(proxy->rowCount(), 2);
    QVERIFY(tree->isExpanded(proxy->index(0, 0)));

    filter->setText("no matching change");
    QCOMPARE(proxy->rowCount(), 0);
    filter->clear();

    QCOMPARE(proxy->rowCount(), 2);
    QCOMPARE(proxy->index(0, 0).data().toString(), "200");
    QCOMPARE(proxy->index(1, 0).data().toString(), "100");
    const QModelIndex parentIndex = proxy->index(0, 0);
    QCOMPARE(proxy->rowCount(parentIndex), 1);
    QCOMPARE(proxy->index(0, 0, parentIndex).data().toString(), "201");
    QVERIFY(tree->isExpanded(parentIndex));

    filter->setText("child");
    QCOMPARE(proxy->rowCount(), 1);
    QVERIFY(tree->isExpanded(proxy->index(0, 0)));
    QCOMPARE(proxy->rowCount(proxy->index(0, 0)), 1);
}

void GitTest::testCommitMessageHighlighting_data()
{
    QTest::addColumn<bool>("show");
    QTest::addColumn<QStringList>("arguments");
    QTest::newRow("log") << false << QStringList{};
    QTest::newRow("log-patch") << false << QStringList{"--patch"};
    QTest::newRow("log-graph") << false << QStringList{"--graph"};
    QTest::newRow("show") << true << QStringList{};
}

void GitTest::testCommitMessageHighlighting()
{
    QFETCH(bool, show);
    QFETCH(QStringList, arguments);

    QTemporaryDir temporaryDir;
    QVERIFY(temporaryDir.isValid());
    const FilePath repo = FilePath::fromString(temporaryDir.path());
    const auto runGit = [repo](const QStringList &args) {
        return gitClient().vcsSynchronousExec(repo, args).result()
               == ProcessResult::FinishedWithSuccess;
    };
    QVERIFY(runGit({"init", "."}));
    QVERIFY(runGit({"config", "user.email", "test@test"}));
    QVERIFY(runGit({"config", "user.name", "test"}));
    QVERIFY(runGit({"config", "commit.gpgsign", "false"}));
    QVERIFY((repo / "file.txt").writeFileContents("Change-Id: patch content\n"));
    QVERIFY(runGit({"add", "file.txt"}));
    const QString hash = "baaefcf1235fb8d6651ac7ca3c227152535e0423";
    const QString cherryPickHash = "9195f056e3b654a0d759109ae9cf36729d53b565";
    const QString secondCherryPickHash = "2be7e981f2b36eae350029b61d664e551c225";
    const QString message = "QUIP-32: Highlight commit footers\n\n"
                            "Task-number: mentioned in the body\nMore prose follows.\n\n"
                            "Fixes: body example\n\nMore prose after a blank line.\n\n"
                            "Note: ordinary prose\n"
                            "Reviewed-by: body example\n\nAmends " + hash + ".\n\n"
                            "Assisted-by: OpenAI codex\n"
                            "Task-number: QTCREATORBUG-12345\n"
                            "Custom-footer: arbitrary trailer\n"
                            "Another-footer:no space after the colon\n"
                            "Fixes: QTCREATORBUG-54321\n"
                            "Change-Id: I0123456789012345678901234567890123456789\n"
                            "Reviewed-by: Test Reviewer\n"
                            "(cherry picked from commit " + cherryPickHash + ")\n"
                            "Reviewed-by: Cherry-pick Bot\n"
                            "(cherry picked from commit " + secondCherryPickHash + ")";
    QVERIFY(runGit({"commit", "-m", message}));

    if (show)
        gitClient().show(repo, "HEAD");
    else
        gitClient().log(repo, {}, false, arguments);

    TextEditorWidget *widget = nullptr;
    QTRY_VERIFY(EditorManager::currentEditor());
    if (show) {
        QTRY_VERIFY((widget = EditorManager::currentEditor()->widget()
                                 ->findChild<VcsBaseDescriptionEditorWidget *>()));
    } else {
        widget = EditorManager::currentEditor()->widget()->findChild<GitEditorWidget *>();
        QVERIFY(widget);
    }
    QTRY_VERIFY(widget->toPlainText().contains("Change-Id: I0123456789"));
    FontSettingsData fontSettings = widget->textDocument()->fontSettings();
    ColorScheme scheme = fontSettings.colorScheme();
    TextEditor::Format footerFormat = scheme.formatFor(C_LOG_AUTHOR_NAME);
    footerFormat.setItalic(!scheme.formatFor(C_LABEL).italic());
    scheme.formatFor(C_LOG_COMMIT_FOOTER) = footerFormat;
    fontSettings.setColorScheme(scheme);
    widget->textDocument()->setFontSettings(fontSettings);
    widget->textDocument()->triggerPendingUpdates();
    widget->textDocument()->syntaxHighlighter()->rehighlight();

    const auto syntaxFormat = [widget](const QString &text) {
        const QTextCursor cursor = widget->document()->find(text);
        if (cursor.isNull())
            return QTextCharFormat{};
        const QTextBlock block = cursor.block();
        const int offset = cursor.selectionStart() - block.position();
        for (const QTextLayout::FormatRange &range : block.layout()->formats()) {
            if (offset >= range.start && offset < range.start + range.length)
                return range.format;
        }
        return QTextCharFormat{};
    };
    const QStringList labels = {"Amends", "Assisted-by:", "Task-number: QTC", "Fixes: QTC",
                                "Custom-footer:", "Another-footer:", "Change-Id: I", "Reviewed-by: Test",
                                "Reviewed-by: Cherry", "cherry picked"};
    const QTextCharFormat expectedFooterFormat = fontSettings.toTextCharFormat(C_LOG_COMMIT_FOOTER);
    for (const QString &label : labels) {
        QCOMPARE(syntaxFormat(label).foreground(), expectedFooterFormat.foreground());
        QCOMPARE(syntaxFormat(label).fontItalic(), expectedFooterFormat.fontItalic());
    }
    QVERIFY(!syntaxFormat(hash).hasProperty(QTextFormat::ForegroundBrush));
    QVERIFY(!syntaxFormat(hash).fontUnderline());
    QVERIFY(!syntaxFormat("from commit").hasProperty(QTextFormat::ForegroundBrush));
    for (const QString &cherryHash : QStringList{cherryPickHash, secondCherryPickHash}) {
        QVERIFY(!syntaxFormat(cherryHash).hasProperty(QTextFormat::ForegroundBrush));
        QVERIFY(!syntaxFormat(cherryHash).fontUnderline());
    }
    QVERIFY(!syntaxFormat("OpenAI codex").hasProperty(QTextFormat::ForegroundBrush));
    QVERIFY(!syntaxFormat("Note: ordinary prose").hasProperty(QTextFormat::ForegroundBrush));
    QVERIFY(!syntaxFormat("QUIP-32:").hasProperty(QTextFormat::ForegroundBrush));
    QVERIFY(!syntaxFormat("Task-number: mentioned").hasProperty(QTextFormat::ForegroundBrush));
    QVERIFY(!syntaxFormat("Fixes: body example").hasProperty(QTextFormat::ForegroundBrush));
    QVERIFY(!syntaxFormat("Reviewed-by: body example").hasProperty(QTextFormat::ForegroundBrush));
    if (arguments.contains("--patch"))
        QCOMPARE(syntaxFormat("Change-Id: patch content").foreground(),
                 fontSettings.toTextCharFormat(C_ADDED_LINE).foreground());

    const auto hoverText = [widget](const QString &text) {
        QTextCursor cursor = widget->document()->find(text);
        cursor.setPosition(cursor.selectionStart() + 1);
        widget->setTextCursor(cursor);
        widget->ensureCursorVisible();
        const QPoint position = widget->cursorRect(cursor).center();
        QMouseEvent event(QEvent::MouseMove, QPointF(position),
                          QPointF(widget->viewport()->mapToGlobal(position)),
                          Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(widget->viewport(), &event);
    };
    for (const QString &reference : QStringList{hash, cherryPickHash, secondCherryPickHash}) {
        hoverText(reference);
        const QList<QTextEdit::ExtraSelection> selections
            = widget->extraSelections(TextEditorWidget::OtherSelection);
        QCOMPARE(selections.size(), 1);
        QCOMPARE(selections.first().cursor.selectedText(), reference);
        QVERIFY(selections.first().format.fontUnderline());
        hoverText("ordinary prose");
        QVERIFY(widget->extraSelections(TextEditorWidget::OtherSelection).isEmpty());
    }

    QVERIFY(EditorManager::closeDocuments({EditorManager::currentDocument()}, false));
}

void GitTest::testDiffDescriptionEditor()
{
    QTemporaryDir firstTemporaryDir;
    QTemporaryDir secondTemporaryDir;
    QVERIFY(firstTemporaryDir.isValid());
    QVERIFY(secondTemporaryDir.isValid());
    const FilePath firstRepo = FilePath::fromString(firstTemporaryDir.path());
    const FilePath secondRepo = FilePath::fromString(secondTemporaryDir.path());
    const auto initializeRepository = [](const FilePath &repo, const QString &link) {
        const auto runGit = [repo](const QStringList &arguments) {
            return gitClient().vcsSynchronousExec(repo, arguments).result()
                   == ProcessResult::FinishedWithSuccess;
        };
        return runGit({"init", "."})
               && runGit({"config", "user.email", "test@test"})
               && runGit({"config", "user.name", "test"})
               && runGit({"config", "commit.gpgsign", "false"})
               && (repo / "file.txt").writeFileContents("content\n")
               && runGit({"add", "file.txt"})
               && runGit({"commit", "-m", QString::fromLatin1("initial\n\nSee ") + link
                                             + '\n' + QString("Commit message line\n").repeated(40)});
    };
    QVERIFY(initializeRepository(firstRepo, "https://example.com/first"));
    QVERIFY(initializeRepository(secondRepo, "https://example.com/second"));

    QtcSettings *settings = ICore::settings();
    constexpr int descriptionLineCount = 8;
    settings->beginGroup("DiffEditor");
    const bool hadDescriptionHeight = settings->contains("DescriptionHeight");
    const QVariant previousDescriptionHeight = settings->value("DescriptionHeight");
    const bool hadDescriptionVisible = settings->contains("DescriptionVisible");
    const QVariant previousDescriptionVisible = settings->value("DescriptionVisible");
    settings->setValue("DescriptionHeight", descriptionLineCount);
    settings->setValue("DescriptionVisible", false);
    settings->endGroup();
    const QScopeGuard restoreSettings([settings, hadDescriptionHeight, previousDescriptionHeight,
                                       hadDescriptionVisible, previousDescriptionVisible] {
        settings->beginGroup("DiffEditor");
        if (hadDescriptionHeight)
            settings->setValue("DescriptionHeight", previousDescriptionHeight);
        else
            settings->remove("DescriptionHeight");
        if (hadDescriptionVisible)
            settings->setValue("DescriptionVisible", previousDescriptionVisible);
        else
            settings->remove("DescriptionVisible");
        settings->endGroup();
    });

    gitClient().show(firstRepo, "HEAD");
    QTRY_VERIFY(EditorManager::currentEditor() && EditorManager::currentEditor()->widget()
                && EditorManager::currentEditor()->widget()
                       ->findChild<VcsBaseDescriptionEditorWidget *>());
    IEditor *editor = EditorManager::currentEditor();
    auto *splitter = qobject_cast<QSplitter *>(editor->widget());
    QVERIFY(splitter);
    auto *firstDescription = splitter->findChild<VcsBaseDescriptionEditorWidget *>();
    QVERIFY(firstDescription->isReadOnly());
    QTRY_VERIFY(firstDescription->toPlainText().contains("https://example.com/first"));
    QCOMPARE(firstDescription->source(), firstRepo);
    QVERIFY(firstDescription->isHidden());
    QAction *toggleDescriptionAction
        = editor->toolBar()->findChild<QAction *>("DiffEditorToggleDescriptionAction");
    QVERIFY(toggleDescriptionAction);
    toggleDescriptionAction->trigger();
    QTRY_VERIFY(!firstDescription->isHidden());
    const int descriptionHeight
        = firstDescription->fontMetrics().lineSpacing() * descriptionLineCount;
    QTRY_COMPARE(splitter->sizes().at(0), descriptionHeight);
    QTRY_VERIFY(firstDescription->verticalScrollBar()->maximum() > 0);
    QCOMPARE(firstDescription->textCursor().position(), 0);
    QCOMPARE(firstDescription->verticalScrollBar()->value(),
             firstDescription->verticalScrollBar()->minimum());
    QVERIFY(firstDescription->document()->firstBlock().text().startsWith("commit "));

    QList<int> enlargedSizes = splitter->sizes();
    const int availableHeight = enlargedSizes[0] + enlargedSizes[1];
    const int enlargedHeight = qMin(descriptionHeight * 2, availableHeight - 1);
    QVERIFY(enlargedHeight > descriptionHeight);
    enlargedSizes[0] = enlargedHeight;
    enlargedSizes[1] = availableHeight - enlargedHeight;
    splitter->setSizes(enlargedSizes);
    QTRY_COMPARE(splitter->sizes().at(0), enlargedHeight);

    gitClient().show(secondRepo, "HEAD");
    QTRY_VERIFY(splitter->findChild<VcsBaseDescriptionEditorWidget *>() != firstDescription);
    auto *secondDescription = splitter->findChild<VcsBaseDescriptionEditorWidget *>();
    QVERIFY(secondDescription);
    QTRY_VERIFY(secondDescription->toPlainText().contains("https://example.com/second"));
    QCOMPARE(secondDescription->source(), secondRepo);
    QTRY_COMPARE(splitter->sizes().at(0), descriptionHeight);
    QTRY_VERIFY(secondDescription->verticalScrollBar()->maximum() > 0);
    QCOMPARE(secondDescription->textCursor().position(), 0);
    QCOMPARE(secondDescription->verticalScrollBar()->value(),
             secondDescription->verticalScrollBar()->minimum());

    QVERIFY(EditorManager::closeDocuments({EditorManager::currentDocument()}, false));
}

#endif

class GITSHARED_EXPORT GitPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "Git.json")

    ~GitPlugin() final
    {
        delete dd;
        dd = nullptr;
    }

    Result<> initialize(const QStringList &arguments) final
    {
#ifdef WITH_TESTS
        addTest<GitTest>();
        addTestCreator(createBranchViewTest);
        registerInstantBlameTests(this);
        Gerrit::Internal::registerGerritModelTests(this);
        addTestCreator(Gerrit::Internal::createGerritDialogTest);
#endif

        dd = new GitPluginPrivate;

        registerMcpTools();

        auto cmdContext = new QObject(this);
        connect(ICore::instance(), &ICore::coreOpened, cmdContext, [this, cmdContext, arguments] {
            NANOTRACE_SCOPE("Git", "GitPlugin::initialize::coreOpened");
            remoteCommand(arguments, QDir::currentPath(), {});
            cmdContext->deleteLater();
        });
        return ResultOk;
    }

    void extensionsInitialized() final
    {
        dd->extensionsInitialized();
    }

    QObject *remoteCommand(const QStringList &options, const QString &workingDirectory,
                           const QStringList &args) final
    {
        Q_UNUSED(args)

        if (options.size() < 2)
            return nullptr;

        if (options.first() == "-git-show")
            gitClient().show(FilePath::fromUserInput(workingDirectory), options.at(1));

        return nullptr;
    }
};

void cherryPickCommits(const QString &branch)
{
    dd->cherryPickCommits(branch);
}

void repeatInstantBlame()
{
    dd->m_instantBlame.repeat();
}

} // Git::Internal

#include "gitplugin.moc"
