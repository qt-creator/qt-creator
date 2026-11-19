// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "autowebviewrenderer.h"

#include "alienconstants.h"

#ifdef ALIEN_WITH_LITEHTML
#include "litehtmlwebviewrenderer.h"
#endif
#include "webenginewebviewrenderer.h"

#include <coreplugin/icontext.h>

#include <texteditor/fontsettings.h>

#include <utils/theme/theme.h>

#include <QApplication>
#include <QCryptographicHash>
#include <QDockWidget>
#include <QFont>
#include <QFontInfo>
#include <QMainWindow>
#include <QMenu>
#include <QRegularExpression>

namespace Alien::Internal {

class CloseGuard final : public QObject
{
public:
    CloseGuard(QWidget *widget, const std::function<bool()> &canClose)
        : QObject(widget)
        , m_canClose(canClose)
    {
        widget->installEventFilter(this);
    }

    bool eventFilter(QObject *, QEvent *event) final
    {
        if (event->type() != QEvent::Close || m_canClose())
            return false;
        event->ignore();
        return true;
    }

private:
    const std::function<bool()> m_canClose;
};

void addWebviewDock(QMainWindow *mainWindow, QDockWidget *dock, QWidget *view,
                    const std::function<bool()> &canClose)
{
    // A panel is the extension's own interface. Left to itself the dock takes
    // the little its contents ask for, which for a web view is nothing at all,
    // and below this it cannot show a page.
    view->setMinimumWidth(320);
    dock->setWidget(view);
    mainWindow->addDockWidget(Qt::RightDockWidgetArea, dock);
    // Where Save, Undo and Redo go to the editor an extension draws.
    Core::IContext::attach(dock, Core::Context(Constants::WEBVIEW_CONTEXT));
    new CloseGuard(dock, canClose);
    // Pages are laid out for where VS Code opens them, beside the editor at
    // half the window. Narrower, a page that centers itself loses its left
    // side. Passed once, a dock in the right area trips an assert in a debug
    // Qt, where resizeDocks() checks the area against the length of the list.
    const int width = mainWindow->width() / 2;
    mainWindow->resizeDocks({dock, dock}, {width, width}, Qt::Horizontal);
}

AutoWebviewRenderer::AutoWebviewRenderer()
{
#ifdef ALIEN_WITH_LITEHTML
    m_static = std::make_unique<LiteHtmlWebviewRenderer>();
    adopt(m_static.get());
#endif
}

AutoWebviewRenderer::~AutoWebviewRenderer() = default;

// Forwards a backend's callbacks to our own, so the host sees one renderer no
// matter which backend a panel currently sits on. The guards matter: these are
// std::functions, and calling an unset one throws.
void AutoWebviewRenderer::adopt(WebviewRenderer *backend)
{
    backend->onMessage = [this](const QString &id, const QJsonValue &message) {
        if (onMessage)
            onMessage(id, message);
    };
    backend->onDisposed = [this](const QString &id) {
        m_panels.remove(id);
        if (onDisposed)
            onDisposed(id);
    };
    backend->onCloseRequested = [this](const QString &id) {
        return !onCloseRequested || onCloseRequested(id);
    };
    backend->onContextMenu = [this](const QString &id, const QJsonObject &context, QMenu *menu,
                                    const QPoint &globalPos) {
        if (onContextMenu)
            onContextMenu(id, context, menu, globalPos);
        else
            menu->popup(globalPos);
    };
}

// An extension declaring enableScripts has said what its panel needs, and
// nothing is guessed from the markup: a page that only quotes a script tag
// does not need a browser engine started for it, and one whose scripts arrive
// later does.
bool AutoWebviewRenderer::runsScripts(const QString &id) const
{
    const WebviewRenderer *backend = backendFor(id);
    return backend && backend->runsScripts(id);
}

// Running script means the engine, so a panel asked to is moved onto it,
// unless the extension said its panel runs none.
void AutoWebviewRenderer::runScript(const QString &id, const QString &script,
                                    const ScriptResult &done)
{
    if (!m_panels.contains(id)) {
        done({}, QString("There is no webview \"%1\".").arg(id));
        return;
    }
    if (m_panels.value(id).scripts == false) {
        done({}, QString("The webview \"%1\" does not run scripts.").arg(id));
        return;
    }
    if (!m_panels.value(id).upgraded)
        upgrade(id);
    if (WebviewRenderer *backend = backendFor(id))
        backend->runScript(id, script, done);
}

void AutoWebviewRenderer::setPanelOptions(const QString &id, const QJsonObject &options)
{
    const auto it = m_panels.find(id);
    if (it == m_panels.end())
        return;
    // Left out, it is false, as in VS Code.
    it->scripts = options.value("enableScripts").toBool();
    if (*it->scripts && !it->upgraded)
        upgrade(id);
    if (WebviewRenderer *backend = backendFor(id))
        backend->setPanelOptions(id, options);
}

WebviewRenderer *AutoWebviewRenderer::backendFor(const QString &id) const
{
    const auto it = m_panels.constFind(id);
    if (it == m_panels.constEnd())
        return nullptr;
    return it->upgraded ? m_engine.get() : m_static.get();
}

bool AutoWebviewRenderer::upgrade(const QString &id)
{
    const auto it = m_panels.find(id);
    if (it == m_panels.end())
        return false;
    if (it->upgraded)
        return true;

    if (!m_engine) {
        // First view of the session: this is where QtWebEngine actually starts.
        m_engine = std::make_unique<WebEngineWebviewRenderer>();
        adopt(m_engine.get());
    }

    if (m_static)
        m_static->disposePanel(id);
    m_engine->createPanel(id, it->viewType, it->title);
    if (!it->html.isEmpty())
        m_engine->setHtml(id, it->html);
    it->upgraded = true;
    return true;
}

void AutoWebviewRenderer::createPanel(const QString &id, const QString &viewType,
                                      const QString &title)
{
    m_panels.insert(id, Panel{viewType, title, {}, false});

    if (m_static) {
        m_static->createPanel(id, viewType, title);
        return;
    }
    // No static backend in this build: go straight to the engine.
    upgrade(id);
}


// The colors an extension's webview styles itself with: it writes
// var(--vscode-editor-background) and expects the editor to have said what that
// is. Without them a webview renders in whatever the engine defaults to - black
// on white inside a dark IDE - and the extension has no way to notice.
static QString themeVariables()
{
    // CSS wants the alpha last where it wants it at all, and Qt's HexArgb puts
    // it first, which a browser reads as a different colour entirely.
    const auto css = [](const QColor &c) {
        return QString("rgba(%1, %2, %3, %4)")
            .arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alphaF());
    };
    const auto color = [css](Utils::Theme::Color role) {
        return css(Utils::creatorColor(role));
    };
    const QFont font = QApplication::font();
    const TextEditor::FontSettingsData fixed = TextEditor::globalFontSettings().data();
    // A webview shows document-like content, so the editor's own colors are the
    // ones it should read, not the window chrome's.
    const QTextCharFormat textFormat = fixed.toTextCharFormat(TextEditor::C_TEXT);
    const QString editorBackground = css(textFormat.background().color());
    const QString editorForeground = css(textFormat.foreground().color());

    const QList<QPair<QString, QString>> variables = {
        {"foreground", editorForeground},
        {"editor-foreground", editorForeground},
        {"editor-background", editorBackground},
        {"editorWidget-background", editorBackground},
        {"sideBar-background", color(Utils::Theme::BackgroundColorNormal)},
        {"panel-background", color(Utils::Theme::BackgroundColorNormal)},
        {"panel-border", color(Utils::Theme::SplitterColor)},
        {"widget-border", color(Utils::Theme::SplitterColor)},
        {"focusBorder", color(Utils::Theme::TextColorLink)},
        {"descriptionForeground", color(Utils::Theme::TextColorDisabled)},
        {"disabledForeground", color(Utils::Theme::TextColorDisabled)},
        {"errorForeground", color(Utils::Theme::TextColorError)},
        {"textLink-foreground", color(Utils::Theme::TextColorLink)},
        {"textLink-activeForeground", color(Utils::Theme::TextColorLink)},
        {"textPreformat-foreground", color(Utils::Theme::TextColorNormal)},
        {"button-background", color(Utils::Theme::BackgroundColorSelected)},
        {"button-foreground", color(Utils::Theme::TextColorNormal)},
        {"button-hoverBackground", color(Utils::Theme::BackgroundColorHover)},
        {"input-background", color(Utils::Theme::BackgroundColorNormal)},
        {"input-foreground", color(Utils::Theme::TextColorNormal)},
        {"input-border", color(Utils::Theme::SplitterColor)},
        {"list-hoverBackground", color(Utils::Theme::BackgroundColorHover)},
        {"list-activeSelectionBackground", color(Utils::Theme::BackgroundColorSelected)},
        {"list-activeSelectionForeground", color(Utils::Theme::TextColorNormal)},
    };

    QString declarations;
    for (const auto &[name, value] : variables)
        declarations += QString("--vscode-%1: %2;").arg(name, value);
    // Everything a webview sizes is relative to these two, and CSS counts in
    // pixels where the fonts here are described in points.
    const auto pixelSize = [](const QFont &f) { return QFontInfo(f).pixelSize(); };
    declarations += QString("--vscode-font-family: '%1';").arg(font.family());
    declarations += QString("--vscode-font-size: %1px;").arg(pixelSize(font));
    declarations += QString("--vscode-editor-font-family: '%1';").arg(fixed.family());
    declarations += QString("--vscode-editor-font-size: %1px;").arg(pixelSize(fixed.font()));
    return declarations;
}

static QString themeStyle()
{
    return ":root {" + themeVariables() + "}"
           + "body { color: var(--vscode-editor-foreground);"
             " background-color: var(--vscode-editor-background);"
             " font-family: var(--vscode-font-family);"
             " font-size: var(--vscode-font-size); }";
}

// The theme variables reach a page as a <style> of our own, and the page says
// what it allows: hexeditor's policy is "style-src file:", which is what an
// inline style is not. The page then reads a font size that is not there and
// lays itself out around a NaN, so its whole grid stays empty. VS Code writes
// into the document too and amends the policy to match.
static QString withInlineStylesAllowed(const QString &html, const QString &style)
{
    // The value is taken as far as the quote it opened with: a policy is full
    // of single quotes ('none', 'nonce-...'), and stopping at the first of them
    // captures the first directive alone and cuts the attribute in half.
    static const QRegularExpression policy(
        R"(<meta[^>]*http-equiv\s*=\s*["']Content-Security-Policy["'][^>]*?)"
        R"(content\s*=\s*(["'])(.*?)\1)",
        QRegularExpression::CaseInsensitiveOption
            | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch match = policy.match(html);
    if (!match.hasMatch())
        return html;

    // A policy is written with whatever whitespace the extension likes, so its
    // directives and their sources are read as tokens rather than by position.
    static const QRegularExpression space("\\s+");
    QStringList directives = match.captured(2).split(';', Qt::SkipEmptyParts);
    int styles = -1;
    int fallback = -1;
    for (int i = 0; i < directives.size(); ++i) {
        const QString name
            = directives.at(i).trimmed().split(space, Qt::SkipEmptyParts).value(0).toLower();
        if (name == "style-src")
            styles = i;
        else if (name == "default-src")
            fallback = i;
    }
    if (styles < 0 && fallback < 0)
        return html; // nothing here restricts a style

    if (styles < 0) {
        // What default-src allows is what a style is allowed, minus the "none"
        // that a browser drops anyway once a list says anything else.
        QStringList sources = directives.at(fallback).trimmed().split(space,
                                                                     Qt::SkipEmptyParts);
        sources.removeFirst();
        sources.removeAll("'none'");
        directives.append(" style-src " + sources.join(' '));
        styles = directives.size() - 1;
    }
    // Next to a nonce or a hash, 'unsafe-inline' is ignored, so the style is
    // let in by its own hash.
    const QString allowed = directives.at(styles);
    if (allowed.contains("'nonce-") || allowed.contains("'sha")) {
        const QByteArray hash = QCryptographicHash::hash(style.toUtf8(),
                                                         QCryptographicHash::Sha256);
        directives[styles] += " 'sha256-" + QString::fromLatin1(hash.toBase64()) + '\'';
    } else if (allowed.contains("'unsafe-inline'")) {
        return html;
    } else {
        directives[styles] += " 'unsafe-inline'";
    }
    QString amended = html;
    amended.replace(match.capturedStart(2), match.capturedLength(2), directives.join(';'));
    return amended;
}

QString themedWebviewHtml(const QString &html)
{
    const bool dark = Utils::creatorTheme()
                      && Utils::creatorTheme()->flag(Utils::Theme::DarkUserInterface);
    const QString kind = dark ? QString("vscode-dark") : QString("vscode-light");
    const QString style = themeStyle();
    const QString head = QString("<style>%1</style>").arg(style);

    QString themed = withInlineStylesAllowed(html, style);

    // Where VS Code puts them, which is where an extension looks: hexeditor
    // reads document.documentElement.getAttribute("style") and parses the
    // variables out of it, and its rows are as high as the editor font size
    // plus eight - NaN pixels when the attribute is not there.
    static const QRegularExpression htmlTag(R"(<html\b[^>]*)",
                                            QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch match = htmlTag.match(themed); match.hasMatch()) {
        static const QRegularExpression styleAttribute(R"(style\s*=\s*(["'])(.*?)\1)",
                                                       QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch attribute = styleAttribute.match(match.captured());
        if (attribute.hasMatch()) {
            themed.insert(match.capturedStart() + attribute.capturedEnd(2),
                          ';' + themeVariables());
        } else {
            themed.insert(match.capturedEnd(),
                          QString(" style=\"%1\"").arg(themeVariables()));
        }
    }

    const qsizetype headEnd = themed.indexOf("</head>", 0, Qt::CaseInsensitive);
    if (headEnd >= 0)
        themed.insert(headEnd, head);
    else
        themed.prepend(head);

    const qsizetype bodyStart = themed.indexOf("<body", 0, Qt::CaseInsensitive);
    if (bodyStart >= 0) {
        const qsizetype bodyEnd = themed.indexOf('>', bodyStart);
        if (bodyEnd >= 0) {
            themed.insert(bodyEnd, QString(" class=\"%1\" data-vscode-theme-kind=\"%1\"")
                                       .arg(kind));
        }
    }
    return themed;
}

void AutoWebviewRenderer::setHtml(const QString &id, const QString &html)
{
    const auto it = m_panels.find(id);
    if (it == m_panels.end())
        return;
    it->html = themedWebviewHtml(html);

    if (WebviewRenderer *backend = backendFor(id))
        backend->setHtml(id, it->html);
}

void AutoWebviewRenderer::postMessage(const QString &id, const QJsonValue &message)
{
    const auto it = m_panels.find(id);
    if (it == m_panels.end() || it->scripts == false)
        return; // nothing in a page without scripts listens

    // A message means the extension expects script in the page to act on it,
    // which the static backend cannot do - so this is the other upgrade point.
    if (!it->upgraded)
        upgrade(id);

    if (WebviewRenderer *backend = backendFor(id))
        backend->postMessage(id, message);
}

void AutoWebviewRenderer::reveal(const QString &id)
{
    if (WebviewRenderer *backend = backendFor(id))
        backend->reveal(id);
}

void AutoWebviewRenderer::disposePanel(const QString &id)
{
    if (WebviewRenderer *backend = backendFor(id))
        backend->disposePanel(id);
    m_panels.remove(id);
}

} // namespace Alien::Internal
