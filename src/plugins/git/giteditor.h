// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/ansiescapecodehandler.h>
#include <vcsbase/vcsbaseeditor.h>

#include <QCache>
#include <QRegularExpression>
#include <QTimer>

#include <QtTaskTree/QSingleTaskTreeRunner>

QT_FORWARD_DECLARE_CLASS(QKeyEvent)

namespace Utils {
class FancyLineEdit;
class FilePath;
} // Utils

namespace Git::Internal {

class GitLogFilterWidget;

class GitEditorWidget : public VcsBase::VcsBaseEditorWidget
{
    Q_OBJECT

public:
    GitEditorWidget();

    void setPlainText(const QString &text) override;
    QWidget *addFilterWidget();
    void setPickaxeLineEdit(Utils::FancyLineEdit *lineEdit);
    QString grepValue() const;
    QString pickaxeValue() const;
    QString authorValue() const;
    bool caseSensitive() const;
    void refresh();

    void restoreState(const QByteArray &state) override;

signals:
    void toggleFilters(bool value);

private:
#ifdef WITH_TESTS
    friend class GitTest;
#endif

    void appendLogText();
    void resetIncrementalLog();

    bool m_appendingLogText = false;
    void applyDiffChunk(const VcsBase::DiffChunk& chunk, Core::PatchAction patchAction);

    void init() override;
    bool viewportEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *e) override;
    bool replaceRebaseAction(QKeyEvent *e);
    void addDiffActions(QMenu *menu, const VcsBase::DiffChunk &chunk) override;
    void aboutToOpen(const Utils::FilePath &filePath, const Utils::FilePath &realFilePath) override;
    QString changeUnderCursor(const QTextCursor &) const override;
    int originalLineUnderCursor(const QTextCursor &) const override;
    VcsBase::BaseAnnotationHighlighterCreator annotationHighlighterCreator() const override;
    QString decorateVersion(const QString &revision) const override;
    QStringList annotationPreviousVersions(const QString &revision) const override;
    bool isValidRevision(const QString &revision) const override;
    void addChangeActions(QMenu *menu, const QString &change, int line = 0) override;
    QString revisionSubject(const QTextBlock &inBlock) const override;
    bool supportChangeLinks() const override;
    Utils::FilePath fileNameForLine(int line) const override;
    void jumpToDiffTarget(const Utils::FilePath &filePath,
                          int lineNumber,
                          const QTextBlock &contextBlock) override;
    Utils::FilePath sourceWorkingDirectory() const;

    const QRegularExpression m_changeNumberPattern;
    GitLogFilterWidget *m_logFilterWidget = nullptr;
    QVector<int> m_originalLines;
    QList<int> m_blameSourceColumns;
    QStringList m_blamePaths;
    QCache<int, QString> m_blameHoverCache{16};
    int m_pendingBlameHoverBlock = -1;
    QtTaskTree::QSingleTaskTreeRunner m_blameHoverRunner;
    QList<qint64> m_blameDates;
    QString m_logText;
    qsizetype m_logTextPosition = 0;
    qsizetype m_logChunkSize = 10000;
    Utils::AnsiEscapeCodeHandler m_logAnsiEscapeCodeHandler;
    QTimer m_logTimer;
};

} // Git::Internal
