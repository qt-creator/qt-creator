# VSIX extension infrastructure (prototype)

This plugin runs VSIX extensions inside Qt Creator.

Visual Studio Code is a trademark of Microsoft Corporation; this plugin is not
affiliated with, sponsored by or endorsed by Microsoft. It refers to VS Code
below only to say which extensions it is compatible with. In the user
interface the extensions are named after their package format, VSIX, since
that is what they are rather than whose they are.

## Using it

1. Enable the (experimental) Alien plugin and restart.
2. In *Preferences > VSIX Extensions*, tick **Enable VSIX extension
   support** and confirm the **Node.js path** (auto-detected from `PATH`).
3. Install extensions with **Install Extension (.vsix)...**, which
   unpacks a `.vsix` into the **Extensions directory** - by default Qt
   Creator's own `alien/extensions` under the user resource path. The setting
   can be pointed at another folder of extensions, bearing in mind that some
   are licensed for use with one editor only.
4. Extensions with a JavaScript entry point are activated in the Node host
   (dependencies first). Progress and errors appear in the General Messages
   pane; **Rescan VSIX Extensions** re-reads the directory.

Per-extension settings use the values an extension declares in its
`contributes.configuration` defaults; override them in a `settings.json` file
in the extensions directory (dotted keys, as extensions expect), e.g.:

    { "qt-qml.qmlls.customExePath": "/path/to/qmlls" }

## What a VSIX extension is

An extension is a directory with a `package.json` manifest plus, usually, a
JavaScript `main` entry point. The manifest declares *contribution points*
(languages, grammars, commands, debuggers, configuration, ...) and
*activation events*. When an activation event fires, VS Code loads `main`
into a Node.js *extension host* process and calls its `activate()` function.
The extension code talks to the editor through the `vscode` module API.

Extensions fall into four classes of increasing difficulty:

- **A. Declarative** - themes, snippets, TextMate grammars, language configs,
  keybindings. Only the manifest matters; no JS runs.
- **B. Server-backed** - most language and debug extensions. The JS is a thin
  launcher; the real work is an LSP/DAP server spoken over stdio. Qt Creator
  already has full LSP (`LanguageClient`) and DAP (`debugger/dap*`) clients.
- **C. API-driven** - commands, tree views, status bar items, quick pick,
  decorations, code actions implemented in JS against the `vscode` API. Needs
  a Node extension host plus a C++ implementation of the `vscode` API surface,
  bridged over JSON-RPC.
- **D. Webview** - custom HTML/JS panels. Class C plus an HTML/JS renderer
  (QWebEngine).

## Target architecture (Theia-style)

The proven way to run VS Code extensions unmodified (Eclipse Theia, Gitpod,
code-server) is an *extension host*: a Node process that loads the extension
and provides the `vscode` module as a set of JSON-RPC stubs. Each `vscode`
call is reflected to the "main side" (here: Qt Creator C++), which maps it
onto `EditorManager`, `IDocument`, `ActionManager`, etc. Qt Creator already
owns most of the transport plumbing this needs:

- `languageserverprotocol` lib: generic JSON-RPC (`JsonRpcMessage`),
  `StdIOClientInterface`, request/response/notification machinery.
- `LanguageClient` + `debugger/dap*`: ready consumers for class B.
- `acp`/`acpclient`: a second JSON-RPC-over-stdio subsystem (transport,
  permission handler, filesystem handler, inspector) - a structural template
  for the host bridge.
- `extensionmanager`: marketplace-style browse/install UI, a natural home for
  a `.vsix` installer and an Open VSX browser.
- `lua`: precedent for a non-C++ extension runtime embedded in Creator.

## Known gaps

- No bundled Node runtime (only a configurable path today, as in `copilot`).
- The `vscode` API is implemented as far as the extensions tried so far use
  it, not completely. A member the host lacks is reported as
  `api/unimplemented`, naming the member and the calling extension, and shows
  up in General Messages.
- Highlighting is KSyntaxHighlighting (Kate XML), *not* TextMate; extension
  grammars need a TextMate engine or conversion. Themes, icon themes and
  snippets are not read either. Languages, language configurations, commands,
  menus, keybindings, configuration and debuggers are.
- No browse-and-install UI: extensions come from `.vsix` files only.
- Licensing: no registry is contacted today. A `.vsix` is a file the user
  already has, installing one only unpacks it, and the plugin has no network
  code at all - so no registry's terms bind Qt Creator here, and the download
  is the user's own act. Should browse-and-install arrive it should target
  **Open VSX**, not the Microsoft marketplace, whose terms limit that service
  to Visual Studio family products. Open VSX's own terms
  (`open-vsx.org/terms-of-use`, dated February 11, 2021) put no restriction on
  which client may download from it, and four of their clauses would then
  shape the UI:
  - Accessing the site *is* accepting those terms, and "you" covers whoever
    authorised the access - so a download belongs behind something the user
    asked for, with the terms in reach, not behind a background fetch.
  - Extensions stay under their own publishers' licenses, "including
    proprietary licenses", and complying with them is the user's
    responsibility. The registry launders nothing.
  - No rights to publisher logos or trademarks come with the content, which a
    UI showing extension icons would otherwise be relying on.
  - Content and its availability are "as is", may be removed or changed
    without notice, liability is capped at five euros, and the Foundation
    reserves the right to block an address - so cache, do not poll hard, and
    do not make a feature depend on the registry being up.

## Phasing

- **Phase 0 (done):** manifest model + registry that scans an
  extensions directory, and a `LanguageClient` subclass that can surface an
  extension's LSP server into Creator. Proves the manifest -> LSP path.
- **Phase 1 (done, except Open VSX):** Node extension host + core `vscode` API
  (`commands`, `window`, `workspace`, `languages`) over JSON-RPC. Also `.vsix`
  install + Open VSX.
- **Phase 2 (done):** webviews via QWebEngine.
- **Phase 3 (open):** TextMate grammar engine, settings/marketplace lifecycle.

## Guinea pig: qt-labs/vscodeext (Qt extension for VS Code)

The chosen target is the Qt extension monorepo `qt-labs/vscodeext` (PR #535
adds a "Qt Bridge for C#" extension; the `qt-qml` extension is the most
relevant piece). It exercises every class:

- **B (LSP):** `qt-qml` runs `qmlls`. But the server command (qmlls path +
  args) is computed in the extension's TypeScript `activate()` and handed to
  `vscode-languageclient`; it is not a declared standalone server. So even
  this "easy" path ultimately needs the host to observe the `ServerOptions`.
  The Phase 0 stopgap (`assumeMainIsStdioServer`) does *not* cover it.
- **C (commands/wizards):** "Qt: ..." commands, project/kit discovery,
  templates - pure `vscode` API, needs the host.
- **D (webview):** the QML live preview panel.

The guinea pig now runs end to end with the extensions unmodified: qt-cpp
finds Qt and generates a kit, cmake-tools configures and builds with it,
qt-qml starts qmlls (completion, hover, navigation, diagnostics) and the QML
preview runs against the started application.

## What is real in this prototype

- `VscodeManifest` parses a real `package.json` (identity, `main`,
  `activationEvents`, `extensionDependencies` and the contributions listed
  under Known gaps).
- `ExtensionRegistry` discovers installed extensions under the configured
  directory (default `alien/extensions` under the user resource path), each in
  its own subfolder with a `package.json`.
- `AlienClient` reuses `LanguageClient::Client` to run a resolved
  stdio server and wire it to matching documents.
- `ExtensionHost` + `host/host.js` are the Node extension host: a shared Node
  process loads the extensions, dependencies first, `require('vscode')`
  resolves to the host's implementation, and `activate()` runs. Calls reflect
  back over newline-delimited JSON-RPC (`HostConnection`) onto Qt Creator.
- Qt Creator side: the *VSIX Extensions* settings page and pane, a terminal
  pane, a sidebar tree view per contributed view, an outline, locator filters
  for extension commands, symbols and tasks, debug adapters run through
  Creator's DAP engine, and MCP tools to list webviews, run extension commands
  and evaluate JavaScript in a webview.
- Bundled test extensions under `host/` plus the plugin tests exercise the
  round trips, and `tests/manual/alien/activate_corpus.py` activates every
  extension in a directory and collects what is reported missing.

## vscode API coverage (host)

The namespaces `commands`, `window`, `workspace`, `languages`, `debug`,
`tasks`, `env`, `extensions`, `scm`, `tests`, `comments`, `authentication`
and `lm` exist, along with the types extensions construct. The paragraphs
below describe how the main areas are bridged.

The first slice was `commands.registerCommand`, `commands.executeCommand`,
`window.showInformationMessage/showWarningMessage/showErrorMessage`,
`window.createOutputChannel`, minimal `workspace.getConfiguration` and `Uri`,
and an `ExtensionContext` with `subscriptions`.

Document sync (Qt Creator -> host): `workspace.textDocuments`,
`workspace.onDidOpenTextDocument`/`onDidChangeTextDocument`/`onDidCloseText`
`Document`, `window.activeTextEditor` and `onDidChangeActiveTextEditor`. The
`ExtensionHost` mirrors Creator's open editors into the host's `vscode.workspace`
so an in-host extension (and the language client it runs) sees the documents,
tagged with a `languageId` derived from the activated extensions' contributed
languages. Full-text sync for now (each edit sends the whole document).

Diagnostics (host -> Qt Creator): `languages.createDiagnosticCollection` plus
the `Diagnostic`/`Range`/`Position`/`DiagnosticSeverity` types. When an in-host
extension sets diagnostics, the host sends `diagnostics/publish` and the
`ExtensionHost` renders them as `TextEditor::TextMark`s (colored by severity,
with the message as tooltip and line annotation) on the matching document.

Completion (Qt Creator -> host): `languages.registerCompletionItemProvider`
plus `CompletionItem`/`CompletionItemKind`/`SnippetString`/`MarkdownString`.
When a provider registers for a language, `ExtensionHost` attaches an
`AlienCompletionAssistProvider` to matching documents. On a completion request
its async processor sends `completion/provide`; the host calls the in-host
providers whose documentSelector matches and returns the items, which become a
`GenericProposal` in Creator's completion popup.

Hover + go-to-definition (Qt Creator -> host): `languages.registerHoverProvider`
and `registerDefinitionProvider` plus the `Hover` type. When these register,
`ExtensionHost` attaches an `AlienHoverHandler` to matching editors and enables
Follow Symbol, wiring `TextEditorWidget::requestLinkAt`. Hovering sends
`hover/provide` (shown as a tooltip); following a symbol sends
`definition/provide` and jumps to the returned `Utils::Link`. An extension that
offers only `registerDeclarationProvider` feeds the same Follow Symbol: the
editor has one such action, so `declaration/provide` is asked when no definition
provider answers. Code actions, document symbols, formatting, references,
rename, signature help and semantic tokens are bridged the same way.

Interactive prompts (host -> Qt Creator): `window.showQuickPick` and
`window.showInputBox`. The host sends `window/showQuickPick`/`showInputBox`;
`ExtensionHost` keeps the UI-agnostic by emitting `quickPickRequested`/
`inputBoxRequested` with a request id, and the plugin answers with
`resolveQuickPick`/`resolveInputBox` after showing a dialog (tests answer the
signal directly). The host maps the chosen index back to the original item.

Status bar (host -> Qt Creator): `window.setStatusBarMessage` and
`window.createStatusBarItem` (with `StatusBarAlignment`). `ExtensionHost` emits
`statusBarMessageChanged`/`statusBarItemChanged`/`statusBarItemRemoved`; the
plugin renders `QLabel`s via `Core::StatusBarManager` (left slot for messages,
First/RightCorner for items by alignment).

Tree views (Qt Creator <-> host): `window.registerTreeDataProvider` /
`createTreeView` plus `TreeItem`, `TreeItemCollapsibleState` and `EventEmitter`.
On registration `ExtensionHost` creates an `AlienTreeViewFactory` (a sidebar
`Core::INavigationWidgetFactory`) whose `QTreeView` fetches children lazily via
`treeview/getChildren` as nodes are expanded; `onDidChangeTreeData` maps to
`treeview/refresh`. Elements stay in the host (opaque JS objects) and are
referenced by assigned ids.

Webviews (Qt Creator <-> host): `window.createWebviewPanel` plus the
`webview.html` setter, `postMessage` and `onDidReceiveMessage` bridge and
`ViewColumn`. To keep the core free of any HTML-engine dependency, rendering is
behind a `WebviewRenderer` interface: `ExtensionHost` routes `webview/create`/
`setHtml`/`postMessage`/`dispose` to whatever renderer is set (and emits signals
either way), and delivers `webview -> extension` messages via
`deliverWebviewMessage`. `AutoWebviewRenderer` picks the backend per panel. A
panel starts on `LiteHtmlWebviewRenderer`, which renders **static** HTML with
the in-tree `qlitehtml` widget (no JavaScript, no second process), and moves to
`WebEngineWebviewRenderer` in place when the extension enables scripts, so a
session with only static pages never starts a render process.

### Webview backends: litehtml and QtWebEngine

Most extensions with a webview run script in it, so QtWebEngine is required.
litehtml is there for the pages that only show something: for those a full
browser engine is a heavy price.

- **litehtml** (`LiteHtmlWebviewRenderer`) lays out HTML and CSS with the
  in-tree `qlitehtml` widget. It runs no JavaScript and starts no second
  process. It loads only local files that the page references (stylesheets,
  images, `@import`), nothing from the network or from custom schemes. There
  is no messaging between the page and the extension.
- **QtWebEngine** (`WebEngineWebviewRenderer`) is a full Chromium page. It
  runs the page's scripts, provides `acquireVsCodeApi()`, and carries
  `postMessage` in both directions: page to extension over a web channel,
  extension to page with `runJavaScript()`. It starts the QtWebEngine render
  process, with the memory and startup time that come with it.

Every panel starts on litehtml. It moves to QtWebEngine, keeping its HTML,
when the extension sets `enableScripts` in the panel options. The choice
follows what the extension declares, not what the markup contains. A page
with a `<script>` tag stays on litehtml as long as `enableScripts` is not
set, and QtWebEngine does not run scripts in such a page either. QtWebEngine
is started for the first panel that needs it, so a session that only shows
static pages never starts it.

The plugin is built only when Qt's WebEngineWidgets and WebChannel modules
are found. The litehtml backend is optional and is built when the
`qlitehtml` library is available (`ALIEN_WITH_LITEHTML`). Without it, every
panel opens in QtWebEngine.

## Running unmodified bundled extensions

The `qt-qml` guinea pig is esbuild-bundled, so it never `require()`s
vscode-languageclient at runtime and the interception below cannot catch it.
Rather than modify the extension, the host takes the Theia-style route: the
extension (and its inlined language client) runs in Node against the `vscode`
API above, which bridges editor state to Creator.

Remote-readiness: the host's runtime directory is created on the same device as
`node` (via `FilePath::tmpDir()`), and the transport is a device-transparent
`Utils::Process`. Launching the host on a remote device (like VS Code's remote
extension host, needed so the extension's raw `fs`/`child_process` see the
project's files) is then mostly a matter of passing a device `node` path.

## vscode-languageclient interception

Language extensions start their server through `vscode-languageclient` rather
than talking LSP themselves. The host intercepts `require('vscode-languageclient')`
(and `.../node`) with a shim `LanguageClient`. On `.start()` it resolves the
`ServerOptions` to a concrete command (the `Executable` and `NodeModule` shapes;
function-valued options are not supported yet) and the `clientOptions.document`
`Selector` to file patterns - mapping language ids through the activating
extension's contributed languages - and sends `languageclient/start` to Qt
Creator. The C++ side then runs the server with a real `LanguageClient::Client`
(`AlienClient`), so document sync, diagnostics, completion, etc. all go through
Creator's mature LSP stack instead of a second one in Node.

A bundled LSP test extension (`host/lsptestextension`) starts a minimal mock
server (`host/mockserver/server.js`) this way; a plugin test asserts the
resulting client reaches `reachable()` (i.e. completes `initialize`).

Caveat: interception fires only when the extension `require()`s
vscode-languageclient at runtime. Extensions bundled with esbuild/webpack
(including the `qt-qml` guinea pig) inline it, so this hook does not catch them.
Their inlined client runs in the host against the implemented `vscode` API
instead, as described above.
