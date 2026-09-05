// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "commitdata.h"

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <coreplugin/iversioncontrol.h>

#include <utils/filepath.h>

#include <vcsbase/vcsbasesubmiteditor.h>

#include <QStringList>

#include <memory>
#include <optional>

QT_BEGIN_NAMESPACE
class QTemporaryDir;
QT_END_NAMESPACE

namespace VcsBase { class SubmitFileModel; }

namespace Git::Internal {

class GitSubmitEditorWidget;
class GitSubmitEditorPanelData;

class GitSubmitEditor : public VcsBase::VcsBaseSubmitEditor
{
    Q_OBJECT

public:
    GitSubmitEditor();
    ~GitSubmitEditor() override;

    void setCommitData(const CommitData &);
    GitSubmitEditorPanelData panelData() const;
    CommitType commitType() const { return m_commitType; }
    QString amendHash() const;
    const AmendIndex *amendIndex() const;
    void updateFileModel() override;

protected:
    QByteArray fileContents() const override;
    void forceUpdateFileModel();

private:
    void enableAmendContents();
    void slotDiffSelected(const QList<int> &rows);
    QtTaskTree::ExecutableItem commitDiffTask(const CommitDiffStorage &diff);
    void showCommit(const QString &commit);
    void showLog(const QStringList &range);
    void performFileAction(const Utils::FilePath &filePath, Core::IVersionControl::FileAction action);
    void addToGitignore(const Utils::FilePath &relativePath);

    inline GitSubmitEditorWidget *submitEditorWidget();
    inline const GitSubmitEditorWidget *submitEditorWidget() const;

    VcsBase::SubmitFileModel *m_model = nullptr;
    CommitData m_commitData;
    std::shared_ptr<QTemporaryDir> m_amendDirectory;
    std::optional<AmendIndex> m_amendIndex = std::nullopt;
    Utils::TextEncoding m_commitEncoding;
    CommitType m_commitType = SimpleCommit;
    QString m_amenHash;
    Utils::FilePath m_workingDirectory;
    bool m_firstUpdate = true;
    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;
};

} // Git::Internal
