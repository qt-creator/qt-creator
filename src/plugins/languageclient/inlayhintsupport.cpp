// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "inlayhintsupport.h"

#include "client.h"
#include "languageclientmanager.h"
#include "languageclientutils.h"

#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <texteditor/displaysettings.h>
#include <texteditor/inlayhint.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>

#include <languageserverprotocol/lspmessages.h>
#include <languageserverprotocol/lsputils.h>

#include <utils/algorithm.h>
#include <utils/mimeutils.h>
#include <utils/qtcassert.h>

#include <QLoggingCategory>
#include <QPointer>
#include <QSet>
#include <QTextCursor>

using namespace Core;
using namespace LanguageServerProtocol;
using namespace Utils;

namespace LanguageClient::Internal {

static Q_LOGGING_CATEGORY(logInlayHints, "qtc.languageclient.inlayhints", QtWarningMsg);

static QString labelText(const InlayHintLabel &label)
{
    if (const auto text = std::get_if<QString>(&label))
        return *text;
    QString text;
    if (const auto parts = std::get_if<QList<InlayHintLabelPart>>(&label)) {
        for (const InlayHintLabelPart &part : *parts)
            text += part.value();
    }
    return text;
}

static void setTooltip(
    TextEditor::InlayHint &hint, const std::optional<InlayHintLabelPartTooltip> &tooltip)
{
    if (!tooltip)
        return;
    if (const auto text = std::get_if<QString>(&*tooltip)) {
        hint.tooltip = *text;
    } else if (const auto markup = std::get_if<MarkupContent>(&*tooltip)) {
        hint.tooltip = markup->value();
        hint.tooltipFormat = markup->kind() == MarkupKind::markdown ? Qt::MarkdownText
                                                                    : Qt::PlainText;
    }
}

static TextEditor::InlayHint::Kind kindOf(const std::optional<int> &kind)
{
    if (kind == InlayHintKind::Type)
        return TextEditor::InlayHint::Kind::Type;
    if (kind == InlayHintKind::Parameter)
        return TextEditor::InlayHint::Kind::Parameter;
    return TextEditor::InlayHint::Kind::Other;
}

static TextEditor::InlayHint toTextEditorHint(const LanguageServerProtocol::InlayHint &hint)
{
    TextEditor::InlayHint result;
    result.position = {hint.position().line() + 1, hint.position().character()};
    result.label = labelText(hint.label());
    result.kind = kindOf(hint.kind());
    setTooltip(result, hint.tooltip());
    result.paddingLeft = hint.paddingLeft().value_or(false);
    result.paddingRight = hint.paddingRight().value_or(false);
    return result;
}

class InlayHintSupportImpl : public QObject
{
    Q_OBJECT
public:
    InlayHintSupportImpl(Client *client) : m_client(client)
    {
        connect(
            &TextEditor::displaySettings().displayInlayHints, &BaseAspect::changed, this, [this] {
                for (IDocument *document : DocumentModel::openedDocuments()) {
                    auto doc = qobject_cast<TextEditor::TextDocument *>(document);
                    if (doc && m_client->documentOpen(doc))
                        requestInlayHints(doc);
                }
            });
        connect(EditorManager::instance(), &EditorManager::currentEditorChanged, this,
                [this](IEditor *editor) {
                    auto doc = editor ? qobject_cast<TextEditor::TextDocument *>(editor->document())
                                      : nullptr;
                    if (doc && m_outdated.contains(doc))
                        requestInlayHints(doc);
                });
    }

    void requestInlayHints(TextEditor::TextDocument *doc)
    {
        if (m_client->reachable()) {
            doRequestHints(doc);
            return;
        }
        if (!Utils::insert(m_queued, doc))
            return;
        connect(m_client, &Client::initialized, this,
            [this, doc, guard = QPointer<TextEditor::TextDocument>(doc)] {
                m_queued.remove(doc);
                if (guard)
                    doRequestHints(guard);
            },
            Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
    }

    void deactivate(TextEditor::TextDocument *doc)
    {
        m_queued.remove(doc);
        m_outdated.remove(doc);
        clearHints(doc);
    }

    // The documents in view get fresh hints right away, the others once they come
    // into view.
    void refresh()
    {
        QSet<IDocument *> visible;
        for (IEditor *editor : EditorManager::visibleEditors())
            visible.insert(editor->document());
        for (IDocument *document : DocumentModel::openedDocuments()) {
            auto doc = qobject_cast<TextEditor::TextDocument *>(document);
            if (!doc || !m_client->documentOpen(doc))
                continue;
            if (visible.contains(doc))
                requestInlayHints(doc);
            else
                m_outdated.insert(doc);
        }
    }

private:
    void clearHints(TextEditor::TextDocument *doc)
    {
        const MessageId id = m_runningRequests.take(doc->filePath());
        if (id.isValid())
            m_client->cancelRequest(id);
        doc->setInlayHints({});
    }

    bool providesInlayHints(TextEditor::TextDocument *doc) const
    {
        const DynamicCapabilities &dynamicCapabilities = m_client->dynamicCapabilities();
        if (const std::optional<bool> registered
            = dynamicCapabilities.isRegistered(InlayHintRequest::method)) {
            return *registered
                   && registrationApplies(
                       dynamicCapabilities.option(InlayHintRequest::method),
                       doc->filePath(),
                       doc->mimeType());
        }
        const std::optional<ServerCapabilitiesInlayHintProvider> &provider
            = m_client->capabilities().inlayHintProvider();
        if (!provider)
            return false;
        if (const auto enabled = std::get_if<bool>(&*provider))
            return *enabled;
        if (const auto options = std::get_if<InlayHintRegistrationOptions>(&*provider)) {
            return applies(
                options->documentSelector(),
                doc->filePath(),
                Utils::mimeTypeForName(doc->mimeType()));
        }
        return true;
    }

    void doRequestHints(TextEditor::TextDocument *doc)
    {
        QTC_ASSERT(m_client->reachable(), return);
        m_queued.remove(doc);
        m_outdated.remove(doc);

        // A client that follows the document without being its client, like Copilot,
        // must not replace the hints of the one that is.
        if (!m_client->documentOpen(doc)
            || LanguageClientManager::clientForDocument(doc) != m_client) {
            return;
        }

        if (!TextEditor::displaySettings().displayInlayHints() || !providesInlayHints(doc)) {
            clearHints(doc);
            return;
        }

        const FilePath filePath = doc->filePath();
        QTextCursor wholeDocument(doc->document());
        wholeDocument.select(QTextCursor::Document);
        InlayHintParams params;
        params.textDocument(TextDocumentIdentifier().uri(m_client->uriFor(filePath)));
        params.range(rangeOf(wholeDocument));
        const int documentVersion = m_client->documentVersion(filePath);
        auto responseCallback = [this, filePath, documentVersion](
                                    const Utils::Result<InlayHintRequestResult> &result) {
            m_runningRequests.remove(filePath);
            if (!result) {
                qCDebug(logInlayHints) << result.error();
                return;
            }
            handleInlayHints(filePath, *result, documentVersion);
        };
        qCDebug(logInlayHints) << "Requesting inlay hints for" << filePath << "with version"
                               << documentVersion;
        MessageId &id = m_runningRequests[filePath];
        if (id.isValid())
            m_client->cancelRequest(id);
        id = m_client->sendRequest<InlayHintRequest>(params, responseCallback);
    }

    void handleInlayHints(
        const FilePath &filePath, const InlayHintRequestResult &result, int documentVersion)
    {
        TextEditor::TextDocument *const doc
            = TextEditor::TextDocument::textDocumentForFilePath(filePath);
        if (!doc || LanguageClientManager::clientForDocument(doc) != m_client)
            return;

        if (m_client->documentVersion(filePath) != documentVersion)
            return;

        TextEditor::InlayHints hints;
        if (const auto serverHints = std::get_if<QList<LanguageServerProtocol::InlayHint>>(&result))
            hints = Utils::transform(*serverHints, &toTextEditorHint);
        doc->setInlayHints(hints);
    }

    Client * const m_client;
    QSet<TextEditor::TextDocument *> m_queued;
    QSet<TextEditor::TextDocument *> m_outdated;
    QHash<FilePath, MessageId> m_runningRequests;
};

InlayHintSupport::InlayHintSupport(Client *client)
    : d(new InlayHintSupportImpl(client))
{}

InlayHintSupport::~InlayHintSupport()
{
    delete d;
}

void InlayHintSupport::requestInlayHints(TextEditor::TextDocument *doc)
{
    d->requestInlayHints(doc);
}

void InlayHintSupport::deactivate(TextEditor::TextDocument *doc)
{
    d->deactivate(doc);
}

void InlayHintSupport::refresh()
{
    d->refresh();
}

} // namespace LanguageClient::Internal

#include <inlayhintsupport.moc>
