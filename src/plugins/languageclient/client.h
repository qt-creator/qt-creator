// Copyright (C) 2018 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "languageclient_global.h"
#include "languageclientsymbolsupport.h"
#include "languageclientutils.h"
#include "semantichighlightsupport.h"

#include <languageserverprotocol/lspjsonrpc.h>

#include <texteditor/refactoringchanges.h>

namespace Core { class IDocument; }

namespace ProjectExplorer {
class BuildConfiguration;
class Project;
}

namespace TextEditor {
class IAssistProcessor;
class TextDocument;
class TextEditorWidget;
}

namespace Utils { namespace Text { class Range; } }

QT_BEGIN_NAMESPACE
class QWidget;
QT_END_NAMESPACE

namespace LanguageClient {
class BaseClientInterface;
class ClientPrivate;
class DiagnosticManager;
class DocumentSymbolCache;
class DynamicCapabilities;
class FunctionHintAssistProvider;
class HoverHandler;
class InterfaceController;
class LanguageClientCompletionAssistProvider;
class LanguageClientOutlineItem;
class LanguageClientQuickFixProvider;
class LanguageFilter;
class ProgressManager;

class LANGUAGECLIENT_EXPORT Client : public QObject
{
    Q_OBJECT
    Q_DISABLE_COPY_MOVE(Client)

public:
    explicit Client(BaseClientInterface *clientInterface, const Utils::Id &id = {}); // takes ownership
     ~Client() override;

    // basic properties
    Utils::Id id() const;
    void setName(const QString &name);
    QString name() const;

    enum class SendDocUpdates { Send, Ignore };

    /*
     * Sending with the generated protocol types. The message type  M is one
     * of the traits in languageserverprotocol/lspmessages.h, which names the
     * method as well as the parameter and result types.
     */
    template<typename M>
    LanguageServerProtocol::MessageId sendRequest(
        const typename M::Params &params,
        const std::function<void(const Utils::Result<typename M::Result> &)> &callback,
        SendDocUpdates sendUpdates = SendDocUpdates::Send,
        Schedule semanticTokensSchedule = Schedule::Delayed)
    {
        static_assert(M::isRequest, "this message is a notification");
        const LanguageServerProtocol::MessageId id = nextMessageId();
        sendJsonRpcMessage(
            LanguageServerProtocol::requestObject<M>(id, params),
            [callback](const QJsonObject &response) {
                callback(LanguageServerProtocol::result<M>(response));
            },
            sendUpdates,
            semanticTokensSchedule);
        return id;
    }

    template<typename M>
    void sendNotification(const typename M::Params &params,
                          SendDocUpdates sendUpdates = SendDocUpdates::Send,
                          Schedule semanticTokensSchedule = Schedule::Delayed)
    {
        static_assert(!M::isRequest, "this message is a request");
        sendJsonRpcMessage(
            LanguageServerProtocol::notificationObject<M>(params),
            {},
            sendUpdates,
            semanticTokensSchedule);
    }

    void cancelRequest(const LanguageServerProtocol::MessageId &id);

    /*
     * Sending a message the generated types cannot describe: a server
     * extension, or a message a script assembled at runtime.
     */
    LanguageServerProtocol::MessageId sendRawRequest(
        const QJsonObject &params,
        const QString &method,
        const std::function<void(const QJsonObject &)> &callback,
        SendDocUpdates sendUpdates = SendDocUpdates::Send,
        Schedule semanticTokensSchedule = Schedule::Delayed);
    void sendRawMessage(const QJsonObject &message,
                        SendDocUpdates sendUpdates = SendDocUpdates::Send,
                        Schedule semanticTokensSchedule = Schedule::Delayed);

    // server state handling
    void start();
    void setInitializationOptions(const QJsonObject& initializationOptions);
    void initialize();
    bool reset();
    void shutdown();
    enum State {
        Uninitialized,
        InitializeRequested,
        FailedToInitialize,
        Initialized,
        ShutdownRequested,
        FailedToShutdown,
        Shutdown,
        Error
    };
    State state() const;
    QString stateString() const;
    bool reachable() const;
    void resetRestartCounter();

    void setClientInfo(const LanguageServerProtocol::ClientInfo &clientInfo);
    // capabilities
    static LanguageServerProtocol::ClientCapabilities defaultClientCapabilities();
    void setClientCapabilities(const LanguageServerProtocol::ClientCapabilities &caps);
    /// Capabilities the generated types do not describe, merged into the ones
    /// above when initializing. This is how a server extension is announced.
    void setExtraClientCapabilities(const QJsonObject &caps);
    const LanguageServerProtocol::ServerCapabilities &capabilities() const;
    QString serverName() const;
    QString serverVersion() const;
    const DynamicCapabilities &dynamicCapabilities() const;
    DynamicCapabilities &dynamicCapabilities();
    void registerCapabilities(const QList<LanguageServerProtocol::Registration> &registrations);
    void unregisterCapabilities(const QList<LanguageServerProtocol::Unregistration> &unregistrations);

    void setLocatorsEnabled(bool enabled);
    bool locatorsEnabled() const;
    void setAutoRequestCodeActions(bool enabled);

    // document synchronization
    void setSupportedLanguage(const LanguageFilter &filter);
    void setActivateDocumentAutomatically(bool enabled);
    virtual bool isSupportedDocument(const TextEditor::TextDocument *document) const;
    bool isSupportedFile(const Utils::FilePath &filePath, const QString &mimeType) const;
    bool isSupportedUri(const QString &uri) const;
    virtual void openDocument(TextEditor::TextDocument *document);
    void closeDocument(TextEditor::TextDocument *document,
                       const std::optional<Utils::FilePath> &overwriteFilePath = {});
    bool activatable() const;
    void setActivatable(bool active);
    virtual void activateDocument(TextEditor::TextDocument *document);
    void activateEditor(Core::IEditor *editor);
    virtual void deactivateDocument(TextEditor::TextDocument *document);
    void deactivateEditor(Core::IEditor *editor);

    bool documentOpen(const TextEditor::TextDocument *document) const;
    TextEditor::TextDocument *documentForFilePath(const Utils::FilePath &file) const;
    void setShadowDocument(const Utils::FilePath &filePath, const QString &contents);
    void removeShadowDocument(const Utils::FilePath &filePath);
    void documentContentsSaved(TextEditor::TextDocument *document);
    void documentWillSave(Core::IDocument *document);
    void documentContentsChanged(TextEditor::TextDocument *document,
                                 int position,
                                 int charsRemoved,
                                 int charsAdded);
    void cursorPositionChanged(TextEditor::TextEditorWidget *widget);
    bool documentUpdatePostponed(const Utils::FilePath &fileName) const;
    int documentVersion(const Utils::FilePath &filePath) const;
    int documentVersion(const QString &uri) const;
    void setDocumentChangeUpdateThreshold(int msecs);

    // workspace control
    virtual void setCurrentBuildConfiguration(ProjectExplorer::BuildConfiguration *bc);
    ProjectExplorer::BuildConfiguration *buildConfiguration() const;
    ProjectExplorer::Project *project() const;
    virtual void buildConfigurationOpened(ProjectExplorer::BuildConfiguration *bc);
    virtual void buildConfigurationClosed(ProjectExplorer::BuildConfiguration *bc);
    virtual bool canOpenProject(ProjectExplorer::Project *project);
    // Virtual so that a client with a part of the configuration of its own
    // can put it back into whatever it is handed: the workspace
    // configuration is the user's to set, and setting it replaces.
    virtual void updateConfiguration(const QJsonValue &configuration);

    // commands
    void requestCodeActions(const QString &uri, const LanguageServerProtocol::Diagnostic &diagnostic);
    void requestCodeActions(
        const QString &uri, const QList<LanguageServerProtocol::Diagnostic> &diagnostics);
    void requestCodeActions(const LanguageServerProtocol::CodeActionParams &params);
    void handleCodeActionResult(
        const Utils::Result<LanguageServerProtocol::CodeActionRequestResult> &result,
        const QString &uri);
    virtual void executeCommand(const LanguageServerProtocol::Command &command);

    // language support
    void addAssistProcessor(TextEditor::IAssistProcessor *processor);
    void removeAssistProcessor(TextEditor::IAssistProcessor *processor);
    SymbolSupport &symbolSupport();
    // In contrast to the findLinkAt of symbol support this find link makes sure that there is only
    // one request running at a time and cancels the running request if the document changes, cursor
    // moves or another link is requested
    void findLinkAt(TextEditor::TextDocument *document,
                    const QTextCursor &cursor,
                    Utils::LinkHandler callback,
                    const bool resolveTarget,
                    LinkTarget target);
    DocumentSymbolCache *documentSymbolCache();
    HoverHandler *hoverHandler();
    SemanticTokenSupport *semanticTokenSupport();
    QList<LanguageServerProtocol::Diagnostic> diagnostics(const Utils::FilePath &filePath) const;
    Utils::FilePaths filesWithDiagnostics() const;
    QList<LanguageServerProtocol::Diagnostic> diagnosticsAt(
        const Utils::FilePath &filePath, const QTextCursor &cursor) const;
    bool hasDiagnostic(
        const Utils::FilePath &filePath, const LanguageServerProtocol::Diagnostic &diag) const;
    bool hasDiagnostics(const TextEditor::TextDocument *document) const;
    void hideDiagnostics(const Utils::FilePath &documentPath);
    void setSemanticTokensHandler(const SemanticTokensHandler &handler);
    void setSnippetsGroup(const QString &group);
    void setCompletionAssistProvider(LanguageClientCompletionAssistProvider *provider);
    void setFunctionHintAssistProvider(FunctionHintAssistProvider *provider);
    void setQuickFixAssistProvider(LanguageClientQuickFixProvider *provider);
    virtual bool supportsDocumentSymbols(const TextEditor::TextDocument *doc) const;
    virtual bool fileBelongsToProject(const Utils::FilePath &filePath) const;
    virtual LanguageClientOutlineItem *createOutlineItem(
        const LanguageServerProtocol::DocumentSymbol &symbol);

    /// The URI the server uses for  path, and the path a server URI denotes.
    QString uriFor(const Utils::FilePath &path) const;
    Utils::FilePath filePathFor(const QString &uri) const;
    Utils::OsType osType() const;

    // custom methods
    using CustomMethodHandler = std::function<bool(const QJsonObject &message)>;
    void registerCustomMethod(const QString &method, const CustomMethodHandler &handler);

    // logging
    enum class LogTarget { Console, Ui };
    void setLogTarget(LogTarget target);
    void log(QtMsgType msgType, const QString &message) const;

    // Caller takes ownership.
    using CustomInspectorTab = std::pair<QWidget *, QString>;
    using CustomInspectorTabs = QList<CustomInspectorTab>;
    virtual const CustomInspectorTabs createCustomInspectorTabs() { return {}; }

    // Caller takes ownership
    virtual TextEditor::RefactoringFilePtr createRefactoringFile(const Utils::FilePath &filePath) const;

    void setCompletionResultsLimit(int limit);
    int completionResultsLimit() const;

    void foldOrUnfoldCommentBlocks(TextEditor::TextEditorWidget *widget, bool fold);
    void foldOrUnfoldInactiveRegions(TextEditor::TextEditorWidget *widget, bool fold);

signals:
    void initialized(const LanguageServerProtocol::ServerCapabilities &capabilities);
    void capabilitiesChanged(const DynamicCapabilities &capabilities);
    void documentUpdated(TextEditor::TextDocument *document);
    void diagnosticsChanged(const Utils::FilePath &filePath);
    void workDone(const LanguageServerProtocol::ProgressToken &token);
    void shadowDocumentSwitched(const Utils::FilePath &filePath);
    void stateChanged(State state);
    void finished();

protected:
    LanguageServerProtocol::MessageId nextMessageId() const;
    void sendJsonRpcMessage(const QJsonObject &message,
                            const std::function<void(const QJsonObject &)> &responseCallback,
                            SendDocUpdates sendUpdates,
                            Schedule semanticTokensSchedule);

    void setError(const QString &message);
    ProgressManager *progressManager();
    void handleMessage(const QJsonObject &message);
    /// \a raw is the notification's parameter object, which carries the
    /// server extensions the generated type drops.
    virtual void handleDiagnostics(
        const LanguageServerProtocol::PublishDiagnosticsParams &params, const QJsonObject &raw);
    virtual DiagnosticManager *createDiagnosticManager();
    virtual void startImpl();

private:
    friend class ClientPrivate;
    ClientPrivate *d = nullptr;

    virtual void handleDocumentClosed(TextEditor::TextDocument *) {}
    virtual void handleDocumentOpened(TextEditor::TextDocument *) {}
    virtual QTextCursor adjustedCursorForHighlighting(const QTextCursor &cursor,
                                                      TextEditor::TextDocument *doc);
    virtual bool referencesShadowFile(const TextEditor::TextDocument *doc,
                                      const Utils::FilePath &candidate);
    virtual QList<Utils::Text::Range> additionalDocumentHighlights(
        TextEditor::TextEditorWidget *, const QTextCursor &) { return {}; }
    virtual bool shouldSendDidSave(const TextEditor::TextDocument *) const { return true; }
};

} // namespace LanguageClient
