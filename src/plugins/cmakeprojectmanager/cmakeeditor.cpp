// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cmakeeditor.h"
#include "cmaketoolmanager.h"

#include "cmakeautocompleter.h"
#include "cmakebuildsystem.h"
#include "cmakecodestyle.h"
#include "cmakefilecompletionassist.h"
#include "cmakeformatter.h"
#include "cmakeindenter.h"
#include "cmakeoutline.h"
#include "cmakeprojectconstants.h"
#include "cmakeprojectmanagertr.h"
#include "cmakequickfixes.h"
#include "cmakesemantichighlighter.h"
#include "cmakeusages.h"
#include "cmakeutils.h"

#include <cmakelang/cmakedoc.h>

#include <coreplugin/actionmanager/actioncontainer.h>
#include <coreplugin/actionmanager/actionmanager.h>

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/projecttree.h>
#include <projectexplorer/target.h>

#include <texteditor/basehoverhandler.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>
#include <texteditor/texteditorconstants.h>

#include <utils/mimeconstants.h>
#include <utils/mimeutils.h>
#include <utils/textutils.h>
#include <utils/tooltip/tooltip.h>

using namespace Core;
using namespace ProjectExplorer;
using namespace Utils;
using namespace TextEditor;

namespace CMakeProjectManager::Internal {

//
// CMakeEditor
//

class CMakeEditor final : public BaseTextEditor
{
public:
    CMakeEditor();

private:
    const CMakeKeywords m_keywords;
};

CMakeEditor::CMakeEditor()
    : m_keywords(CMakeToolManager::defaultProjectOrDefaultCMakeKeyWords())
{
    setContextHelpProvider([this](const HelpCallback &callback) {
        auto helpPrefix = [this](const QString &word) {
            if (m_keywords.includeStandardModules.contains(word))
                return "module/";
            if (m_keywords.functions.contains(word))
                return "command/";
            if (m_keywords.variables.contains(word))
                return "variable/";
            if (m_keywords.directoryProperties.contains(word))
                return "prop_dir/";
            if (m_keywords.targetProperties.contains(word))
                return "prop_tgt/";
            if (m_keywords.sourceProperties.contains(word))
                return "prop_sf/";
            if (m_keywords.testProperties.contains(word))
                return "prop_test/";
            if (m_keywords.properties.contains(word))
                return "prop_gbl/";
            if (m_keywords.policies.contains(word))
                return "policy/";
            if (m_keywords.environmentVariables.contains(word))
                return "envvar/";

            return "unknown/";
        };

        const QString word = Text::wordUnderCursor(editorWidget()->textCursor());
        const QString id = helpPrefix(word) + word;
        if (id.startsWith("unknown/")) {
            editorWidget()->contextHelpItem(callback);
            return;
        }

        callback({{id, word}, {}, {}, HelpItem::Unknown});
    });
}

//
// CMakeEditorWidget
//

class CMakeEditorWidget final : public TextEditorWidget
{
public:
    ~CMakeEditorWidget() final = default;

private:
    void finalizeInitialization() final;
    void findLinkAt(const QTextCursor &cursor,
                    const LinkHandler &processLinkCallback,
                    bool resolveTarget = true,
                    bool inNextSplit = false) final;
    void findUsages() final { findUsagesUnderCursor(this); }
    void renameSymbolUnderCursor() final { Internal::renameSymbolUnderCursor(this); }
    void contextMenuEvent(QContextMenuEvent *e) final;
};

void CMakeEditorWidget::finalizeInitialization()
{
    setLanguageSettingsId(Constants::CMAKE_LANGUAGE_ID);

    if (const auto document = qobject_cast<CMakeTextDocument *>(textDocument()))
        setToolbarOutline(createCMakeOutlineComboBox(this, document->outlineModel()));
}

void CMakeEditorWidget::contextMenuEvent(QContextMenuEvent *e)
{
    showDefaultContextMenu(e, Constants::M_CONTEXT);
}

static bool mustBeQuotedInFileName(const QChar &c)
{
    return c.isSpace() || c == '"' || c == '(' || c == ')';
}

static bool isValidFileNameChar(const QString &block, int pos)
{
    const QChar c = block.at(pos);
    return !mustBeQuotedInFileName(c) || (pos > 0 && block.at(pos - 1) == '\\');
}

static QString unescape(const QString &s)
{
    QString result;
    int i = 0;
    const qsizetype size = s.size();
    while (i < size) {
        const QChar c = s.at(i);
        if (c == '\\' && i < size - 1) {
            const QChar nc = s.at(i + 1);
            if (mustBeQuotedInFileName(nc)) {
                result += nc;
                i += 2;
                continue;
            }
        }
        result += c;
        ++i;
    }
    return result;
}

static bool isValidUrlChar(const QChar &c)
{
    static QSet<QChar> urlChars{'-', '.', '_',  '~', ':', '/', '?', '#', '[', ']', '@', '!',
                                '$', '&', '\'', '(', ')', '*', '+', ',', ';', '%', '='};

    return (c.isLetterOrNumber() || urlChars.contains(c)) && !c.isSpace();
}

static QHash<QString, Link> getLocalSymbolsHash(const QString &content,
                                                const FilePath &filePath, QString &projectName)
{
    const CMakeLang::DocumentPtr document = CMakeLang::Document::fromSource(content);
    if (!document->isValid())
        return {};

    QHash<QString, Link> hash;
    for (CMakeLang::CommandAST *command : document->commands()) {
        CMakeLang::ArgumentAST *argument = command->arguments().first();
        if (!argument)
            continue;

        if (command->isNamed("project")) {
            projectName = argument->value();
            continue;
        }

        if (!command->isNamed("function") && !command->isNamed("macro")
            && !command->isNamed("set") && !command->isNamed("option"))
            continue;

        Link link;
        link.targetFilePath = filePath;
        link.target.line = argument->token.line;
        link.target.column = argument->token.column - 1;
        hash.insert(argument->value(), link);
    }
    return hash;
}

void CMakeEditorWidget::findLinkAt(const QTextCursor &cursor,
                                   const LinkHandler &processLinkCallback,
                                   bool/* resolveTarget*/,
                                   bool /*inNextSplit*/)
{
    Link link;

    int line = 0;
    int column = 0;
    convertPosition(cursor.position(), &line, &column);

    const QString block = cursor.block().text();

    int beginPos = 0;
    int endPos = 0;
    auto addTextStartEndToLink = [&](Link &link) {
        link.linkTextStart = cursor.position() - column + beginPos + 1;
        link.linkTextEnd = cursor.position() - column + endPos;
        return link;
    };

    // check if the current position is commented out
    const qsizetype hashPos = block.indexOf(QLatin1Char('#'));
    if (hashPos >= 0 && hashPos < column) {
        // Check to see if we have a https:// link
        QString buffer;
        beginPos = column - 1;
        while (beginPos > hashPos) {
            if (isValidUrlChar(block[beginPos])) {
                buffer.prepend(block.at(beginPos));
                beginPos--;
            } else {
                break;
            }
        }
        // find the end of the url
        endPos = column;
        while (endPos < block.size()) {
            if (isValidUrlChar(block[endPos])) {
                buffer.append(block.at(endPos));
                endPos++;
            } else {
                break;
            }
        }
        if (buffer.startsWith("http")) {
            link.targetFilePath = FilePath::fromPathPart(buffer);
            addTextStartEndToLink(link);
            return processLinkCallback(link);
        }

        return processLinkCallback(link);
    }

    // find the beginning of a filename
    QString buffer;
    beginPos = column - 1;
    while (beginPos >= 0) {
        if (isValidFileNameChar(block, beginPos)) {
            buffer.prepend(block.at(beginPos));
            beginPos--;
        } else {
            break;
        }
    }

    // find the end of a filename
    endPos = column;
    while (endPos < block.size()) {
        if (isValidFileNameChar(block, endPos)) {
            buffer.append(block.at(endPos));
            endPos++;
        } else {
            break;
        }
    }

    if (buffer.isEmpty())
        return processLinkCallback(link);

    const FilePath dir = textDocument()->filePath().absolutePath();
    buffer.replace("${CMAKE_CURRENT_SOURCE_DIR}", dir.path());
    buffer.replace("${CMAKE_CURRENT_LIST_DIR}", dir.path());

    // Lambdas to find the CMake function name
    auto findFunctionStart = [cursor, this]() -> int {
        int pos = cursor.position();
        QChar chr;
        do {
            chr = textDocument()->characterAt(--pos);
        } while (pos > 0 && chr != '(');

        if (pos > 0 && chr == '(') {
            // allow space between function name and (
            do {
                chr = textDocument()->characterAt(--pos);
            } while (pos > 0 && chr.isSpace());
            ++pos;
        }
        return pos;
    };
    auto findFunctionEnd = [cursor, this]() -> int {
        int pos = cursor.position();
        QChar chr;
        do {
            chr = textDocument()->characterAt(--pos);
        } while (pos > 0 && chr != ')');
        return pos;
    };
    auto findWordStart = [cursor, this](int pos) -> int {
        // Find start position
        QChar chr;
        do {
            chr = textDocument()->characterAt(--pos);
        } while (pos > 0 && isCMakeIdentifierChar(chr));

        return ++pos;
    };
    const int funcStart = findFunctionStart();
    const int funcEnd = findFunctionEnd();

    // Resolve local variables and functions
    QString projectName;
    auto hash = getLocalSymbolsHash(textDocument()->textAt(0, funcEnd + 1),
                                    textDocument()->filePath(),
                                    projectName);
    if (!projectName.isEmpty())
        buffer.replace("${PROJECT_NAME}", projectName);

    if (auto project = ProjectTree::currentProject()) {
        buffer.replace("${CMAKE_SOURCE_DIR}", project->projectDirectory().path());
        auto bs = activeBuildSystemForCurrentProject();
        if (bs && bs->buildConfiguration()) {
            buffer.replace("${CMAKE_BINARY_DIR}", bs->buildConfiguration()->buildDirectory().path());

            // Get the path suffix from current source dir to project source dir and apply it
            // for the binary dir
            const QString relativePathSuffix = textDocument()
                                                   ->filePath()
                                                   .parentDir()
                                                   .relativePathFromDir(project->projectDirectory());
            buffer.replace("${CMAKE_CURRENT_BINARY_DIR}",
                           bs->buildConfiguration()
                               ->buildDirectory()
                               .pathAppended(relativePathSuffix)
                               .path());

            // Check if the symbols is a user defined function or macro
            if (const auto cbs = qobject_cast<const CMakeBuildSystem *>(bs)) {
                // Strip variable coating
                if (buffer.startsWith("${") && buffer.endsWith("}"))
                    buffer = buffer.mid(2, buffer.size() - 3);

                QString functionName;
                if (funcStart > funcEnd) {
                    int funcStartPos = findWordStart(funcStart);
                    functionName = textDocument()->textAt(funcStartPos, funcStart - funcStartPos);
                }

                bool skipTarget = false;
                if (functionName.toLower() == "add_subdirectory") {
                    skipTarget = cbs->projectImportedTargets().contains(buffer)
                                 || cbs->buildTargetTitles().contains(buffer);
                }
                if (!skipTarget && cbs->cmakeSymbolsHash().contains(buffer)) {
                    link = cbs->cmakeSymbolsHash().value(buffer);
                    addTextStartEndToLink(link);
                    return processLinkCallback(link);
                }

                // Handle include(CMakeFileWithoutSuffix) and find_package(Package)
                if (!functionName.isEmpty()) {
                    struct FunctionToHash
                    {
                        QString functionName;
                        const QHash<QString, Link> &hash;
                    } functionToHashes[] = {{"include", cbs->dotCMakeFilesHash()},
                                            {"find_package", cbs->findPackagesFilesHash()}};

                    for (const auto &pair : functionToHashes) {
                        if (functionName == pair.functionName && pair.hash.contains(buffer)) {
                            link = pair.hash.value(buffer);
                            addTextStartEndToLink(link);
                            return processLinkCallback(link);
                        }
                    }
                }
            }
        }
    }
    // TODO: Resolve more variables

    // Strip variable coating
    if (buffer.startsWith("${") && buffer.endsWith("}"))
        buffer = buffer.mid(2, buffer.size() - 3);

    if (hash.contains(buffer)) {
        link = hash.value(buffer);
        addTextStartEndToLink(link);
        return processLinkCallback(link);
    }

    FilePath fileName = dir.resolvePath(unescape(buffer));
    if (fileName.exists()) {
        if (fileName.isDir()) {
            FilePath subProject = fileName.pathAppended(Constants::CMAKE_LISTS_TXT);
            if (subProject.exists())
                fileName = subProject;
            else
                return processLinkCallback(link);
        }
        link.targetFilePath = fileName;
        addTextStartEndToLink(link);
    }

    processLinkCallback(link);
}

void decorateCMakeEditor(TextEditorWidget *editor)
{
    const MimeType mimeType = Utils::mimeTypeForName(Utils::Constants::CMAKE_MIMETYPE);
    editor->textDocument()->setMimeType(mimeType.name());
    editor->configureGenericHighlighter(mimeType);
    editor->textDocument()->setIndenter(createCMakeIndenter(editor->textDocument()->document()));
    editor->setAutoCompleter(new CMakeAutoCompleter);
}

CMakeTextDocument::CMakeTextDocument()
    : m_outlineModel(new CMakeOutlineModel(this))
{
    setId(Constants::CMAKE_EDITOR_ID);
    setMimeType(Utils::Constants::CMAKE_MIMETYPE);
    setQuickFixAssistProvider(&cmakeQuickFixAssistProvider());
    setFunctionHintAssistProvider(&cmakeFunctionHintAssistProvider());
    setupCMakeSemanticHighlighter(this);
    setupCMakeQuickFixMarkers(this);

    // What a hover and a completion of the file say comes from the keywords
    // of CMake, and they are read while the file is being opened: a hover
    // would otherwise wait for the whole Help of CMake to be read.
    CMakeToolManager::readKeywords();
}

// The built-in formatter is the indenter of the document, which
// TextDocument::reformat() uses. cmake-format runs on the text instead.
void CMakeTextDocument::reformat(const ReformatCallback &onDone)
{
    if (cmakeFormatIsFormatter())
        onDone(formatWithCMakeFormat(this));
    else
        TextDocument::reformat(onDone);
}

//
// CMakeHoverHandler
//

class CMakeHoverHandler final : public TextEditor::BaseHoverHandler
{
    QString m_helpToolTip;
    QVariant m_contextHelp;

    void identifyMatch(TextEditorWidget *editorWidget,
                       int pos,
                       ReportPriority report) final;
    void operateTooltip(TextEditorWidget *editorWidget, const QPoint &point) final;
};

// What the file being edited says about one of the names it defines.
static QString localDocumentation(const QString &source, const QString &name)
{
    if (!source.contains(".rst:"))
        return {};

    const CMakeLang::DocumentPtr document = CMakeLang::Document::fromSource(source);
    for (const CMakeLang::Documentation &documentation : CMakeLang::documentation(document)) {
        if (documentation.isNamed(name))
            return documentation.markdown();
    }
    return {};
}

void CMakeHoverHandler::identifyMatch(TextEditorWidget *editorWidget,
                                      int pos,
                                      ReportPriority report)
{
    const QScopeGuard cleanup([this, report] { report(priority()); });

    QTextCursor cursor = editorWidget->textCursor();
    cursor.setPosition(pos);
    const QString word = Text::wordUnderCursor(cursor);

    // They are read anew for every hover: which module documents which
    // command arrives after the keywords do, and a hover that kept the
    // ones it saw first would never learn of it.
    const CMakeKeywords keywords = CMakeToolManager::defaultProjectOrDefaultCMakeKeyWords();

    FilePath helpFile;
    QString helpCategory;
    const struct
    {
        const QMap<QString, FilePath> &map;
        QString helpCategory;
    } keywordsListMaps[] = {{keywords.functions, "command"},
                            {keywords.variables, "variable"},
                            {keywords.directoryProperties, "prop_dir"},
                            {keywords.sourceProperties, "prop_sf"},
                            {keywords.targetProperties, "prop_tgt"},
                            {keywords.testProperties, "prop_test"},
                            {keywords.properties, "prop_gbl"},
                            {keywords.includeStandardModules, "module"},
                            {keywords.findModules, "module"},
                            {keywords.policies, "policy"},
                            {keywords.environmentVariables, "envvar"}};

    for (const auto &pair : keywordsListMaps) {
        if (pair.map.contains(word)) {
            helpFile = pair.map.value(word);
            helpCategory = pair.helpCategory;
            break;
        }
    }

    // CMake reads the name of a command without regard to its case, so a
    // call that is written in another one names the same command.  A
    // variable and a property are read the way they are written.
    if (helpFile.isEmpty() && helpCategory.isEmpty()) {
        const QMap<QString, FilePath> &functions = keywords.functions;
        for (auto it = functions.cbegin(); it != functions.cend(); ++it) {
            if (CMakeLang::isSameCommand(it.key(), word)) {
                helpFile = it.value();
                helpCategory = "command";
                break;
            }
        }
    }
    m_helpToolTip.clear();

    // The documentation spells the name the way it is meant to be written,
    // which is what the help is filed under.
    QString helpName = word;
    if (!helpFile.isEmpty()) {
        const CMakeLang::Documentation documentation
            = CMakeToolManager::documentation(word, helpFile);
        m_helpToolTip = documentation.brief();
        if (!documentation.name.isEmpty())
            helpName = documentation.name;
    }

    // A function the file being edited defines documents itself in a
    // ".rst:" comment of its own, the way the modules of CMake do.  What
    // the file says now beats what it said when it was last written.
    if (m_helpToolTip.isEmpty())
        m_helpToolTip = localDocumentation(editorWidget->document()->toPlainText(), word);

    // A function the project defines elsewhere is documented in the file
    // that defines it, which the build system knows.
    if (m_helpToolTip.isEmpty()) {
        if (auto bs = qobject_cast<CMakeBuildSystem *>(activeBuildSystemForCurrentProject())) {
            const QMap<QString, FilePath> functions = bs->projectKeywords().functions;
            for (auto it = functions.cbegin(); it != functions.cend(); ++it) {
                if (it.value().isEmpty() || !CMakeLang::isSameCommand(it.key(), word))
                    continue;
                m_helpToolTip = CMakeToolManager::documentation(it.key(), it.value()).markdown();
                break;
            }
        }
    }

    m_contextHelp = QVariant::fromValue(
        HelpItem({QString("%1/%2").arg(helpCategory, helpName), helpName},
                 {},
                 {},
                 HelpItem::Unknown));

    setPriority(!m_helpToolTip.isEmpty() ? Priority_Tooltip : Priority_None);
}

void CMakeHoverHandler::operateTooltip(TextEditorWidget *editorWidget, const QPoint &point)
{
    if (!m_helpToolTip.isEmpty() && toolTip() != m_helpToolTip)
        ToolTip::show(point, m_helpToolTip, Qt::MarkdownText, editorWidget, m_contextHelp);
    else if (m_helpToolTip.isEmpty())
        ToolTip::hide();
    setToolTip(m_helpToolTip);
}

static BaseHoverHandler &cmakeHoverHandler()
{
    static CMakeHoverHandler theCMakeHoverHandler;
    return theCMakeHoverHandler;
}

// CMakeEditorFactory

class CMakeEditorFactory final : public TextEditorFactory
{
public:
    CMakeEditorFactory()
    {
        setId(Constants::CMAKE_EDITOR_ID);
        setDisplayName(Tr::tr("CMake Editor"));
        addMimeType(Utils::Constants::CMAKE_MIMETYPE);
        addMimeType(Utils::Constants::CMAKE_PROJECT_MIMETYPE);

        setEditorCreator([] { return new CMakeEditor; });
        setEditorWidgetCreator([] { return new CMakeEditorWidget; });
        setDocumentCreator([] { return new CMakeTextDocument; });
        setIndenterCreator(createCMakeIndenter);
        setUseGenericHighlighter(true);
        setCommentDefinition(CommentDefinition::HashStyle);
        setCodeFoldingSupported(true);

        setCompletionAssistProvider(new CMakeFileCompletionAssistProvider);
        setAutoCompleterCreator([] { return new CMakeAutoCompleter; });

        setOptionalActionMask(OptionalActions::UnCommentSelection
                                | OptionalActions::FollowSymbolUnderCursor
                                | OptionalActions::FindUsage
                                | OptionalActions::RenameSymbol
                                | OptionalActions::Format);

        addHoverHandler(&cmakeHoverHandler());

        ActionContainer *contextMenu = ActionManager::createMenu(Constants::M_CONTEXT);
        contextMenu->addAction(ActionManager::command(TextEditor::Constants::FOLLOW_SYMBOL_UNDER_CURSOR));
        contextMenu->addAction(ActionManager::command(TextEditor::Constants::QUICKFIX_THIS));
        contextMenu->addSeparator(Context(Constants::CMAKE_EDITOR_ID));
        contextMenu->addAction(ActionManager::command(TextEditor::Constants::UN_COMMENT_SELECTION));
    }
};

void setupCMakeEditor()
{
    static CMakeEditorFactory theCMakeEditorFactory;
}

} // CMakeProjectManager::Internal
