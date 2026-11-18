// Copyright (C) 2019 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "highlighter.h"

#include "highlighterhelper.h"
#include "spellchecksettings.h"
#include "tabsettings.h"
#include "textdocumentlayout.h"

#include <coreplugin/icore.h>
#include <coreplugin/messagemanager.h>

#include <utils/stylehelper.h>

#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/DefinitionDownloader>
#include <KSyntaxHighlighting/FoldingRegion>
#include <KSyntaxHighlighting/Format>
#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/State>
#include <KSyntaxHighlighting/SyntaxHighlighter>

#include <QLoggingCategory>
#include <QMetaEnum>

#include <algorithm>

using namespace Utils;

namespace TextEditor {

static Q_LOGGING_CATEGORY(highlighterLog, "qtc.editor.highlighter", QtWarningMsg)

TextStyle HighlighterHelper::categoryForKateStyle(int style)
{
    switch (style) {
    case KSyntaxHighlighting::Theme::Normal: return C_TEXT;
    case KSyntaxHighlighting::Theme::Keyword: return C_KEYWORD;
    case KSyntaxHighlighting::Theme::Function: return C_FUNCTION;
    case KSyntaxHighlighting::Theme::Variable: return C_LOCAL;
    case KSyntaxHighlighting::Theme::ControlFlow: return C_KEYWORD;
    case KSyntaxHighlighting::Theme::Operator: return C_OPERATOR;
    case KSyntaxHighlighting::Theme::BuiltIn: return C_PRIMITIVE_TYPE;
    case KSyntaxHighlighting::Theme::Extension: return C_GLOBAL;
    case KSyntaxHighlighting::Theme::Preprocessor: return C_PREPROCESSOR;
    case KSyntaxHighlighting::Theme::Attribute: return C_ATTRIBUTE;
    case KSyntaxHighlighting::Theme::Char: return C_STRING;
    case KSyntaxHighlighting::Theme::SpecialChar: return C_STRING;
    case KSyntaxHighlighting::Theme::String: return C_STRING;
    case KSyntaxHighlighting::Theme::VerbatimString: return C_STRING;
    case KSyntaxHighlighting::Theme::SpecialString: return C_STRING;
    case KSyntaxHighlighting::Theme::Import: return C_MACRO;
    case KSyntaxHighlighting::Theme::DataType: return C_TYPE;
    case KSyntaxHighlighting::Theme::DecVal: return C_NUMBER;
    case KSyntaxHighlighting::Theme::BaseN: return C_NUMBER;
    case KSyntaxHighlighting::Theme::Float: return C_NUMBER;
    case KSyntaxHighlighting::Theme::Constant: return C_ENUMERATION;
    case KSyntaxHighlighting::Theme::Comment: return C_COMMENT;
    case KSyntaxHighlighting::Theme::Documentation: return C_DOXYGEN_COMMENT;
    case KSyntaxHighlighting::Theme::Annotation: return C_DOXYGEN_TAG;
    case KSyntaxHighlighting::Theme::CommentVar: return C_DOXYGEN_TAG;
    case KSyntaxHighlighting::Theme::RegionMarker: return C_PREPROCESSOR;
    case KSyntaxHighlighting::Theme::Information: return C_INFO;
    case KSyntaxHighlighting::Theme::Warning: return C_WARNING;
    case KSyntaxHighlighting::Theme::Alert: return C_ERROR_CONTEXT;
    case KSyntaxHighlighting::Theme::Error: return C_ERROR;
    case KSyntaxHighlighting::Theme::Others: return C_TEXT;
    }
    return C_TEXT;
}

static int markdownCategory(TextStyle style)
{
    return QMetaEnum::fromType<KSyntaxHighlighting::Theme::TextStyle>().keyCount()
           + style - C_MARKDOWN_HEADING;
}

Highlighter::Highlighter()
{
    const int count = QMetaEnum::fromType<KSyntaxHighlighting::Theme::TextStyle>().keyCount();
    setTextFormatCategories(count + C_MARKDOWN_TABLE - C_MARKDOWN_HEADING + 1,
                            [count](int category) {
        return category < count ? HighlighterHelper::categoryForKateStyle(category)
                                : TextStyle(C_MARKDOWN_HEADING + category - count);
    });
    followSpellCheckSettings(this);
}

Highlighter::~Highlighter() = default;

static bool isOpeningParenthesis(QChar c)
{
    return c == QLatin1Char('{') || c == QLatin1Char('[') || c == QLatin1Char('(');
}

static bool isClosingParenthesis(QChar c)
{
    return c == QLatin1Char('}') || c == QLatin1Char(']') || c == QLatin1Char(')');
}

void Highlighter::highlightBlock(const QString &text)
{
    if (!definition().isValid()) {
        // A file no syntax definition matches holds nothing but prose.
        addProseRange(0, text.size());
        formatSpaces(text);
        spellCheck(text);
        return;
    }
    QTextBlock block = currentBlock();
    const QTextBlock previousBlock = block.previous();
    m_openFoldingRegions = TextBlockUserData::openFoldingRegions(previousBlock);
    TextBlockUserData::setCarriedOverFoldingRegions(block, m_openFoldingRegions);
    m_carriedOverRegions = int(m_openFoldingRegions.size());
    m_lineFoldingIndent = m_carriedOverRegions;
    TextBlockUserData::setBraceDepth(block, m_carriedOverRegions);
    setFoldingIndent(block, m_lineFoldingIndent);
    KSyntaxHighlighting::State previousLineState = TextBlockUserData::syntaxState(previousBlock);
    KSyntaxHighlighting::State oldState = TextBlockUserData::syntaxState(block);
    const QList<int> oldOpenFoldingRegions = TextBlockUserData::openFoldingRegions(block);
    setFoldingStartIncluded(block, false);
    setFoldingEndIncluded(block, false);
    KSyntaxHighlighting::State state = highlightLine(text, previousLineState);
    // The brace depth only tells how many regions are open, not which ones an
    // end in the next block closes. Joining two lines keeps the data of the
    // first one, so the next block may also have started from other regions
    // than this block stored before.
    const QTextBlock nextBlock = block.next();
    const bool nextBlockStale = nextBlock.isValid()
        && TextBlockUserData::carriedOverFoldingRegions(nextBlock) != m_openFoldingRegions;
    if (oldState != state || oldOpenFoldingRegions != m_openFoldingRegions || nextBlockStale) {
        TextBlockUserData::setSyntaxState(block, state);
        TextBlockUserData::setOpenFoldingRegions(block, m_openFoldingRegions);
        // Toggles the LSB of current block's userState. It forces rehighlight of next block.
        setCurrentBlockState(currentBlockState() ^ 1);
    }

    Parentheses parentheses;
    int pos = 0;
    for (const QChar &c : text) {
        if (isOpeningParenthesis(c))
            parentheses.push_back(Parenthesis(Parenthesis::Opened, c, pos));
        else if (isClosingParenthesis(c))
            parentheses.push_back(Parenthesis(Parenthesis::Closed, c, pos));
        pos++;
    }
    TextBlockUserData::setParentheses(currentBlock(), parentheses);

    formatSpaces(text);
    spellCheck(text);
}

static std::optional<TextStyle> markdownStyle(const QString &name)
{
    if (name.startsWith("Header H"))
        return C_MARKDOWN_HEADING;
    if (name.contains("Strong"))
        return C_MARKDOWN_STRONG;
    if (name.contains("Emphasis"))
        return C_MARKDOWN_EMPHASIS;
    if (name.contains("Strikethrough"))
        return C_MARKDOWN_STRIKETHROUGH;
    if (name.contains("Link") || name == "Email" || name == "Footnote")
        return C_MARKDOWN_LINK;
    if (name == "Code" || name == "Fenced Code")
        return C_MARKDOWN_CODE;
    if (name == "Blockquote" || name == "Blockquote: Normal Text")
        return C_MARKDOWN_BLOCKQUOTE;
    if (name == "List" || name == "Number List" || name == "List: Checkbox")
        return C_MARKDOWN_LIST;
    if (name == "Horizontal Rule")
        return C_MARKDOWN_RULE;
    if (name == "Table")
        return C_MARKDOWN_TABLE;
    return {};
}

void Highlighter::setDefinition(const KSyntaxHighlighting::Definition &definition)
{
    m_proseMarkingFormats.reset();
    m_markdownFormats.clear();
    QList<KSyntaxHighlighting::Definition> languages = definition.includedDefinitions();
    languages.prepend(definition);
    for (const KSyntaxHighlighting::Definition &language : std::as_const(languages)) {
        if (language.name() != "Markdown")
            continue;
        for (const KSyntaxHighlighting::Format &format : language.formats()) {
            if (const auto style = markdownStyle(format.name()))
                m_markdownFormats.insert(format.id(), *style);
        }
    }
    KSyntaxHighlighting::AbstractHighlighter::setDefinition(definition);
}

// The categories that hold prose whichever language a file is written in. The normal
// text of a file is not among them: it is the code of every language that styles
// nothing else, and a file that no syntax definition matches is prose on other grounds.
static bool holdsProseInAnyLanguage(TextStyle category)
{
    return category == C_COMMENT || category == C_DOXYGEN_COMMENT;
}

// A syntax definition says of every format whether it holds prose, and the ones that
// come with Qt Creator turn it off for what is code: the commands of a CMake file, the
// link target of a Markdown one. The flag stays on where nothing sets it, so a
// definition that turns it off for no format of code - a Ruby one turns it off for the
// escape sequences of a string and for nothing else - was written without spell
// checking in mind, and only the styles that hold prose in any language are read from
// it.
static bool namesProse(const QList<KSyntaxHighlighting::Format> &formats)
{
    return std::any_of(
        formats.cbegin(), formats.cend(), [](const KSyntaxHighlighting::Format &format) {
            const TextStyle category = HighlighterHelper::categoryForKateStyle(format.textStyle());
            return !format.spellCheck() && category != C_STRING
                   && !holdsProseInAnyLanguage(category);
        });
}

// The formats of a file come from the definition of its language and from the ones that
// definition embeds, and each of them answers for its own: the block a Markdown file
// fences off as YAML is as much YAML as a file of it is, down to the definition behind
// it having been written without spell checking in mind.
bool Highlighter::definitionMarksProse(const KSyntaxHighlighting::Format &format)
{
    if (!m_proseMarkingFormats) {
        m_proseMarkingFormats.emplace();
        // includedDefinitions() leaves out the definition it is asked of.
        QList<KSyntaxHighlighting::Definition> definitions = definition().includedDefinitions();
        definitions.prepend(definition());
        for (const KSyntaxHighlighting::Definition &language : definitions) {
            const QList<KSyntaxHighlighting::Format> formats = language.formats();
            if (!namesProse(formats))
                continue;
            for (const KSyntaxHighlighting::Format &marking : formats)
                m_proseMarkingFormats->insert(marking.id());
        }
    }
    return m_proseMarkingFormats->contains(format.id());
}

static bool isProse(const KSyntaxHighlighting::Format &format, bool checkStrings, bool marksProse)
{
    if (!format.spellCheck())
        return false;
    const TextStyle category = HighlighterHelper::categoryForKateStyle(format.textStyle());
    if (category == C_STRING)
        return checkStrings;
    return marksProse || holdsProseInAnyLanguage(category);
}

void Highlighter::applyFormat(int offset, int length, const KSyntaxHighlighting::Format &format)
{
    if (!spellCheckLanguage().isEmpty()
        && isProse(format, spellCheckStrings(), definitionMarksProse(format))) {
        addProseRange(offset, length);
    }

    const auto markdown = m_markdownFormats.constFind(format.id());
    const bool isMarkdown = markdown != m_markdownFormats.cend();
    QTextCharFormat qformat = formatForCategory(isMarkdown ? markdownCategory(*markdown)
                                                         : int(format.textStyle()));

    setFormat(offset, length,
              HighlighterHelper::applyKateFormat(format, qformat, !isMarkdown));
}

QTextCharFormat HighlighterHelper::applyKateFormat(const KSyntaxHighlighting::Format &format,
                                                   QTextCharFormat qformat,
                                                   bool useDefinitionColors)
{
    const KSyntaxHighlighting::Theme defaultTheme;
    if (useDefinitionColors && format.hasTextColor(defaultTheme)) {
        const QColor textColor = format.textColor(defaultTheme);
        if (format.hasBackgroundColor(defaultTheme)) {
            const QColor backgroundColor = format.backgroundColor(defaultTheme);
            if (StyleHelper::isReadableOn(backgroundColor, textColor)) {
                qformat.setForeground(textColor);
                qformat.setBackground(backgroundColor);
            } else if (StyleHelper::isReadableOn(qformat.background().color(), textColor)) {
                qformat.setForeground(textColor);
            }
        } else if (StyleHelper::isReadableOn(qformat.background().color(), textColor)) {
            qformat.setForeground(textColor);
        }
    } else if (useDefinitionColors && format.hasBackgroundColor(defaultTheme)) {
        const QColor backgroundColor = format.backgroundColor(defaultTheme);
        if (StyleHelper::isReadableOn(backgroundColor, qformat.foreground().color()))
            qformat.setBackground(backgroundColor);
    }

    if (format.isBold(defaultTheme))
        qformat.setFontWeight(QFont::Bold);

    if (format.isItalic(defaultTheme))
        qformat.setFontItalic(true);

    if (format.isUnderline(defaultTheme))
        qformat.setFontUnderline(true);

    if (format.isStrikeThrough(defaultTheme))
        qformat.setFontStrikeOut(true);
    return qformat;
}

void Highlighter::applyFolding(int offset,
                               int length,
                               KSyntaxHighlighting::FoldingRegion region)
{
    if (!region.isValid())
        return;
    QTextBlock block = currentBlock();
    const QString &text = block.text();
    const bool fromStart = TabSettingsData::firstNonSpace(text) == offset;
    const bool toEnd = (offset + length) == (text.size() - TabSettingsData::trailingWhitespaces(text));
    if (region.type() == KSyntaxHighlighting::FoldingRegion::Begin) {
        m_openFoldingRegions.append(region.id());
        const int newBraceDepth = int(m_openFoldingRegions.size());
        TextBlockUserData::setBraceDepth(block, newBraceDepth);
        qCDebug(highlighterLog) << "Found folding start from '" << offset << "' to '" << length
                                << "' resulting in the bracedepth '" << newBraceDepth << "' in :";
        qCDebug(highlighterLog) << text;
        // if there is only a folding begin marker in the line move the current block into the fold
        if (fromStart && toEnd && length <= 1) {
            setFoldingIndent(block, newBraceDepth);
            setFoldingStartIncluded(block, true);
        }
    } else if (region.type() == KSyntaxHighlighting::FoldingRegion::End) {
        // Like KSyntaxHighlighting, an end closes the innermost open region of
        // its own kind and leaves any others open. One that closes nothing is
        // ignored: e.g. Markdown ends the regions of all subheadings on every
        // heading, whether they are open or not.
        const int index = int(m_openFoldingRegions.lastIndexOf(region.id()));
        if (index < 0) {
            qCDebug(highlighterLog) << "Ignoring folding end from '" << offset << "' to '"
                                    << length << "' that closes no open region in :";
            qCDebug(highlighterLog) << text;
            return;
        }
        m_openFoldingRegions.remove(index);
        const int newBraceDepth = int(m_openFoldingRegions.size());
        qCDebug(highlighterLog) << "Found folding end from '" << offset << "' to '" << length
                                << "' resulting in the bracedepth '" << newBraceDepth << "' in :";
        qCDebug(highlighterLog) << text;
        TextBlockUserData::setBraceDepth(block, newBraceDepth);
        // if the folding end is at the end of the line move the current block into the fold
        if (toEnd)
            setFoldingEndIncluded(block, true);
        // The block is in the regions that were open before it and that it does
        // not close. The regions it opened itself always follow those.
        if (index < m_carriedOverRegions) {
            --m_carriedOverRegions;
            if (!toEnd)
                setFoldingIndent(block, --m_lineFoldingIndent);
        }
    }
}

} // TextEditor
