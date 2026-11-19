// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <functional>

QT_BEGIN_NAMESPACE
class QDockWidget;
class QMainWindow;
class QMenu;
class QPoint;
class QWidget;
QT_END_NAMESPACE

namespace Alien::Internal {

void addWebviewDock(QMainWindow *mainWindow, QDockWidget *dock, QWidget *view,
                    const std::function<bool()> &canClose);

// Backend that displays extension webview panels. Kept abstract so the plugin
// carries no HTML-engine dependency: static HTML is rendered by the in-tree
// litehtml widget, a page that runs script by QtWebEngine. Panels are
// addressed by the host-assigned id.
class WebviewRenderer
{
public:
    WebviewRenderer() = default;
    virtual ~WebviewRenderer() = default;
    Q_DISABLE_COPY_MOVE(WebviewRenderer)

    virtual void createPanel(const QString &id, const QString &viewType, const QString &title) = 0;

    // Runs script in the panel's page and hands back what it evaluated to. Only
    // a backend that has a script engine can; the rest say so.
    using ScriptResult = std::function<void(const QJsonValue &result, const QString &error)>;
    virtual void runScript(const QString &id, const QString &script, const ScriptResult &done)
    {
        Q_UNUSED(id)
        Q_UNUSED(script)
        done({}, QString("This webview backend cannot run scripts."));
    }

    // Whether the panel's page can run script as it stands. A backend without
    // a script engine says no, and a panel that declares enableScripts is moved
    // to one that has it.
    virtual bool runsScripts(const QString &id) const
    {
        Q_UNUSED(id)
        return false;
    }

    // What the extension said the panel needs, which is not the same as what
    // its first page happens to contain.
    virtual void setPanelOptions(const QString &id, const QJsonObject &options)
    {
        Q_UNUSED(id)
        Q_UNUSED(options)
    }
    virtual void setHtml(const QString &id, const QString &html) = 0;
    virtual void postMessage(const QString &id, const QJsonValue &message) = 0;
    virtual void reveal(const QString &id) { Q_UNUSED(id) }
    virtual void disposePanel(const QString &id) = 0;

    // Renderer -> host callbacks (set by ExtensionHost).
    std::function<void(const QString &id, const QJsonValue &message)> onMessage;
    std::function<void(const QString &id)> onDisposed;
    // The user closing a panel, which stays open when this says no.
    std::function<bool(const QString &id)> onCloseRequested;
    // A right click in the page, with the data-vscode-context of what was
    // clicked. The menu holds what the page itself offers, and is the
    // callback's to complete and show.
    std::function<void(const QString &id, const QJsonObject &context, QMenu *menu,
                       const QPoint &globalPos)> onContextMenu;
};

} // namespace Alien::Internal
