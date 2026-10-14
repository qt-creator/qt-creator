// Copyright (C) 2018 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "languageclientcompletionassist.h"

#include "client.h"
#include "dynamiccapabilities.h"
#include "languageclientutils.h"
#include "snippet.h"

#include <languageserverprotocol/lsputils.h>
#include <texteditor/codeassist/assistinterface.h>
#include <texteditor/codeassist/genericproposal.h>
#include <texteditor/codeassist/genericproposalmodel.h>
#include <texteditor/codeassist/genericproposalwidget.h>
#include <texteditor/snippets/snippet.h>
#include <texteditor/snippets/snippetassistcollector.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>
#include <utils/algorithm.h>
#include <utils/textutils.h>
#include <utils/utilsicons.h>

#include <QDebug>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>
#include <QTime>

#include <memory>

static Q_LOGGING_CATEGORY(LOGLSPCOMPLETION, "qtc.languageclient.completion", QtWarningMsg);

using namespace LanguageServerProtocol;
using namespace TextEditor;

namespace LanguageClient {

/// The edit of \a item as a plain text edit, replacing where the server offers both.
static std::optional<TextEdit> textEditOf(const CompletionItem &item)
{
    if (!item.textEdit())
        return std::nullopt;
    if (const auto edit = std::get_if<TextEdit>(&*item.textEdit()))
        return *edit;
    const auto &edit = std::get<InsertReplaceEdit>(*item.textEdit());
    return TextEdit().range(edit.replace()).newText(edit.newText());
}

// Maps positions of the document as it was when the tracker was created to the current one.
class DocumentChangeTracker final : public QObject
{
public:
    explicit DocumentChangeTracker(QTextDocument *document)
        : QObject(document)
        , m_characterCount(document->characterCount())
        , m_undoStepsBefore(document->availableUndoSteps())
    {
        for (QTextBlock block = document->begin(); block.isValid(); block = block.next())
            m_blockStarts << block.position();
        connect(document, &QTextDocument::contentsChange,
                this, [this, document](int position, int removed, int added) {
                    // Later edits add undo steps again, so check on every change.
                    if (m_revision != -1 && document->availableUndoSteps() < m_undoSteps)
                        m_itemUndone = true;
                    m_changes.append({position, removed, added});
                });
    }

    void itemApplied()
    {
        const QTextDocument *document = this->document();
        m_revision = document->revision();
        m_undoSteps = document->availableUndoSteps();
        m_itemAddedUndoStep = m_undoSteps > m_undoStepsBefore;
    }

    // Applies edits given in the coordinates of the original document. Calls
    // beforeFirstEdit only if one of them is applied.
    void apply(const QList<TextEdit> &edits, const std::function<void()> &beforeFirstEdit)
    {
        QTextDocument *document = this->document();
        if (m_itemUndone) {
            qCDebug(LOGLSPCOMPLETION) << "dropping resolved edits of an undone completion";
            return;
        }
        QTextCursor cursor(document);
        bool join = m_itemAddedUndoStep && document->revision() == m_revision;
        bool edited = false;
        // Each edit gets its own edit block, so that its change is reported, and mapped,
        // before the next one. One block would report a single change spanning all of them.
        for (const TextEdit &edit : edits) {
            const std::optional<std::pair<int, int>> range = map(edit.range());
            if (!range) {
                qCDebug(LOGLSPCOMPLETION) << "dropping a resolved edit in changed text";
                continue;
            }
            if (!edited) {
                beforeFirstEdit();
                edited = true;
            }
            if (join)
                cursor.joinPreviousEditBlock();
            else
                cursor.beginEditBlock();
            join = true;
            cursor.setPosition(range->first);
            cursor.setPosition(range->second, QTextCursor::KeepAnchor);
            cursor.insertText(edit.newText());
            cursor.endEditBlock();
        }
    }

private:
    class Change
    {
    public:
        int position;
        int removed;
        int added;
    };

    QTextDocument *document() const { return static_cast<QTextDocument *>(parent()); }

    // Whether a position stays before or after text inserted right at it.
    enum class Gravity { Left, Right };

    std::optional<int> offset(const Position &position) const
    {
        if (position.line() < 0 || position.line() >= m_blockStarts.size())
            return std::nullopt;
        const int blockStart = m_blockStarts.at(position.line());
        const int blockEnd = position.line() + 1 < m_blockStarts.size()
                                 ? m_blockStarts.at(position.line() + 1)
                                 : m_characterCount;
        return blockStart + qBound(0, position.character(), blockEnd - 1 - blockStart);
    }

    // Returns false if the position is in text the change replaced.
    static bool follow(int &position, const Change &change, Gravity gravity)
    {
        const int delta = change.added - change.removed;
        const bool insertedAt = change.removed == 0 && position == change.position;
        if (insertedAt && gravity == Gravity::Left)
            return true;
        if (position >= change.position + change.removed)
            position += delta;
        else if (position > change.position && delta != 0)
            return false;
        return true;
    }

    // The offsets of the range in the current document, or nothing if changed text
    // lies in it.
    std::optional<std::pair<int, int>> map(const Range &range) const
    {
        std::optional<int> start = offset(range.start());
        std::optional<int> end = offset(range.end());
        if (!start || !end)
            return std::nullopt;
        const Gravity endGravity = range.start() == range.end() ? Gravity::Right
                                                                : Gravity::Left;
        for (const Change &change : m_changes) {
            const bool inRange = change.removed == 0
                                     ? *start < change.position && change.position < *end
                                     : change.position < *end
                                           && change.position + change.removed > *start;
            if (inRange && change.added != change.removed)
                return std::nullopt;
            if (!follow(*start, change, Gravity::Right) || !follow(*end, change, endGravity))
                return std::nullopt;
        }
        if (*start > *end)
            return std::nullopt;
        return std::make_pair(*start, *end);
    }

    QList<int> m_blockStarts;
    const int m_characterCount;
    QList<Change> m_changes;
    int m_revision = -1;
    const int m_undoStepsBefore;
    int m_undoSteps = 0;
    bool m_itemAddedUndoStep = false;
    bool m_itemUndone = false;
};

static bool serverResolvesCompletionItems(const Client *client)
{
    const DynamicCapabilities &dynamicCapabilities = client->dynamicCapabilities();
    if (dynamicCapabilities.isRegistered(CompletionRequest::method).value_or(false)) {
        const Utils::Result<CompletionOptions> options = fromJson<CompletionOptions>(
            dynamicCapabilities.option(CompletionRequest::method));
        return options && options->resolveProvider().value_or(false);
    }
    if (const std::optional<CompletionOptions> &options = client->capabilities().completionProvider())
        return options->resolveProvider().value_or(false);
    return false;
}

LanguageClientCompletionItem::LanguageClientCompletionItem(CompletionItem item, Client *client)
    : m_item(std::move(item))
    , m_client(client)
{ }

bool LanguageClientCompletionItem::needsResolve() const
{
    if (!m_client)
        return false;
    if (const std::optional<QList<TextEdit>> edits = m_item.additionalTextEdits()) {
        if (!edits->isEmpty())
            return false;
    }
    return serverResolvesCompletionItems(m_client);
}

QString LanguageClientCompletionItem::text() const
{ return m_item.label(); }

bool LanguageClientCompletionItem::implicitlyApplies() const
{
    // only implicitly apply this item if there is no textEdit otherwise the user has to confirm
    // the completion
    return !m_item.textEdit();
}

bool LanguageClientCompletionItem::prematurelyApplies(const QChar &typedCharacter) const
{
    if (m_item.commitCharacters()
        && m_item.commitCharacters()->contains(QString(typedCharacter))) {
        m_triggeredCommitCharacter = typedCharacter;
        return true;
    }
    return false;
}

void LanguageClientCompletionItem::apply(TextEditorWidget *editorWidget,
                                         int /*basePosition*/) const
{
    QTC_ASSERT(editorWidget, return);
    // Edits added on resolve refer to the document before this item was applied.
    // Sending the request before applying the item lets the server resolve against
    // the same document.
    QPointer<DocumentChangeTracker> tracker;
    if (needsResolve()) {
        tracker = new DocumentChangeTracker(editorWidget->document());
        // The response handler is dropped without being called when the client resets.
        const std::shared_ptr<void> cleanup(nullptr, [tracker](void *) { delete tracker.data(); });
        m_client->sendRequest<CompletionResolveRequest>(
            m_item,
            [tracker, cleanup, client = m_client, widget = QPointer<TextEditorWidget>(editorWidget)](
                const Utils::Result<CompletionItem> &result) {
                if (!tracker)
                    return;
                if (!result) {
                    if (client)
                        client->log(QtWarningMsg, result.error());
                    return;
                }
                if (const std::optional<QList<TextEdit>> edits = result->additionalTextEdits()) {
                    // A proposal requested meanwhile refers to the document before these
                    // edits, so request it again after them.
                    bool assistSuspended = false;
                    tracker->apply(*edits, [widget, &assistSuspended] {
                        if (widget && widget->isAssistRunning()) {
                            widget->suspendAssist();
                            assistSuspended = true;
                        }
                    });
                    if (assistSuspended && widget)
                        widget->resumeAssist();
                }
            });
    }
    // One undo step, which the resolved edits can join. Not for snippets: the editor
    // ends snippet mode on a change reported after it set up the snippet.
    QTextCursor editBlock(editorWidget->document());
    if (!isSnippet())
        editBlock.beginEditBlock();

    if (const std::optional<TextEdit> edit = textEditOf(m_item)) {
        applyTextEdit(editorWidget, *edit, isSnippet());
    } else {
        const int pos = editorWidget->position();
        const QString textToInsert(m_item.insertText().value_or(text()));
        int length = 0;
        for (auto it = textToInsert.crbegin(), end = textToInsert.crend(); it != end; ++it) {
            if (it->toLower() != editorWidget->characterAt(pos - length - 1).toLower()) {
                length = 0;
                break;
            }
            ++length;
        }
        QTextCursor cursor = editorWidget->textCursorAt(pos);
        cursor.movePosition(QTextCursor::StartOfLine, QTextCursor::KeepAnchor);
        const QString blockTextUntilPosition = cursor.selectedText();
        static const QRegularExpression identifier("[a-zA-Z_][a-zA-Z0-9_]*$");
        QRegularExpressionMatch match = identifier.match(blockTextUntilPosition);
        int matchLength = match.hasMatch() ? match.capturedLength(0) : 0;
        length = qMax(length, matchLength);
        if (isSnippet()) {
            const SnippetParser parse = snippetParser(editorWidget);
            editorWidget->replace(pos - length, length, {});
            editorWidget->insertCodeSnippet(pos - length, textToInsert, parse);
        } else {
            editorWidget->replace(pos - length, length, textToInsert);
        }
    }

    if (auto additionalEdits = m_item.additionalTextEdits()) {
        for (const auto &edit : *additionalEdits)
            applyTextEdit(editorWidget, edit);
    }
    if (!m_triggeredCommitCharacter.isNull())
        editorWidget->insertCodeSnippet(editorWidget->position(),
                                      m_triggeredCommitCharacter,
                                      &Snippet::parse);
    if (!isSnippet())
        editBlock.endEditBlock();

    if (tracker)
        tracker->itemApplied();
}

QIcon LanguageClientCompletionItem::icon() const
{
    QIcon icon;
    using namespace Utils::CodeModelIcon;
    switch (m_item.kind().value_or(CompletionItemKind::Text)) {
    case CompletionItemKind::Method:
    case CompletionItemKind::Function:
    case CompletionItemKind::Constructor: icon = iconForType(FuncPublic); break;
    case CompletionItemKind::Field:
    case CompletionItemKind::Variable: icon = iconForType(VarPublic); break;
    case CompletionItemKind::Class: icon = iconForType(Class); break;
    case CompletionItemKind::Module: icon = iconForType(Namespace); break;
    case CompletionItemKind::Property: icon = iconForType(Property); break;
    case CompletionItemKind::Enum: icon = iconForType(Enum); break;
    case CompletionItemKind::Keyword: icon = iconForType(Keyword); break;
    case CompletionItemKind::Snippet: icon = QIcon(":/texteditor/images/snippet.png"); break;
    case CompletionItemKind::EnumMember: icon = iconForType(Enumerator); break;
    case CompletionItemKind::Struct: icon = iconForType(Struct); break;
    default: icon = iconForType(Unknown); break;
    }
    return icon;
}

QString LanguageClientCompletionItem::detail() const
{
    if (const auto &documentation = m_item.documentation()) {
        // TODO markdown parser?
        const QString detailDocText = plainText(*documentation);
        if (!detailDocText.isEmpty())
            return detailDocText;
    }
    return m_item.detail().value_or(text());
}

bool LanguageClientCompletionItem::isSnippet() const
{
    return m_item.insertTextFormat() == InsertTextFormat::Snippet;
}

bool LanguageClientCompletionItem::isValid() const
{
    return !m_item.label().isEmpty();
}

quint64 LanguageClientCompletionItem::hash() const
{
    return qHash(m_item.label()); // TODO: naaaa
}

CompletionItem LanguageClientCompletionItem::item() const
{
    return m_item;
}

QChar LanguageClientCompletionItem::triggeredCommitCharacter() const
{
    return m_triggeredCommitCharacter;
}

const QString &LanguageClientCompletionItem::sortText() const
{
    if (m_sortText.isEmpty())
        m_sortText = m_item.sortText().has_value() ? *m_item.sortText() : m_item.label();
    return m_sortText;
}

bool LanguageClientCompletionItem::hasSortText() const
{
    return m_item.sortText().has_value();
}

QString LanguageClientCompletionItem::filterText() const
{
    if (m_filterText.isEmpty())
        m_filterText = m_item.filterText().value_or(m_item.label());
    return m_filterText;
}

bool LanguageClientCompletionItem::operator <(const LanguageClientCompletionItem &other) const
{
    return sortText() < other.sortText();
}

bool LanguageClientCompletionItem::isPerfectMatch(int pos, QTextDocument *doc) const
{
    QTC_ASSERT(doc, return false);
    using namespace Utils::Text;
    if (auto additionalEdits = m_item.additionalTextEdits()) {
        if (!additionalEdits->isEmpty())
            return false;
    }
    if (isSnippet())
        return false;
    if (const std::optional<TextEdit> edit = textEditOf(m_item)) {
        const int start = positionInDocument(edit->range().start(), doc);
        const int end = positionInDocument(edit->range().end(), doc);
        return textAt(doc, start, end - start) == edit->newText();
    }
    const QString textToInsert(m_item.insertText().value_or(text()));
    const int length = textToInsert.size();
    return textToInsert == textAt(doc, pos - length, length);
}

bool LanguageClientCompletionItem::isDeprecated() const
{
    if (const auto &tags = m_item.tags(); tags && tags->contains(CompletionItemTag::Deprecated))
        return true;
    if (const auto deprecated = m_item.deprecated())
        return *deprecated;
    return false;
}

class LanguageClientCompletionModel : public GenericProposalModel
{
public:
    // GenericProposalModel interface
    bool containsDuplicates() const override { return false; }
    bool isSortable(const QString &/*prefix*/) const override;
    void sort(const QString &prefix) override;
    bool supportsPrefixExpansion() const override { return false; }

    QList<AssistProposalItemInterface *> items() const { return m_currentItems; }
};

bool LanguageClientCompletionModel::isSortable(const QString &) const
{
    return Utils::anyOf(items(), [](AssistProposalItemInterface *i) {
        auto item = dynamic_cast<LanguageClientCompletionItem *>(i);
        return !item || item->hasSortText();
    });
}

void LanguageClientCompletionModel::sort(const QString &prefix)
{
    std::sort(m_currentItems.begin(), m_currentItems.end(),
              [&prefix] (AssistProposalItemInterface *a, AssistProposalItemInterface *b){
        const auto lca = dynamic_cast<LanguageClientCompletionItem *>(a);
        const auto lcb = dynamic_cast<LanguageClientCompletionItem *>(b);
        if (!lca && !lcb)
            return a->text() < b->text();
        if (lca && lcb)
            return *lca < *lcb;
        if (prefix.isEmpty())
            return lca && !lcb;
        if (!lca)
            return a->text().toLower().startsWith(prefix.toLower());
        return !b->text().toLower().startsWith(prefix.toLower());
    });
}

class LanguageClientCompletionWidget : public GenericProposalWidget
{
public:
    LanguageClientCompletionWidget(const IAssistProvider *provider)
        : m_provider(provider)
    {}

    ~LanguageClientCompletionWidget() { deleteCurrentProcessor(); }

    void deleteCurrentProcessor()
    {
        if (m_processor) {
            m_processor->cancel();
            if (!m_processor->running())
                delete m_processor;
            m_processor = nullptr;
        }
    }

    void setProposal(IAssistProposal *proposal, const QString &prefix)
    {
        if (!proposal) {
            // Close the proposal if we have no running processor otherwise ignore the empty
            // proposal and wait for the processor to finish
            if (!m_processor || !m_processor->running())
                closeProposal();
            return;
        }
        if (proposal->id() != TextEditor::Constants::GENERIC_PROPOSAL_ID) {
            // We received something else than a generic proposal so we cannot update the model
            closeProposal();
            return;
        }
        updateModel(proposal->model().staticCast<GenericProposalModel>(), prefix);
        delete proposal;
    }

    void updateProposal(std::unique_ptr<AssistInterface> &&interface) override
    {
        deleteCurrentProcessor();
        if (!m_provider) {
            GenericProposalWidget::updateProposal(std::move(interface));
            return;
        }
        m_processor = m_provider->createProcessor(interface.get());
        QTC_ASSERT(m_processor, return);

        const QString prefix = interface->textAt(m_basePosition,
                                                 interface->position() - m_basePosition);

        m_processor->setAsyncCompletionAvailableHandler([this, processor = m_processor, prefix](
                                                            IAssistProposal *proposal) {
            QTC_ASSERT(processor == m_processor, return);
            if (!processor->running()) {
                // do not delete this processor directly since this function is called from within the processor
                QMetaObject::invokeMethod(
                    QCoreApplication::instance(),
                    [processor] { delete processor; },
                    Qt::QueuedConnection);
                m_processor = nullptr;
            }
            setProposal(proposal, prefix);
        });

        setProposal(m_processor->start(std::move(interface)), prefix);
        if (m_processor && !m_processor->running()) {
            delete m_processor;
            m_processor = nullptr;
        }
    }

private:
    QPointer<const IAssistProvider> m_provider;
    std::optional<MessageId> m_currentRequestId;
    IAssistProcessor *m_processor = nullptr;
};

class LanguageClientCompletionProposal : public GenericProposal
{
public:
    LanguageClientCompletionProposal(const IAssistProvider *provider,
                                     int cursorPos,
                                     LanguageClientCompletionModel *model)
        : GenericProposal(cursorPos, GenericProposalModelPtr(model))
        , m_model(model)
        , m_provider(provider)
    {}

    // IAssistProposal interface
    bool hasItemsToPropose(const QString &prefix, AssistReason reason) const override
    {
        if (m_model->size() <= 0 || m_document.isNull())
            return false;

        if (!prefix.isEmpty()) {
            m_model->filter(prefix);
            m_model->setPrefilterPrefix(prefix);
        }

        return m_model->keepPerfectMatch(reason)
                || !Utils::anyOf(m_model->items(), [this](AssistProposalItemInterface *item){
            if (const auto lcItem = dynamic_cast<LanguageClientCompletionItem *>(item))
                return lcItem->isPerfectMatch(m_pos, m_document);
            return false;
        });
    }

    IAssistProposalWidget *createWidget() const override
    {
        return new LanguageClientCompletionWidget(m_provider);
    }

    LanguageClientCompletionModel *m_model;
    QPointer<QTextDocument> m_document;
    QPointer<const IAssistProvider> m_provider;
    int m_pos = -1;
};

LanguageClientCompletionAssistProcessor::LanguageClientCompletionAssistProcessor(
    Client *client, const IAssistProvider *provider, const QString &snippetsGroup)
    : m_client(client)
    , m_provider(provider)
    , m_snippetsGroup(snippetsGroup)
{}

LanguageClientCompletionAssistProcessor::~LanguageClientCompletionAssistProcessor()
{
    QTC_ASSERT(!running(), cancel());
}

QTextDocument *LanguageClientCompletionAssistProcessor::document() const
{
    return interface()->textDocument();
}

QList<AssistProposalItemInterface *> LanguageClientCompletionAssistProcessor::generateCompletionItems(
    const QList<CompletionItem> &items) const
{
    return Utils::transform<QList<AssistProposalItemInterface *>>(
        items, [client = m_client.data()](const CompletionItem &item) {
            return new LanguageClientCompletionItem(item, client);
        });
}

static QString assistReasonString(AssistReason reason)
{
    switch (reason) {
    case IdleEditor: return QString("idle editor");
    case ActivationCharacter: return QString("activation character");
    case ExplicitlyInvoked: return QString("explicitly invoking");
    }
    return QString("unknown reason");
}

IAssistProposal *LanguageClientCompletionAssistProcessor::perform()
{
    QTC_ASSERT(m_client, return nullptr);
    QTC_ASSERT(!running(), cancel());
    m_pos = interface()->position();
    m_basePos = m_pos;
    auto isIdentifierChar = [](const QChar &c) { return c.isLetterOrNumber() || c == '_'; };
    while (m_basePos > 0 && isIdentifierChar(interface()->characterAt(m_basePos - 1)))
        --m_basePos;
    if (interface()->reason() == IdleEditor) {
        // Trigger an automatic completion request only when we are on a word with at least n "identifier" characters
        if (m_pos - m_basePos < globalCompletionSettings().characterThreshold())
            return nullptr;
        if (m_client->documentUpdatePostponed(interface()->filePath())) {
            m_postponedUpdateConnection
                = QObject::connect(m_client,
                                   &Client::documentUpdated,
                                   [this](TextEditor::TextDocument *document) {
                                       if (document->filePath() == interface()->filePath())
                                           perform();
                                   });
            return nullptr;
        }
    }
    if (m_postponedUpdateConnection) {
        QObject::disconnect(m_postponedUpdateConnection);
        m_postponedUpdateConnection = {};
    }
    CompletionContext context;
    if (interface()->reason() == ActivationCharacter) {
        context.triggerKind(CompletionTriggerKind::TriggerCharacter);
        const QChar triggerCharacter = interface()->characterAt(interface()->position() - 1);
        if (!triggerCharacter.isNull())
            context.triggerCharacter(QString(triggerCharacter));
    } else {
        context.triggerKind(CompletionTriggerKind::Invoked);
    }
    int line;
    int column;
    if (!Utils::Text::convertPosition(interface()->textDocument(), m_pos, &line, &column))
        return nullptr;
    --line; // line is 0 based in the protocol
    CompletionParams params;
    params.position(Position().line(line).character(column));
    params.context(context);
    params.textDocument(TextDocumentIdentifier().uri(m_client->uriFor(interface()->filePath())));
    QJsonObject paramsObject = toJson(params);
    if (const int limit = m_client->completionResultsLimit(); limit >= 0)
        paramsObject.insert("limit", limit);
    m_currentRequest = m_client->sendRawRequest(
        paramsObject, CompletionRequest::method, [this](const QJsonObject &response) {
            handleCompletionResult(result<CompletionRequest>(response));
        });
    m_client->addAssistProcessor(this);
    m_filePath = interface()->filePath();
    qCDebug(LOGLSPCOMPLETION) << QTime::currentTime()
                              << " : request completions at " << m_pos
                              << " by " << assistReasonString(interface()->reason());
    return nullptr;
}

bool LanguageClientCompletionAssistProcessor::running()
{
    return m_currentRequest.has_value() || m_postponedUpdateConnection;
}

void LanguageClientCompletionAssistProcessor::cancel()
{
    if (m_currentRequest.has_value()) {
        if (m_client) {
            m_client->cancelRequest(*m_currentRequest);
            m_client->removeAssistProcessor(this);
        }
        m_currentRequest.reset();
    } else if (m_postponedUpdateConnection) {
        QObject::disconnect(m_postponedUpdateConnection);
        m_postponedUpdateConnection = {};
    }
}

void LanguageClientCompletionAssistProcessor::handleCompletionResult(
    const Utils::Result<CompletionRequestResult> &result)
{
    // We must report back to the code assistant under all circumstances
    qCDebug(LOGLSPCOMPLETION) << QTime::currentTime() << " : got completions";
    m_currentRequest.reset();
    QTC_ASSERT(m_client, setAsyncProposalAvailable(nullptr); return);
    if (!result) {
        m_client->log(QtCriticalMsg, result.error());
        setAsyncProposalAvailable(nullptr);
        m_client->removeAssistProcessor(this);
        return;
    }

    QList<CompletionItem> items;
    if (const auto list = std::get_if<CompletionList>(&*result))
        items = list->items();
    else if (const auto l = std::get_if<QList<CompletionItem>>(&*result))
        items = *l;
    auto proposalItems = generateCompletionItems(items);
    if (!m_snippetsGroup.isEmpty()) {
        proposalItems << TextEditor::SnippetAssistCollector(m_snippetsGroup,
                                                            QIcon(
                                                                ":/texteditor/images/snippet.png"))
                             .collect();
    }
    auto model = new LanguageClientCompletionModel();
    model->loadContent(proposalItems);
    LanguageClientCompletionProposal *proposal = new LanguageClientCompletionProposal(m_provider,
                                                                                      m_basePos,
                                                                                      model);
    proposal->m_document = document();
    proposal->m_pos = m_pos;
    setAsyncProposalAvailable(proposal);
    m_client->removeAssistProcessor(this);
    qCDebug(LOGLSPCOMPLETION) << QTime::currentTime() << " : "
                              << items.count() << " completions handled";
}

LanguageClientCompletionAssistProvider::LanguageClientCompletionAssistProvider(Client *client)
    : CompletionAssistProvider(client)
    , m_client(client)
{ }

IAssistProcessor *LanguageClientCompletionAssistProvider::createProcessor(
    const AssistInterface *) const
{
    return new LanguageClientCompletionAssistProcessor(m_client, this, m_snippetsGroup);
}

int LanguageClientCompletionAssistProvider::activationCharSequenceLength() const
{
    return m_activationCharSequenceLength;
}

bool LanguageClientCompletionAssistProvider::isActivationCharSequence(const QString &sequence) const
{
    return Utils::anyOf(m_triggerChars, [sequence](const QString &trigger) {
        return trigger.endsWith(sequence);
    });
}

void LanguageClientCompletionAssistProvider::setTriggerCharacters(
    const std::optional<QStringList> triggerChars)
{
    m_activationCharSequenceLength = 0;
    m_triggerChars = triggerChars.value_or(QStringList());
    for (const QString &trigger : std::as_const(m_triggerChars)) {
        if (trigger.size() > m_activationCharSequenceLength)
            m_activationCharSequenceLength = trigger.size();
    }
}

} // namespace LanguageClient

#ifdef WITH_TESTS

#include "languageclientinterface.h"
#include "languageclientmanager.h"

#include <coreplugin/coreconstants.h>
#include <coreplugin/editormanager/editormanager.h>
#include <texteditor/codeassist/assistproposalitem.h>
#include <texteditor/codeassist/completionassistprovider.h>
#include <texteditor/codeassist/iassistprocessor.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTest>

namespace LanguageClient {

static QJsonObject textEditJson(int startLine, int startCharacter, int endLine,
                                int endCharacter, const QString &newText)
{
    const QJsonObject start{{"line", startLine}, {"character", startCharacter}};
    const QJsonObject end{{"line", endLine}, {"character", endCharacter}};
    return {{"range", QJsonObject{{"start", start}, {"end", end}}}, {"newText", newText}};
}

static QJsonObject textEditJson(int line, int character, const QString &newText)
{
    return textEditJson(line, character, line, character, newText);
}

class FakeLanguageServer final : public BaseClientInterface
{
public:
    FakeLanguageServer(bool resolveProvider,
                       const QJsonArray &resolvedEdits,
                       const std::optional<QJsonObject> &dynamicCompletionOptions = {})
        : m_resolveProvider(resolveProvider)
        , m_resolvedEdits(resolvedEdits)
        , m_dynamicCompletionOptions(dynamicCompletionOptions)
    {}

    Utils::FilePath serverDeviceTemplate() const final { return {}; }

    QStringList requestedMethods;
    QJsonObject resolveParams;

protected:
    void sendData(const QByteArray &data) final
    {
        m_buffer.append(data);
        while (true) {
            const int headerEnd = m_buffer.indexOf("\r\n\r\n");
            if (headerEnd < 0)
                return;
            int length = -1;
            for (const QByteArray &line : m_buffer.left(headerEnd).split('\n')) {
                const QByteArray header = line.trimmed().toLower();
                if (header.startsWith("content-length:"))
                    length = header.mid(15).trimmed().toInt();
            }
            QTC_ASSERT(length >= 0, m_buffer.clear(); return);
            if (m_buffer.size() < headerEnd + 4 + length)
                return;
            const QByteArray content = m_buffer.mid(headerEnd + 4, length);
            m_buffer.remove(0, headerEnd + 4 + length);
            handleMessage(QJsonDocument::fromJson(content).object());
        }
    }

private:
    void handleMessage(const QJsonObject &message)
    {
        const QString method = message.value("method").toString();
        if (!message.contains("id")) {
            if (method == "exit")
                QMetaObject::invokeMethod(this, [this] { emit finished(); }, Qt::QueuedConnection);
            else if (method == "initialized" && m_dynamicCompletionOptions)
                registerCompletion();
            return;
        }
        if (!message.contains("method"))
            return; // The answer to a request of the server.
        requestedMethods << method;
        QJsonValue result;
        if (method == "initialize") {
            QJsonObject completionProvider;
            if (m_resolveProvider)
                completionProvider.insert("resolveProvider", true);
            result = QJsonObject{
                {"capabilities", QJsonObject{{"completionProvider", completionProvider}}}};
        } else if (method == "completionItem/resolve") {
            resolveParams = message.value("params").toObject();
            QJsonObject item = resolveParams;
            item.insert("additionalTextEdits", m_resolvedEdits);
            result = item;
        }
        const QJsonObject response{{"jsonrpc", "2.0"}, {"id", message.value("id")}, {"result", result}};
        // Answer asynchronously, like a server process does.
        QMetaObject::invokeMethod(
            this, [this, response] { emit messageReceived(response); }, Qt::QueuedConnection);
    }

    void registerCompletion()
    {
        const QJsonObject registration{{"id", "completion"},
                                       {"method", "textDocument/completion"},
                                       {"registerOptions", *m_dynamicCompletionOptions}};
        const QJsonObject request{{"jsonrpc", "2.0"},
                                  {"id", "register"},
                                  {"method", "client/registerCapability"},
                                  {"params", QJsonObject{{"registrations", QJsonArray{registration}}}}};
        QMetaObject::invokeMethod(
            this, [this, request] { emit messageReceived(request); }, Qt::QueuedConnection);
    }

    const bool m_resolveProvider;
    const QJsonArray m_resolvedEdits;
    const std::optional<QJsonObject> m_dynamicCompletionOptions;
    QByteArray m_buffer;
};

class CompletionResolveTest final : public QObject
{
    Q_OBJECT

private slots:
    void testResolveAdditionalTextEdits_data();
    void testResolveAdditionalTextEdits();
    void testNoResolve_data();
    void testNoResolve();
    void testUndoBeforeAnswer_data();
    void testUndoBeforeAnswer();
    void testUndoSnippet();
    void testEditOutsideSnippet();
    void testPerfectMatch_data();
    void testPerfectMatch();
    void testUnchangedTextKeepsUndoSteps();
    void testDynamicRegistration_data();
    void testDynamicRegistration();
    void testProposalAfterResolvedEdits_data();
    void testProposalAfterResolvedEdits();
};

static const QString documentText("fn main() {\n\n}\n");

static CompletionItem displayItem(const QJsonArray &additionalTextEdits = {},
                                  const QString &newText = "fmt::Display",
                                  bool isSnippet = false)
{
    QJsonObject json{{"label", "Display"},
                     {"textEdit", textEditJson(1, 0, newText)},
                     {"data", QJsonObject{{"id", 42}}}};
    if (isSnippet)
        json.insert("insertTextFormat", 2);
    if (!additionalTextEdits.isEmpty())
        json.insert("additionalTextEdits", additionalTextEdits);
    const Utils::Result<CompletionItem> item = fromJson<CompletionItem>(json);
    QTC_ASSERT(item, return {});
    return *item;
}

void CompletionResolveTest::testResolveAdditionalTextEdits_data()
{
    QTest::addColumn<QJsonArray>("resolvedEdits");
    QTest::addColumn<QString>("newText");
    QTest::addColumn<bool>("isSnippet");
    QTest::addColumn<QString>("typedBefore");
    QTest::addColumn<QString>("typedAfter");
    QTest::addColumn<QString>("expected");

    // One edit before and one after the completed text, in the coordinates of the
    // document before the completion was applied.
    const QJsonArray importAndEnd{textEditJson(0, 0, "use std::fmt;\n"),
                                  textEditJson(3, 0, "// end\n")};

    QTest::newRow("resolved at once")
        << importAndEnd << QString("fmt::Display") << false << QString() << QString()
        << QString("use std::fmt;\nfn main() {\nfmt::Display\n}\n// end\n");
    QTest::newRow("typed before the answer")
        << importAndEnd << QString("fmt::Display") << false << QString("X") << QString()
        << QString("use std::fmt;\nfn main() {\nfmt::DisplayX\n}\n// end\n");
    QTest::newRow("snippet")
        << importAndEnd << QString("fmt::${1:Display}::${2:fmt}$0") << true << QString()
        << QString("Debug\tWrite")
        << QString("use std::fmt;\nfn main() {\nfmt::Debug::Write\n}\n// end\n");
    QTest::newRow("inserts at the same position")
        << QJsonArray{textEditJson(0, 0, "use std::fmt;\n"), textEditJson(0, 0, "use std::io;\n")}
        << QString("fmt::Display") << false << QString() << QString()
        << QString("use std::fmt;\nuse std::io;\nfn main() {\nfmt::Display\n}\n");
    QTest::newRow("character beyond the line")
        << QJsonArray{textEditJson(0, 0, "use std::fmt;\n"), textEditJson(2, INT_MAX, " // end")}
        << QString("fmt::Display") << false << QString() << QString()
        << QString("use std::fmt;\nfn main() {\nfmt::Display\n} // end\n");
    QTest::newRow("replacement ending where the item was inserted")
        << QJsonArray{textEditJson(0, 0, "use std::fmt;\n"), textEditJson(0, 10, 1, 0, "{ // body\n")}
        << QString("fmt::Display") << false << QString() << QString()
        << QString("use std::fmt;\nfn main() { // body\nfmt::Display\n}\n");
    QTest::newRow("replacement around where the item was inserted")
        << QJsonArray{textEditJson(0, 0, "use std::fmt;\n"), textEditJson(0, 10, 2, 0, "{ // body\n")}
        << QString("fmt::Display") << false << QString() << QString()
        << QString("use std::fmt;\nfn main() {\nfmt::Display\n}\n");
}

void CompletionResolveTest::testResolveAdditionalTextEdits()
{
    QFETCH(QJsonArray, resolvedEdits);
    QFETCH(QString, newText);
    QFETCH(bool, isSnippet);
    QFETCH(QString, typedBefore);
    QFETCH(QString, typedAfter);
    QFETCH(QString, expected);

    auto server = new FakeLanguageServer(true, resolvedEdits);
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    QString title("resolve.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] {
        Core::EditorManager::closeEditors({editor}, false);
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    client->start();
    QTRY_COMPARE(client->state(), Client::Initialized);

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem({}, newText, isSnippet), client).apply(editorWidget, 12);
    QTest::keyClicks(editorWidget, typedBefore);

    QTRY_VERIFY(editorWidget->textDocument()->plainText().startsWith("use "));
    // Snippet mode survives the resolved edits: Tab still moves to the next placeholder.
    QTest::keyClicks(editorWidget, typedAfter);
    QCOMPARE(editorWidget->textDocument()->plainText(), expected);
    QCOMPARE(server->requestedMethods.count("completionItem/resolve"), 1);
    QCOMPARE(server->resolveParams.value("data").toObject().value("id").toInt(), 42);

    if (typedBefore.isEmpty() && typedAfter.isEmpty()) {
        // The resolved edits belong to the undo step of the completion.
        editorWidget->undo();
        QCOMPARE(editorWidget->textDocument()->plainText(), documentText);
    }

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

void CompletionResolveTest::testNoResolve_data()
{
    QTest::addColumn<bool>("resolveProvider");
    QTest::addColumn<QJsonArray>("additionalTextEdits");
    QTest::addColumn<QString>("expected");

    QTest::newRow("server does not resolve")
        << false << QJsonArray() << QString("fn main() {\nfmt::Display\n}\n");
    QTest::newRow("item has edits")
        << true << QJsonArray{textEditJson(0, 0, "use std::fmt;\n")}
        << QString("use std::fmt;\nfn main() {\nfmt::Display\n}\n");
}

void CompletionResolveTest::testNoResolve()
{
    QFETCH(bool, resolveProvider);
    QFETCH(QJsonArray, additionalTextEdits);
    QFETCH(QString, expected);

    auto server = new FakeLanguageServer(resolveProvider, {textEditJson(3, 0, "// end\n")});
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    QString title("resolve.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] {
        Core::EditorManager::closeEditors({editor}, false);
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    client->start();
    QTRY_COMPARE(client->state(), Client::Initialized);

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem(additionalTextEdits), client).apply(editorWidget, 12);

    // The server handles messages in order: once this is answered, a resolve request
    // sent by apply() would have been received, and its edits applied.
    bool answered = false;
    client->sendRawRequest({}, "test/probe", [&answered](const QJsonObject &) { answered = true; });
    QTRY_VERIFY(answered);
    QVERIFY(server->requestedMethods.contains("test/probe"));
    QVERIFY(!server->requestedMethods.contains("completionItem/resolve"));
    QCOMPARE(editorWidget->textDocument()->plainText(), expected);

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

void CompletionResolveTest::testUndoBeforeAnswer_data()
{
    QTest::addColumn<QString>("typedAfterUndo");
    QTest::addColumn<QString>("expected");

    QTest::newRow("undone") << QString() << documentText;
    QTest::newRow("typed after the undo")
        << QString("a\nb\nc\nd") << QString("fn main() {\na\nb\nc\nd\n}\n");
}

void CompletionResolveTest::testUndoBeforeAnswer()
{
    QFETCH(QString, typedAfterUndo);
    QFETCH(QString, expected);

    auto server = new FakeLanguageServer(true, {textEditJson(0, 0, "use std::fmt;\n")});
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    QString title("resolve.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] {
        Core::EditorManager::closeEditors({editor}, false);
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    client->start();
    QTRY_COMPARE(client->state(), Client::Initialized);

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem(), client).apply(editorWidget, 12);
    editorWidget->undo();
    for (const QString &line : typedAfterUndo.split('\n', Qt::SkipEmptyParts)) {
        if (editorWidget->textCursor().positionInBlock() > 0)
            QTest::keyClick(editorWidget, Qt::Key_Return);
        QTest::keyClicks(editorWidget, line);
    }

    // The server answers in order: once this is answered, the resolve answer was handled.
    bool answered = false;
    client->sendRawRequest({}, "test/probe", [&answered](const QJsonObject &) { answered = true; });
    QTRY_VERIFY(answered);
    QCOMPARE(server->requestedMethods.count("completionItem/resolve"), 1);
    QCOMPARE(editorWidget->textDocument()->plainText(), expected);
    if (typedAfterUndo.isEmpty())
        QVERIFY(editorWidget->document()->isRedoAvailable());

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

void CompletionResolveTest::testUndoSnippet()
{
    QString title("snippet.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] { Core::EditorManager::closeEditors({editor}, false); });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem({}, "fmt::${1:Display}::${2:fmt}$0", true))
        .apply(editorWidget, 12);
    QCOMPARE(editorWidget->textDocument()->plainText(), "fn main() {\nfmt::Display::fmt\n}\n");
    editorWidget->undo();
    QCOMPARE(editorWidget->textDocument()->plainText(), documentText);

    // Snippet mode ended with the undo: Tab indents instead of moving between placeholders.
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QVERIFY(editorWidget->textDocument()->plainText() != documentText);
}

void CompletionResolveTest::testEditOutsideSnippet()
{
    QString title("snippet.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] { Core::EditorManager::closeEditors({editor}, false); });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem({}, "fmt::${1:Display}::${2:fmt}$0", true))
        .apply(editorWidget, 12);
    editorWidget->setCursorPosition(0);
    editorWidget->insertPlainText("x");
    const QString edited = editorWidget->textDocument()->plainText();
    QCOMPARE(edited, "xfn main() {\nfmt::Display::fmt\n}\n");

    // Snippet mode ended with the edit outside: Tab stays on the first line.
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().blockNumber(), 0);
    QVERIFY(editorWidget->textDocument()->plainText() != edited);
}

void CompletionResolveTest::testPerfectMatch_data()
{
    QTest::addColumn<bool>("resolveProvider");
    QTest::addColumn<bool>("isPerfectMatch");

    QTest::newRow("server does not resolve") << false << true;
    QTest::newRow("server resolves") << true << true;
}

void CompletionResolveTest::testPerfectMatch()
{
    QFETCH(bool, resolveProvider);
    QFETCH(bool, isPerfectMatch);

    auto server = new FakeLanguageServer(resolveProvider, {});
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    const auto cleanup = qScopeGuard([&] {
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    client->start();
    QTRY_COMPARE(client->state(), Client::Initialized);

    // The document already contains the text of the item.
    QTextDocument document("fn main() {\nfmt::Display\n}\n");
    const QJsonObject edit = textEditJson(1, 0, 1, 12, "fmt::Display");
    const Utils::Result<CompletionItem> item = fromJson<CompletionItem>(
        QJsonObject{{"label", "Display"}, {"textEdit", edit}});
    QVERIFY(item);
    QCOMPARE(LanguageClientCompletionItem(*item, client).isPerfectMatch(24, &document),
             isPerfectMatch);

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

void CompletionResolveTest::testUnchangedTextKeepsUndoSteps()
{
    auto server = new FakeLanguageServer(true, {textEditJson(0, 0, "use std::fmt;\n")});
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    QString title("resolve.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] {
        Core::EditorManager::closeEditors({editor}, false);
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    client->start();
    QTRY_COMPARE(client->state(), Client::Initialized);

    QTextCursor cursor(editorWidget->document());
    cursor.setPosition(12);
    cursor.beginEditBlock();
    cursor.insertText("fmt::Display");
    cursor.endEditBlock();
    const QString typed = editorWidget->textDocument()->plainText();

    // Applying the item leaves the text as it is.
    const Utils::Result<CompletionItem> item = fromJson<CompletionItem>(
        QJsonObject{{"label", "Display"},
                    {"textEdit", textEditJson(1, 0, 1, 12, "fmt::Display")}});
    QVERIFY(item);
    LanguageClientCompletionItem(*item, client).apply(editorWidget, 24);
    QTRY_VERIFY(editorWidget->textDocument()->plainText().startsWith("use "));

    // The resolved edits do not join the step of the earlier edit.
    editorWidget->undo();
    QCOMPARE(editorWidget->textDocument()->plainText(), typed);

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

void CompletionResolveTest::testDynamicRegistration_data()
{
    QTest::addColumn<bool>("staticResolveProvider");
    QTest::addColumn<QJsonObject>("registerOptions");
    QTest::addColumn<int>("resolveRequests");

    QTest::newRow("registered with resolve")
        << false << QJsonObject{{"resolveProvider", true}} << 1;
    QTest::newRow("registered without resolve") << true << QJsonObject() << 0;
}

void CompletionResolveTest::testDynamicRegistration()
{
    QFETCH(bool, staticResolveProvider);
    QFETCH(QJsonObject, registerOptions);
    QFETCH(int, resolveRequests);

    auto server = new FakeLanguageServer(staticResolveProvider,
                                         {textEditJson(0, 0, "use std::fmt;\n")},
                                         registerOptions);
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    QString title("resolve.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] {
        Core::EditorManager::closeEditors({editor}, false);
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();

    client->start();
    QTRY_VERIFY(client->dynamicCapabilities()
                    .isRegistered(CompletionRequest::method)
                    .value_or(false));

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem(), client).apply(editorWidget, 12);

    // The server handles messages in order: once this is answered, a resolve request
    // sent by apply() would have been received.
    bool answered = false;
    client->sendRawRequest({}, "test/probe", [&answered](const QJsonObject &) { answered = true; });
    QTRY_VERIFY(answered);
    QCOMPARE(server->requestedMethods.count("completionItem/resolve"), resolveRequests);

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

class MemberProcessor final : public IAssistProcessor
{
    IAssistProposal *perform() final
    {
        QList<AssistProposalItemInterface *> items;
        for (const QString &text : {QString("fmt"), QString("to_string")}) {
            auto item = new AssistProposalItem;
            item->setText(text);
            items << item;
        }
        return new GenericProposal(interface()->position(), items);
    }
};

class MemberProvider final : public CompletionAssistProvider
{
public:
    int activationCharSequenceLength() const final { return 1; }
    bool isActivationCharSequence(const QString &sequence) const final { return sequence == "."; }

    IAssistProcessor *createProcessor(const AssistInterface *) const final
    {
        ++requests;
        return new MemberProcessor;
    }

    mutable int requests = 0;
};

void CompletionResolveTest::testProposalAfterResolvedEdits_data()
{
    QTest::addColumn<bool>("explicitlyInvoked");

    QTest::newRow("activation character") << false;
    QTest::newRow("explicitly invoked") << true;
}

void CompletionResolveTest::testProposalAfterResolvedEdits()
{
    QFETCH(bool, explicitlyInvoked);

    MemberProvider provider;
    auto server = new FakeLanguageServer(true, {textEditJson(0, 0, "use std::fmt;\n")});
    QPointer<Client> client = new Client(server);
    client->setName("Fake Server");
    QString title("resolve.txt");
    Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
        Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &title, documentText.toUtf8());
    const auto cleanup = qScopeGuard([&] {
        Core::EditorManager::closeEditors({editor}, false);
        if (client)
            LanguageClientManager::shutdownClient(client);
    });
    auto textEditor = qobject_cast<BaseTextEditor *>(editor);
    QVERIFY(textEditor);
    TextEditorWidget *editorWidget = textEditor->editorWidget();
    editorWidget->textDocument()->setCompletionAssistProvider(&provider);

    client->start();
    QTRY_COMPARE(client->state(), Client::Initialized);

    editorWidget->setCursorPosition(12);
    LanguageClientCompletionItem(displayItem(), client).apply(editorWidget, 12);
    if (explicitlyInvoked)
        editorWidget->invokeAssist(Completion);
    else
        QTest::keyClicks(editorWidget, ".");
    QCOMPARE(provider.requests, 1);
    QVERIFY(editorWidget->isAssistRunning());

    // The proposal is requested again after the resolved edits.
    QTRY_VERIFY(editorWidget->textDocument()->plainText().startsWith("use "));
    QCOMPARE(provider.requests, 2);
    QVERIFY(editorWidget->isAssistRunning());
    editorWidget->abortAssist();

    LanguageClientManager::shutdownClient(client);
    QTRY_VERIFY(!client);
}

QObject *createCompletionResolveTest()
{
    return new CompletionResolveTest;
}

} // namespace LanguageClient

#include "languageclientcompletionassist.moc"

#endif // WITH_TESTS
