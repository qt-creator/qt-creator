// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "vcsbase_global.h"
#include "vcsfilestatus.h"

#include <coreplugin/icontext.h>
#include <coreplugin/iversioncontrol.h>

#include <utils/processenums.h>

#include <QHash>
#include <QSharedDataPointer>

QT_BEGIN_NAMESPACE
class QAction;

namespace QtTaskTree { class ExecutableItem; }
QT_END_NAMESPACE

namespace Utils { class Environment; }

namespace Core {
class Context;
class IVersionControl;
class IDocument;
} // namespace Core

namespace VcsBase {

namespace Internal { class State; }

class VcsBaseSubmitEditor;
class VersionControlBase;
class VcsBasePluginStateData;

// Documentation inside.
class VCSBASE_EXPORT VcsBasePluginState
{
public:
    VcsBasePluginState();
    VcsBasePluginState(const VcsBasePluginState &);
    VcsBasePluginState &operator=(const VcsBasePluginState &);
    ~VcsBasePluginState();

    bool isEmpty() const;
    bool hasFile() const;
    bool hasPatchFile() const;
    bool hasProject() const;
    bool hasTopLevel() const;

    // Current file.
    Utils::FilePath currentFile() const;
    QString currentFileName() const;
    Utils::FilePath currentFileDirectory() const;
    Utils::FilePath currentFileTopLevel() const;
    // Convenience: Returns file relative to top level.
    QString relativeCurrentFile() const;

    // If the current file looks like a patch and there is a top level,
    // it will end up here (for version control systems that offer patch functionality).
    Utils::FilePath currentPatchFile() const;
    QString currentPatchFileDisplayName() const;

    // Current project.
    Utils::FilePath currentProjectPath() const;
    QString currentProjectName() const;
    Utils::FilePath currentProjectTopLevel() const;
    /* Convenience: Returns project path relative to top level if it
     * differs from top level (else empty string) as an argument list to do
     * eg a 'vcs diff <args>' */
    QString relativeCurrentProject() const;

    // Top level directory for actions on the top level. Preferably
    // the file one.
    Utils::FilePath topLevel() const;

    friend VCSBASE_EXPORT QDebug operator<<(QDebug in, const VcsBasePluginState &state);

private:
    friend class VersionControlBase;
    bool equals(const Internal::State &s) const;
    void setState(const Internal::State &s);

    QSharedDataPointer<VcsBasePluginStateData> data;
};

// Set up the environment for a version control command line call.
// Sets up SSH graphical password prompting (note that the latter
// requires a terminal-less process) and sets LANG to 'C' to force English
// (suppress LOCALE warnings/parse commands output) if desired.
VCSBASE_EXPORT void setProcessEnvironment(Utils::Environment *e);
// Sets the source of editor contents, can be directory or file.
VCSBASE_EXPORT void setSource(Core::IDocument *document, const Utils::FilePath &source);
// Returns the source of editor contents.
VCSBASE_EXPORT Utils::FilePath source(Core::IDocument *document);

class VCSBASE_EXPORT CloneTaskData
{
public:
    QString url;
    Utils::FilePath baseDirectory;
    QString localName;
    QStringList extraArgs;
    Utils::TextChannelCallback stdOutHandler = {};
    Utils::TextChannelCallback stdErrHandler = {};
};

class VCSBASE_EXPORT VersionControlBase : public Core::IVersionControl
{
    Q_OBJECT

protected:
    explicit VersionControlBase(const Core::Context &context);

public:
    void extensionsInitialized();

    const VcsBasePluginState &currentState() const;

    /*!
     * Return a Task capable of checking out \a url into \a baseDirectory, where
     * a new subdirectory with \a localName will be created.
     *
     * \a extraArgs are passed on to the command being run.
     */
    virtual QtTaskTree::ExecutableItem cloneTask(const CloneTaskData &data) const;

    // Display name of the commit action
    virtual QString commitDisplayName() const;
    virtual QString commitAbortTitle() const;
    virtual QString commitAbortMessage() const;
    virtual QString commitErrorMessage(const QString &error) const;

    void commitFromEditor();
    virtual bool activateCommit() = 0;

    // Support for the "Changes" navigation view.
    virtual bool supportsChangesView() const;
    virtual bool supportsStaging() const;

    // Whether the status may be requested automatically, e.g. after saving a
    // document or when the application is activated. Return false if requesting
    // the status is expensive, e.g. requires network access.
    virtual bool supportsAutomaticStatusUpdates() const;

    // Asynchronously refresh the status of \a repository. Implementations run their
    // status command and call setRepositoryStatus() when done.
    virtual void requestRepositoryStatus(const Utils::FilePath &repository);

    // Absolute paths of sub-repositories (git submodules, svn externals, hg
    // subrepositories) directly contained in \a repository. Entries may be
    // uninitialized or use a different version control system; callers resolve
    // each path via the VcsManager and must verify the result.
    virtual Utils::FilePaths subRepositories(const Utils::FilePath &repository);

    // Last known (cached) status; empty until the first request finished.
    VcsFileStatusList repositoryStatus(const Utils::FilePath &repository) const;

    // File operations on files reported by repositoryStatus().
    // The default implementation calls vcsDiff(), ignoring \a section.
    virtual void diffChangedFile(const Utils::FilePath &repository,
                                 const QString &relativePath,
                                 VcsFileStatus::Section section);
    virtual void revertChangedFile(const Utils::FilePath &repository,
                                   const QString &relativePath);
    // Only called for version controls that return true from supportsStaging().
    virtual void stageFile(const Utils::FilePath &repository, const QString &relativePath);
    virtual void unstageFile(const Utils::FilePath &repository, const QString &relativePath);

    // Commit \a relativePaths (relative to the repository top level) with
    // \a message. For version controls with a staging area (see
    // supportsStaging()), \a relativePaths is ignored and the staged index is
    // committed instead; others commit exactly the given files. The default
    // does nothing; version controls shown in the Changes view should implement
    // it. Returns true if the commit was started successfully.
    virtual bool commitFiles(const Utils::FilePath &repository,
                             const QStringList &relativePaths,
                             const QString &message);

signals:
    void repositoryStatusChanged(const Utils::FilePath &repository);

protected:
    // Stores the status cache for \a repository and emits repositoryStatusChanged()
    // if it differs from the previously known status.
    void setRepositoryStatus(const Utils::FilePath &repository, const VcsFileStatusList &status);

    // Writes \a message to a temporary file (not auto-removed) and returns its
    // path, for use with commit commands that take a message file. The caller
    // (or the invoked command) is responsible for removing it. Empty on failure.
    static Utils::FilePath saveCommitMessage(const QString &message);

    // Prompt to save all files before commit:
    bool promptBeforeCommit();

    // Convenience slot for "Delete current file" action. Prompts to
    // delete the file via VcsManager.
    void promptToDeleteCurrentFile();
    // Prompt to initialize version control in a directory, initially
    // pointing to the current project. The optional parameter
    // repoDirectory is filled with the new repository toplevel dir.
    void createRepository(Utils::FilePath *repoDirectory = nullptr);

    enum ActionState { NoVcsEnabled, OtherVcsEnabled, VcsEnabled };

    // Sets the current submit editor for this specific version control plugin.
    // The plugin automatically checks if the submit editor is closed and calls
    // submitEditorAboutToClose().
    // The function raiseSubmitEditor can be used to check for a running submit editor and raise it.
    void setSubmitEditor(VcsBaseSubmitEditor *submitEditor);
    // Current submit editor set through setSubmitEditor, if it wasn't closed inbetween
    VcsBaseSubmitEditor *submitEditor() const;
    // Tries to raise the submit editor set through setSubmitEditor. Returns true if that was found.
    bool raiseSubmitEditor() const;

    // Implement to enable the plugin menu actions according to state.
    virtual void updateActions(ActionState as) = 0;
    virtual void discardCommit();

    // A helper to enable the version control menu action according to state:
    // NoVcsEnabled    -> visible, enabled if repository creation is supported
    // OtherVcsEnabled -> invisible
    // Else:           -> fully enabled.
    // Returns whether actions should be set up further.
    bool enableMenuAction(ActionState as, QAction *in) const;

private:
    void slotStateChanged(const Internal::State &s, Core::IVersionControl *vc);

    bool supportsRepositoryCreation() const;

    QPointer<VcsBaseSubmitEditor> m_submitEditor;
    Core::Context m_context;
    VcsBasePluginState m_state;
    int m_actionState = -1;
    QHash<Utils::FilePath, VcsFileStatusList> m_repositoryStatus;
};

} // namespace VcsBase
