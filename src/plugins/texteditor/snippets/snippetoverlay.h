// Copyright (C) 2021 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "texteditor/texteditoroverlay.h"

#include <QTextEdit>

#include <memory>
#include <optional>

namespace TextEditor {
class NameMangler;

namespace Internal {

class SnippetOverlay : public TextEditorOverlay
{
public:
    using TextEditorOverlay::TextEditorOverlay;

    void clear() override;

    void addSnippetSelection(const QTextCursor &cursor,
                             const QColor &color,
                             const std::shared_ptr<const NameMangler> &mangler,
                             int variableGoup,
                             const QStringList &choices = {},
                             int parentIndex = -1,
                             const QString &unmangledText = {});
    void setFinalSelection(const QTextCursor &cursor, const QColor &color);

    void updateEquivalentSelections(const QTextCursor &cursor);
    void accept();

    bool hasCursorInSelection(const QTextCursor &cursor) const;

    QTextCursor firstSelectionCursor();
    QTextCursor nextSelectionCursor(const QTextCursor &cursor);
    QTextCursor previousSelectionCursor(const QTextCursor &cursor);
    bool isFinalSelection(const QTextCursor &cursor) const;
    QList<QTextCursor> finalSelectionCursors() const;
    QStringList choicesForCursor(const QTextCursor &cursor) const;
    QTextCursor selectionCursor(const QTextCursor &cursor) const;

private:
    struct SnippetSelection
    {
        int variableIndex = -1;
        std::shared_ptr<const NameMangler> mangler;
        QStringList choices;
        int parentIndex = -1;
        bool removed = false;
        QString text; // as of the last update
        QString initialText;
        QString initialUnmangledText;
    };

    QList<int> updateEquivalents(int selectionIndex);
    bool isNestedIn(int selectionIndex, int ancestorIndex) const;
    void removeOverwrittenSelections(int selectionIndex);
    void recordTexts();
    QTextCursor navigateTo(int index);
    int indexForCursor(const QTextCursor &cursor) const;
    bool hasUnmangledSelection(int variableIndex) const;
    QList<int> navigableSelections(int variableIndex) const;
    std::optional<QString> unmangledText(int selectionIndex) const;
    SnippetSelection selectionForCursor(const QTextCursor &cursor) const;

    QList<SnippetSelection> m_selections;
    QList<int> m_finalSelectionIndexes;
    QMap<int, QList<int>> m_variables;
    QHash<int, QString> m_unmangledTexts;
    int m_currentIndex = -1;
};

} // namespace Internal
} // namespace TextEditor

