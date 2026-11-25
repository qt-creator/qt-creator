// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#include "terminaleditor.h"

#include "terminalconstants.h"
#include "terminalsessions.h"
#include "terminalsettings.h"
#include "terminaltr.h"
#include "terminalwidget.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/editormanager/ieditorfactory.h>
#include <coreplugin/idocument.h>

#include <utils/qtcassert.h>
#include <utils/utilsicons.h>

#include <QHBoxLayout>
#include <QPointer>
#include <QToolButton>
#include <QVBoxLayout>

#include <memory>
#include <utility>

using namespace Core;
using namespace Utils;

namespace Terminal::Internal {

static TerminalWidget *s_pendingTerminal = nullptr;
static std::function<void(TerminalWidget *)> s_moveToPane;

// Nothing to load, save or reload: the terminal lives in its widget, not in a file.
class TerminalDocument final : public IDocument
{
public:
    TerminalDocument()
    {
        setId(Constants::TERMINAL_EDITOR_ID);
        // There is no file: the document stays out of the recent files, and
        // new terminals do not start in its directory. The session restores
        // the editor from its state.
        setTemporary(true);
    }

    Result<> setContents(const QByteArray &contents) final
    {
        QTC_CHECK(contents.isEmpty());
        return ResultOk;
    }

    ReloadBehavior reloadBehavior(ChangeTrigger, ChangeType) const final
    {
        return BehaviorSilent;
    }
};

// Gets the focus when the editor is activated and passes it on to the terminal.
class TerminalEditorWidget final : public QWidget
{
public:
    void setTerminal(TerminalWidget *terminal) { m_terminal = terminal; }

protected:
    void focusInEvent(QFocusEvent *event) final
    {
        if (m_terminal)
            m_terminal->setFocus();
        else
            QWidget::focusInEvent(event);
    }

private:
    QPointer<TerminalWidget> m_terminal;
};

static QToolButton *toolButton(QAction *action)
{
    auto button = new QToolButton;
    button->setDefaultAction(action);
    return button;
}

class TerminalEditor final : public IEditor
{
public:
    explicit TerminalEditor(TerminalWidget *terminal)
        : m_document(std::make_unique<TerminalDocument>())
        , m_container(new TerminalEditorWidget)
        , m_toolBar(new QWidget)
    {
        auto containerLayout = new QVBoxLayout(m_container);
        containerLayout->setContentsMargins(0, 0, 0, 0);
        containerLayout->setSpacing(0);

        setWidget(m_container);
        setContext(Context(Constants::TERMINAL_EDITOR_ID));
        setDuplicateSupported(false);

        auto toolBarLayout = new QHBoxLayout(m_toolBar);
        toolBarLayout->setContentsMargins(0, 0, 0, 0);
        toolBarLayout->setSpacing(0);
        if (Command *lockKeyboard = ActionManager::command(Constants::TOGGLE_KEYBOARD_LOCK))
            toolBarLayout->addWidget(toolButton(lockKeyboard->action()));
        toolBarLayout->addWidget(toolButton(settings().sendEscapeToTerminal.action()));
        toolBarLayout->addStretch();

        auto moveButton = new QToolButton;
        moveButton->setObjectName("moveTerminalToPaneButton");
        moveButton->setIcon(Icons::COLLAPSE_TOOLBAR.icon());
        moveButton->setToolTip(Tr::tr("Move Terminal to Terminal Pane"));
        // Queued: moving closes the editor, which deletes the button.
        connect(moveButton, &QToolButton::clicked, this, &TerminalEditor::moveToPane,
                Qt::QueuedConnection);
        toolBarLayout->addWidget(moveButton);

        if (terminal)
            setTerminal(terminal);
        else
            updateTitle();
    }

    ~TerminalEditor() final
    {
        if (m_terminal)
            disconnect(m_terminal, nullptr, this, nullptr);
        delete m_container;
        delete m_toolBar;
    }

    IDocument *document() const final { return m_document.get(); }
    QWidget *toolBar() final { return m_toolBar; }

    QByteArray saveState() const final
    {
        return m_terminal ? m_terminal->sessionKey().toUtf8() : QByteArray();
    }

    // Placing the editor in a split gives it its own state again.
    void restoreState(const QByteArray &state) final
    {
        if (m_terminal)
            return;
        if (TerminalWidget *terminal = takeSavedEditorTerminal(QString::fromUtf8(state))) {
            setTerminal(terminal);
            return;
        }
        // Queued: Core still activates the editor after restoring it.
        QMetaObject::invokeMethod(
            this,
            [this] { EditorManager::closeEditors({this}, false); },
            Qt::QueuedConnection);
    }

private:
    void setTerminal(TerminalWidget *terminal)
    {
        m_terminal = terminal;
        // Only a terminal that the session saves can be found again by its key.
        setRestorableFromState(!terminal->identifier());
        m_container->layout()->addWidget(terminal);
        terminal->show();
        m_container->setTerminal(terminal);

        connect(terminal, &TerminalWidget::started, this, &TerminalEditor::updateTitle);
        connect(terminal, &TerminalWidget::cwdChanged, this, &TerminalEditor::updateTitle);
        connect(terminal, &TerminalWidget::commandChanged, this, &TerminalEditor::updateTitle);
        connect(terminal, &TerminalWidget::titleChanged, this, &TerminalEditor::updateTitle);
        // The terminal deletes itself when its shell exits or it is closed.
        // Closing the editor from within that deletion would delete the
        // terminal's parent while the terminal is still being destroyed.
        connect(terminal, &QObject::destroyed, this, [this] {
            EditorManager::closeEditors({this}, false);
        }, Qt::QueuedConnection);
        updateTitle();
    }

    void updateTitle()
    {
        const QString title = m_terminal ? m_terminal->title() : QString();
        m_document->setPreferredDisplayName(title.isEmpty() ? Tr::tr("Terminal") : title);
    }

    void moveToPane()
    {
        QTC_ASSERT(m_terminal, return);
        TerminalWidget *terminal = m_terminal;
        m_terminal = nullptr;
        disconnect(terminal, nullptr, this, nullptr);

        m_container->layout()->removeWidget(terminal);
        terminal->setParent(nullptr);
        m_container->setTerminal(nullptr);

        if (QTC_GUARD(s_moveToPane))
            s_moveToPane(terminal);
        else
            delete terminal;
        EditorManager::closeEditors({this}, false);
    }

    std::unique_ptr<TerminalDocument> m_document;
    TerminalEditorWidget *m_container = nullptr;
    QWidget *m_toolBar = nullptr;
    QPointer<TerminalWidget> m_terminal;
};

class TerminalEditorFactory final : public IEditorFactory
{
public:
    TerminalEditorFactory()
    {
        setId(Constants::TERMINAL_EDITOR_ID);
        setDisplayName(Tr::tr("Terminal"));
        // Without a pending terminal, Core restores the editor from its
        // state, which names the terminal to take.
        setEditorCreator([] {
            return new TerminalEditor(std::exchange(s_pendingTerminal, nullptr));
        });
    }
};

/*!
    \internal

    Registers the editor that shows a terminal in the editor area. \a moveToPane
    takes over a terminal whose editor is moved back to the terminal pane.
*/
void setupTerminalEditor(const std::function<void(TerminalWidget *)> &moveToPane)
{
    static TerminalEditorFactory theTerminalEditorFactory;
    s_moveToPane = moveToPane;
}

/*!
    \internal

    Opens an editor that takes over \a terminal. Returns \c false if no editor
    was created, in which case the caller still owns \a terminal.
*/
bool openTerminalInEditor(TerminalWidget *terminal, EditorActivation activation)
{
    QTC_ASSERT(terminal, return false);
    s_pendingTerminal = terminal;
    const EditorManager::OpenEditorFlags flags
        = activation == EditorActivation::Activate ? EditorManager::NoFlags
                   : EditorManager::DoNotChangeCurrentEditor | EditorManager::DoNotSwitchToEditMode
                         | EditorManager::DoNotRaise;
    IEditor *editor
        = EditorManager::openEditorWithContents(Constants::TERMINAL_EDITOR_ID, nullptr, {}, {}, flags);
    if (std::exchange(s_pendingTerminal, nullptr))
        return false;
    QTC_CHECK(editor);
    if (activation == EditorActivation::Activate)
        terminal->setFocus();
    return true;
}

/*!
    \internal

    Returns the terminals that are shown in editors.
*/
QList<TerminalWidget *> terminalsInEditors()
{
    QList<TerminalWidget *> result;
    for (IEditor *editor : DocumentModel::editorsForOpenedDocuments()) {
        if (editor->document()->id() != Constants::TERMINAL_EDITOR_ID)
            continue;
        if (auto terminal = editor->widget()->findChild<TerminalWidget *>())
            result << terminal;
    }
    return result;
}

/*!
    \internal

    Sends \a input to a running terminal with \a identifier that an editor
    holds and activates that editor. Returns \c false if there is none.
*/
bool sendInputToTerminalEditor(const Utils::Id &identifier, const QByteArray &input)
{
    for (IEditor *editor : DocumentModel::editorsForOpenedDocuments()) {
        if (editor->document()->id() != Constants::TERMINAL_EDITOR_ID)
            continue;
        auto terminal = editor->widget()->findChild<TerminalWidget *>();
        if (!terminal || terminal->identifier() != identifier || !terminal->sendInput(input))
            continue;
        EditorManager::activateEditor(editor);
        return true;
    }
    return false;
}

/*!
    \internal

    Closes the terminal editors, which ends their shells.
*/
void closeAllTerminalEditors()
{
    QList<IDocument *> documents = DocumentModel::openedDocuments();
    documents.removeIf([](IDocument *document) {
        return document->id() != Constants::TERMINAL_EDITOR_ID;
    });
    if (!documents.isEmpty())
        EditorManager::closeDocuments(documents, false);
}

} // namespace Terminal::Internal
