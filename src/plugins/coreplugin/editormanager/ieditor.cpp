// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "ieditor.h"

#include <utils/aggregate.h>
#include <utils/plaintextedit/plaintextedit.h>
#include <utils/searchresultitem.h>

/*!
    \class Core::IEditor
    \inheaderfile coreplugin/editormanager/ieditor.h
    \inmodule QtCreator

    \brief The IEditor class provides an interface for editing an open document
    in \QC.

    IEditor instances are usually created by a corresponding IEditorFactory.

    An IEditor instance provides an editor widget for a single IDocument via
    the IContext::widget() method. If the editor type supports it, multiple
    editors can be opened for the same document. Multiple IEditor instances
    share ownership of the same IDocument instance in that case.

    The IEditor::toolBarItems() or the IEditor::toolBar() are integrated into
    the toolbar above the editor widget, next to the document drop down.

    \sa Core::IEditorFactory, Core::EditorManager
*/

namespace Core {

/*!
    \fn IDocument *IEditor::document() const

    Returns the document that is edited by this editor. The editor owns the
    document. If the editor supports splitting, all editors created with
    duplicate() share ownership of the document.

    This must never return \c nullptr.
*/

/*!
    \fn IEditor *IEditor::duplicate()

    Returns a duplicate of the editor, for example when the user splits the
    editor view. The default implementation returns \c nullptr.

    \sa duplicateSupported()
*/

/*!
    \fn QByteArray IEditor::saveState() const

    Returns the state of the editor, like scroll and cursor position, as a
    QByteArray. This is used for restoring the state for example after the
    document was closed (manually or automatically) and re-opened later. The
    default implementation returns an empty QByteArray.

    \sa restoreState()
*/

/*!
    \fn void IEditor::restoreState(const QByteArray &state)

    Restores the \a state of the editor. The default implementation does
    nothing.

    \sa saveState()
*/

/*!
    \fn int IEditor::currentLine() const

    Returns the current line in the document, if appropriate. The default
    implementation returns \c 0. Line numbers start at \c 1 for the first line.

    \sa currentColumn()
    \sa gotoLine()
*/

/*!
    \fn int IEditor::currentColumn() const

    Returns the current column in the document, if appropriate. The default
    implementation returns \c 0. Column numbers start at \c 0 for the first
    column.

    \sa currentLine()
    \sa gotoLine()
*/

/*!
    \fn void IEditor::gotoLine(int line, int column, bool centerLine)

    Goes to \a line and \a column in the document. If \a centerLine is
    \c true, centers the line in the editor.

    Line numbers start at \c 1 for the first line, column numbers start at \c 0
    for the first column.

    The default implementation does nothing.

    \sa currentLine()
    \sa currentColumn()
*/

/*!
    Selects the match of the search result \a item, after the editor was
    opened at its start.

    The default implementation selects the main range of \a item in the
    editor's widget if that is a text edit, and does nothing otherwise.

    \sa gotoLine()
*/
void IEditor::selectSearchResult(const Utils::SearchResultItem &item)
{
    if (auto textEdit = Utils::Aggregation::query<Utils::PlainTextEdit>(widget())) {
        const QTextCursor cursor = item.mainRange().toTextCursor(textEdit->document());
        if (cursor.hasSelection())
            textEdit->setTextCursor(cursor);
    }
}

/*!
    \fn QWidget IEditor::toolBar()

    Returns the toolbar for the editor.

    The editor toolbar is located at the top of the editor view. The editor
    toolbar is context sensitive and shows items relevant to the document
    currently open in the editor.

    \sa toolBarItems()
*/

/*!
    \fn Utils::StyledBarItemGroup *IEditor::toolBarItems()

    Returns the items that the editor adds to the toolbar at the top of the
    editor view, or \c nullptr. The user can arrange and hide them together
    with the other items of that toolbar. Their identifiers must be unique
    among the items of all editors. The items should include a stretch.

    If this returns a group, the toolbar does not show the toolBar() of the
    editor. The default implementation returns \c nullptr.
*/

/*!
    \fn bool IEditor::isDesignModePreferred() const

    Returns whether the document should be opened in the Design mode by
    default. This requires design mode to support that document type. The
    default implementation returns \c false.
*/

/*!
    Creates an IEditor.

    Implementations must create a corresponding document, or share an existing
    document with another IEditor.
*/
IEditor::IEditor()
    : m_duplicateSupported(false)
{}

/*!
    Returns whether duplication is supported, for example when the user splits
    the editor view.

    \sa duplicate()
    \sa setDuplicateSupported()
*/
bool IEditor::duplicateSupported() const
{
    return m_duplicateSupported;
}

/*!
    Sets whether duplication is supported to \a duplicatesSupported.

    The default is \c false.

    \sa duplicate()
    \sa duplicateSupported()
*/
void IEditor::setDuplicateSupported(bool duplicatesSupported)
{
    m_duplicateSupported = duplicatesSupported;
}

/*!
    Returns whether the editor keeps its place in the editor splits of a
    session although its document has no file.

    When the session is restored, the editor factory creates such an editor
    without a file, and restoreState() gets what saveState() returned.

    \sa setRestorableFromState()
*/
bool IEditor::isRestorableFromState() const
{
    return m_restorableFromState;
}

/*!
    Sets whether the editor keeps its place in the editor splits of a session
    although its document has no file to \a restorable.

    The default is \c false.

    \sa isRestorableFromState()
*/
void IEditor::setRestorableFromState(bool restorable)
{
    m_restorableFromState = restorable;
}

} // namespace Core
