// Copyright (C) 2022 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0+ OR GPL-3.0 WITH Qt-GPL-exception-1.0

#pragma once

#include "shellintegration.h"
#include "shortcutmap.h"

#include <coreplugin/actionmanager/command.h>
#include <coreplugin/icontext.h>
#include <coreplugin/terminal/searchableterminal.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <utils/qtcprocess.h>
#include <utils/terminalhooks.h>

#include <memory>

namespace Terminal {

using RegisteredAction = std::unique_ptr<QAction, std::function<void(QAction *)>>;

class TerminalWidget : public Core::SearchableTerminal
{
    Q_OBJECT
public:
    TerminalWidget(QWidget *parent = nullptr,
                   const Utils::Terminal::OpenTerminalParameters &openParameters = {});
    ~TerminalWidget() override;

    void closeTerminal();
    void resetZoom();
    int zoomLevel() const;
    void setZoomLevel(int level);

    const Utils::Terminal::OpenTerminalParameters &openParameters() const;

    QString sessionKey() const;
    void setSessionKey(const QString &key);

    void setShellName(const QString &shellName);
    QString shellName() const;
    QString title() const;

    Utils::FilePath cwd() const;
    Utils::CommandLine currentCommand() const;
    std::optional<Utils::Id> identifier() const;
    Utils::ProcessState processState() const;

    void restart(const Utils::Terminal::OpenTerminalParameters &openParameters);
    bool sendInput(const QByteArray &input);

    static void initActions(QObject *parent);

    void unlockGlobalAction(const Utils::Id &commandId);

signals:
    void started(qint64 pid);
    void finished(int exitCode);
    void cwdChanged(const Utils::FilePath &cwd);
    void commandChanged(const Utils::CommandLine &cmd);
    void titleChanged();

protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    bool event(QEvent *event) override;

    void onReadyRead(bool forceFlush);
    void setupFont();
    void setupPty();
    void startShellIfSized();
    void setupColors();
    void setupActions();

    void handleEscKey(QKeyEvent *event);

    Utils::FilePath shellFilePath() const;

    void selectionChanged(const std::optional<Selection> &newSelection) override;
    void linkActivated(const Link &link) override;
    void contextMenuRequested(const QPoint &pos) override;

    qint64 writeToPty(const QByteArray &data) override;
    bool resizePty(QSize newSize) override;
    void setClipboard(const QString &text) override;
    void confirmUnsafePaste(const QString &text,
                            QObject *guard,
                            const std::function<void(bool)> &onDecided) override;
    std::optional<TerminalView::Link> toPathOrWebLink(const QString &text);
    std::optional<TerminalView::Link> sniffLink(const QString &text);
    std::optional<TerminalView::Link> toLink(const QString &text) override;

    void registerShortcut(Core::Command *command);

    void updateCopyState();

private:
    Core::Context m_context;
    std::unique_ptr<Utils::Process> m_process;
    bool m_waitingForSize = false;
    std::unique_ptr<ShellIntegration> m_shellIntegration;

    QString m_shellName;
    QString m_title;

    Utils::Id m_identifier;

    Utils::Terminal::OpenTerminalParameters m_openParameters;
    QByteArray m_pendingInput;

    Utils::FilePath m_cwd;
    Utils::CommandLine m_currentCommand;

    // The answer sniffLink gave for the word the pointer was last over.
    struct LinkCache
    {
        QString text;
        Utils::FilePath cwd;
        std::optional<TerminalView::Link> link;
    };
    // Most recently used first, bounded in toLink. Dropped whenever the shell
    // writes, because that is the only thing that can create or remove the
    // file an entry's answer is about.
    QList<LinkCache> m_linkCache;

    RegisteredAction m_copy;
    RegisteredAction m_paste;
    RegisteredAction m_clearSelection;
    RegisteredAction m_clearTerminal;
    RegisteredAction m_selectAll;
    RegisteredAction m_moveCursorWordLeft;
    RegisteredAction m_moveCursorWordRight;
    RegisteredAction m_deleteWordLeft;
    RegisteredAction m_deleteLineLeft;
    RegisteredAction m_closeTerminal;
    RegisteredAction m_zoomIn;
    RegisteredAction m_zoomOut;
    RegisteredAction m_zoomReset;

    mutable QString m_sessionKey;

    Internal::ShortcutMap m_shortcutMap;

    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;
};

} // namespace Terminal
