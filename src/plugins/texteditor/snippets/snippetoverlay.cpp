// Copyright (C) 2021 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "snippetoverlay.h"

#include "snippetparser.h"

#include <utils/algorithm.h>
#include <utils/qtcassert.h>

namespace TextEditor::Internal {

void SnippetOverlay::clear()
{
    TextEditorOverlay::clear();
    m_selections.clear();
    m_variables.clear();
    m_unmangledTexts.clear();
    m_finalSelectionIndexes.clear();
    m_currentIndex = -1;
}

void SnippetOverlay::addSnippetSelection(const QTextCursor &cursor,
                                         const QColor &color,
                                         const std::shared_ptr<const NameMangler> &mangler,
                                         int variableIndex,
                                         const QStringList &choices,
                                         int parentIndex,
                                         const QString &unmangledText)
{
    // A variable that only occurs mangled has no other place to take its value from.
    if (mangler && !m_unmangledTexts.contains(variableIndex))
        m_unmangledTexts.insert(variableIndex, unmangledText);
    m_variables[variableIndex] << selections().size();
    SnippetSelection selection;
    selection.variableIndex = variableIndex;
    selection.mangler = mangler;
    selection.choices = choices;
    selection.parentIndex = parentIndex;
    selection.text = cursor.selectedText();
    selection.initialText = selection.text;
    selection.initialUnmangledText = unmangledText;
    m_selections << selection;
    addOverlaySelection(cursor, color, color, TextEditorOverlay::ExpandBegin);
}

void SnippetOverlay::setFinalSelection(const QTextCursor &cursor, const QColor &color)
{
    m_finalSelectionIndexes << selections().size();
    m_selections << SnippetSelection();
    addOverlaySelection(cursor, color, color, TextEditorOverlay::ExpandBegin);
}

void SnippetOverlay::updateEquivalentSelections(const QTextCursor &cursor)
{
    const int &currentIndex = indexForCursor(cursor);
    if (m_finalSelectionIndexes.contains(currentIndex)) {
        accept();
        return;
    }
    if (currentIndex < 0)
        return;
    QTC_ASSERT(currentIndex < m_selections.size(), return);

    removeOverwrittenSelections(currentIndex);

    // Placeholders enclosing a changed one changed as well, innermost first. A placeholder
    // is updated again when text in it changes later on. The limit stops placeholders
    // that contain mirrors of each other.
    QList<int> changed = {currentIndex};
    changed += updateEquivalents(currentIndex);
    QHash<int, int> updateCounts;
    for (int i = 0; i < changed.size(); ++i) {
        for (int parent = m_selections.at(changed.at(i)).parentIndex; parent >= 0;
             parent = m_selections.at(parent).parentIndex) {
            if (m_finalSelectionIndexes.contains(parent)
                || ++updateCounts[parent] > m_selections.size()) {
                continue;
            }
            changed += updateEquivalents(parent);
        }
    }
    recordTexts();
}

void SnippetOverlay::recordTexts()
{
    for (int i = 0; i < m_selections.size(); ++i)
        m_selections[i].text = cursorForIndex(i).selectedText();
}

QList<int> SnippetOverlay::updateEquivalents(int selectionIndex)
{
    const int variableIndex = m_selections[selectionIndex].variableIndex;
    // The text of a mangled occurrence is not the value of the variable, unless there is
    // no other place to take the value from.
    if (m_selections[selectionIndex].mangler && hasUnmangledSelection(variableIndex))
        return {};
    const QString &currentText = cursorForIndex(selectionIndex).selectedText();
    m_unmangledTexts[variableIndex] = currentText;
    const QList<int> &equivalents = m_variables.value(variableIndex);
    QList<int> rewritten;
    for (int i : equivalents) {
        // A mirror nested in its own placeholder would grow with every update.
        if (i == selectionIndex || isNestedIn(i, selectionIndex))
            continue;
        QTextCursor cursor = cursorForIndex(i);
        const QString &equivalentText = cursor.selectedText();
        const std::shared_ptr<const NameMangler> &mangler = m_selections[i].mangler;
        const QString text = mangler ? mangler->mangle(currentText) : currentText;
        if (text != equivalentText) {
            cursor.joinPreviousEditBlock();
            cursor.insertText(text);
            cursor.endEditBlock();
            rewritten << i;
        }
    }
    return rewritten;
}

bool SnippetOverlay::isNestedIn(int selectionIndex, int ancestorIndex) const
{
    for (int parent = m_selections.at(selectionIndex).parentIndex; parent >= 0;
         parent = m_selections.at(parent).parentIndex) {
        if (parent == ancestorIndex)
            return true;
    }
    return false;
}

// Typing over a placeholder replaces the ones nested in it: their ranges collapse onto
// the range of the edited placeholder and their text changes. Deleting the text around
// a nested placeholder leaves the same range, but keeps its text.
void SnippetOverlay::removeOverwrittenSelections(int selectionIndex)
{
    const QList<OverlaySelection> selections = TextEditorOverlay::selections();
    const OverlaySelection &edited = selections.at(selectionIndex);
    for (int i = 0; i < m_selections.size(); ++i) {
        SnippetSelection &selection = m_selections[i];
        if (selection.removed || !isNestedIn(i, selectionIndex))
            continue;
        if (selections.at(i).m_cursor_begin.position() != edited.m_cursor_begin.position()
            || selections.at(i).m_cursor_end.position() != edited.m_cursor_end.position()
            || cursorForIndex(i).selectedText() == selection.text) {
            continue;
        }
        selection.removed = true;
        const auto it = m_variables.find(selection.variableIndex);
        if (it == m_variables.end())
            continue;
        it->removeOne(i);
        if (it->isEmpty())
            m_variables.erase(it);
    }
}

bool SnippetOverlay::hasUnmangledSelection(int variableIndex) const
{
    return Utils::anyOf(m_variables.value(variableIndex),
                        [this](int i) { return !m_selections[i].mangler; });
}

QList<int> SnippetOverlay::navigableSelections(int variableIndex) const
{
    const QList<int> equivalents = m_variables.value(variableIndex);
    const QList<int> unmangled = Utils::filtered(equivalents, [this](int i) {
        return !m_selections[i].mangler;
    });
    return unmangled.isEmpty() ? equivalents : unmangled;
}

std::optional<QString> SnippetOverlay::unmangledText(int selectionIndex) const
{
    // Mangled occurrences already show the mangled text, so take an unmangled one.
    const int variableIndex = m_selections[selectionIndex].variableIndex;
    for (int i : m_variables.value(variableIndex)) {
        if (!m_selections[i].mangler)
            return cursorForIndex(i).selectedText();
    }
    const SnippetSelection &selection = m_selections[selectionIndex];
    const QString current = cursorForIndex(selectionIndex).selectedText();
    if (current == selection.text) {
        if (const auto it = m_unmangledTexts.constFind(variableIndex);
            it != m_unmangledTexts.cend()) {
            return *it;
        }
        return std::nullopt;
    }
    // The text changed without an update, by an undo for example.
    if (selection.initialText == selection.initialUnmangledText)
        return current; // The occurrence shows its unmangled value until accepted.
    if (current == selection.initialText)
        return selection.initialUnmangledText;
    return std::nullopt;
}

void SnippetOverlay::accept()
{
    hide();
    for (int i = 0; i < m_selections.size(); ++i) {
        if (m_selections[i].removed)
            continue;
        if (const std::shared_ptr<const NameMangler> &mangler = m_selections[i].mangler) {
            const std::optional<QString> unmangled = unmangledText(i);
            if (!unmangled)
                continue;
            QTextCursor cursor = cursorForIndex(i);
            const QString current = cursor.selectedText();
            const QString result = mangler->mangle(*unmangled);
            if (result != current) {
                cursor.joinPreviousEditBlock();
                cursor.insertText(result);
                cursor.endEditBlock();
            }
        }
    }
    clear();
}

bool SnippetOverlay::hasCursorInSelection(const QTextCursor &cursor) const
{
    return indexForCursor(cursor) >= 0;
}

QTextCursor SnippetOverlay::firstSelectionCursor()
{
    if (!m_variables.isEmpty())
        return navigateTo(navigableSelections(m_variables.firstKey()).constFirst());
    const QList<OverlaySelection> selections = TextEditorOverlay::selections();
    return selections.isEmpty() ? QTextCursor() : navigateTo(0);
}

QTextCursor SnippetOverlay::nextSelectionCursor(const QTextCursor &cursor)
{
    const QList<OverlaySelection> selections = TextEditorOverlay::selections();
    if (selections.isEmpty())
        return {};
    const SnippetSelection &currentSelection = selectionForCursor(cursor);
    if (currentSelection.variableIndex >= 0) {
        // Tabstop indexes do not need to be consecutive.
        auto next = m_variables.upperBound(currentSelection.variableIndex);
        if (next == m_variables.end()) {
            if (!m_finalSelectionIndexes.isEmpty())
                return navigateTo(m_finalSelectionIndexes.constFirst());
            next = m_variables.begin();
        }

        const QList<int> candidates = navigableSelections(next.key());
        for (int selectionIndex : candidates) {
            if (selections[selectionIndex].m_cursor_begin.position() > cursor.position())
                return navigateTo(selectionIndex);
        }
        return navigateTo(candidates.constFirst());
    }
    // currently not over a variable simply select the next available one
    for (int i = 0; i < selections.size(); ++i) {
        if (selections.at(i).m_cursor_begin.position() > cursor.position())
            return navigateTo(i);
    }
    return navigateTo(0);
}

QTextCursor SnippetOverlay::previousSelectionCursor(const QTextCursor &cursor)
{
    const QList<OverlaySelection> selections = TextEditorOverlay::selections();
    if (selections.isEmpty())
        return {};
    const SnippetSelection &currentSelection = selectionForCursor(cursor);
    if (currentSelection.variableIndex >= 0) {
        auto previous = m_variables.lowerBound(currentSelection.variableIndex);
        if (previous == m_variables.begin())
            previous = m_variables.end();
        --previous;

        const QList<int> candidates = navigableSelections(previous.key());
        for (int i = candidates.size() - 1; i >= 0; --i) {
            if (selections.at(candidates.at(i)).m_cursor_end.position() < cursor.position())
                return navigateTo(candidates.at(i));
        }
        return navigateTo(candidates.constLast());
    }
    // currently not over a variable simply select the previous available one
    for (int i = selections.size() - 1; i >= 0; --i) {
        if (selections.at(i).m_cursor_end.position() < cursor.position())
            return navigateTo(i);
    }
    return navigateTo(selections.size() - 1);
}

bool SnippetOverlay::isFinalSelection(const QTextCursor &cursor) const
{
    // Cursors compare by position only, a placeholder can end where a final tabstop is.
    return m_finalSelectionIndexes.contains(m_currentIndex)
           && cursor == cursorForIndex(m_currentIndex);
}

QList<QTextCursor> SnippetOverlay::finalSelectionCursors() const
{
    return Utils::transform(m_finalSelectionIndexes,
                            [this](int index) { return cursorForIndex(index); });
}

QStringList SnippetOverlay::choicesForCursor(const QTextCursor &cursor) const
{
    // Mirrors offer the choices of their placeholder.
    const int index = indexForCursor(cursor);
    if (index < 0)
        return {};
    for (int i : m_variables.value(m_selections.at(index).variableIndex)) {
        if (!m_selections.at(i).choices.isEmpty())
            return m_selections.at(i).choices;
    }
    return {};
}

QTextCursor SnippetOverlay::selectionCursor(const QTextCursor &cursor) const
{
    const int index = indexForCursor(cursor);
    return index < 0 ? QTextCursor() : cursorForIndex(index);
}

QTextCursor SnippetOverlay::navigateTo(int index)
{
    m_currentIndex = index;
    return cursorForIndex(index);
}

int SnippetOverlay::indexForCursor(const QTextCursor &cursor) const
{
    // Selections of nested placeholders lie within their parent, prefer the innermost one.
    // A nested part can cover the same range as its parent, prefer the one navigated to then.
    const int pos = cursor.position();
    const QList<OverlaySelection> selections = TextEditorOverlay::selections();
    if (cursor.hasSelection()) {
        const auto isExactMatch = [this, &cursor, &selections](int i) {
            return !m_selections.at(i).removed
                   && selections.at(i).m_cursor_begin.position() == cursor.selectionStart()
                   && selections.at(i).m_cursor_end.position() == cursor.selectionEnd();
        };
        if (m_currentIndex >= 0 && m_currentIndex < selections.size()
            && isExactMatch(m_currentIndex)) {
            return m_currentIndex;
        }
        for (int i = 0; i < selections.size(); ++i) {
            if (isExactMatch(i))
                return i;
        }
    }
    int result = -1;
    int resultLength = 0;
    for (int i = 0; i < selections.size(); ++i) {
        if (m_finalSelectionIndexes.contains(i) || m_selections.at(i).removed)
            continue;
        const int begin = selections.at(i).m_cursor_begin.position();
        const int end = selections.at(i).m_cursor_end.position();
        if (begin <= pos && end >= pos
            && (result < 0 || end - begin < resultLength
                || (end - begin == resultLength && i == m_currentIndex))) {
            result = i;
            resultLength = end - begin;
        }
    }
    if (result < 0) {
        result = Utils::findOr(m_finalSelectionIndexes, -1, [&selections, pos](int index) {
            return selections.at(index).m_cursor_begin.position() <= pos
                   && selections.at(index).m_cursor_end.position() >= pos;
        });
    }
    return result;
}

SnippetOverlay::SnippetSelection SnippetOverlay::selectionForCursor(const QTextCursor &cursor) const
{
    return m_selections.value(indexForCursor(cursor));
}

} // namespace TextEditor::Internal
