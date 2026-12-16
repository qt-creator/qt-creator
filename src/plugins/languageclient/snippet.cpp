// Copyright (C) 2021 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "snippet.h"

#include <projectexplorer/project.h>
#include <projectexplorer/projectmanager.h>

#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>

#include <utils/algorithm.h>
#include <utils/qtcassert.h>

#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QLocale>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTextBlock>
#include <QUuid>

#ifdef WITH_TESTS
#include "languageclientcompletionassist.h"

#include <coreplugin/coreconstants.h>
#include <coreplugin/editormanager/editormanager.h>

#include <texteditor/codeassist/assistinterface.h>
#include <texteditor/codeassist/genericproposal.h>
#include <texteditor/codeassist/genericproposalwidget.h>
#include <texteditor/codeassist/iassistprocessor.h>
#include <texteditor/codeassist/iassistprovider.h>

#include <QAbstractItemView>
#include <QApplication>
#include <QTemporaryDir>
#include <QTest>
#endif

using namespace ProjectExplorer;
using namespace TextEditor;
using namespace Utils;

namespace LanguageClient {

const char TRANSFORMMANGLER_ID[] = "LanguageClient::TransformMangler";

using Part = ParsedSnippet::Part;

static bool isVariableStart(QChar c)
{
    return c == u'_' || (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z');
}

static bool isVariableChar(QChar c)
{
    return isVariableStart(c) || (c >= u'0' && c <= u'9');
}

static QString capitalize(const QString &value)
{
    return value.isEmpty() ? value : value.at(0).toUpper() + value.mid(1);
}

enum class WordCase { Camel, Pascal };

static QString toPascalOrCamelCase(const QString &value, WordCase wordCase)
{
    static const QRegularExpression wordRegex("[a-zA-Z0-9]+");
    QString result;
    for (auto it = wordRegex.globalMatch(value); it.hasNext();) {
        const QString word = it.next().captured();
        if (wordCase == WordCase::Camel && result.isEmpty())
            result = word.at(0).toLower() + word.mid(1);
        else
            result += capitalize(word);
    }
    return result.isEmpty() ? value : result;
}

class SnippetTransform
{
public:
    class FormatItem
    {
    public:
        enum Kind { Text, Group, Upcase, Downcase, Capitalize, Camelcase, Pascalcase, Condition };

        Kind kind = Text;
        QString text;
        int group = 0;
        std::optional<QString> ifText; // unset: insert the group itself
        QString elseText;
    };

    QString apply(const QString &value) const
    {
        QString result;
        qsizetype last = 0;
        for (auto it = regex.globalMatch(value); it.hasNext();) {
            const QRegularExpressionMatch match = it.next();
            result += value.mid(last, match.capturedStart() - last);
            for (const FormatItem &item : format)
                result += resolve(item, match);
            last = match.capturedEnd();
            if (!global)
                break;
        }
        return result + value.mid(last);
    }

    QRegularExpression regex;
    QList<FormatItem> format;
    bool global = false;

private:
    static QString resolve(const FormatItem &item, const QRegularExpressionMatch &match)
    {
        const QString group = match.captured(item.group);
        switch (item.kind) {
        case FormatItem::Text:
            return item.text;
        case FormatItem::Group:
            return group;
        case FormatItem::Upcase:
            return group.toUpper();
        case FormatItem::Downcase:
            return group.toLower();
        case FormatItem::Capitalize:
            return capitalize(group);
        case FormatItem::Camelcase:
            return toPascalOrCamelCase(group, WordCase::Camel);
        case FormatItem::Pascalcase:
            return toPascalOrCamelCase(group, WordCase::Pascal);
        case FormatItem::Condition:
            return group.isEmpty() ? item.elseText : item.ifText.value_or(group);
        }
        return {};
    }
};

class TransformMangler final : public NameMangler
{
public:
    explicit TransformMangler(const SnippetTransform &transform)
        : m_transform(transform)
    {}

    Id id() const final { return TRANSFORMMANGLER_ID; }
    QString mangle(const QString &unmangled) const final { return m_transform.apply(unmangled); }

private:
    const SnippetTransform m_transform;
};

static bool isPlainText(const Part &part)
{
    return part.variableIndex == -1 && part.nested.isEmpty();
}

static void appendText(QList<Part> &parts, const QString &text)
{
    if (text.isEmpty())
        return;
    if (!parts.isEmpty() && isPlainText(parts.last())) {
        parts.last().text.append(text);
        return;
    }
    Part part;
    part.text = text;
    parts.append(part);
}

static void appendParts(QList<Part> &parts, const QList<Part> &others)
{
    for (const Part &part : others) {
        if (isPlainText(part))
            appendText(parts, part.text);
        else
            parts.append(part);
    }
}

static Part createTabstop(int index)
{
    Part part;
    part.variableIndex = index;
    part.finalPart = index == 0;
    return part;
}

static Part createPlaceholder(int index, const QList<Part> &children)
{
    Part part = createTabstop(index);
    if (Utils::allOf(children, isPlainText)) {
        for (const Part &child : children)
            part.text += child.text;
    } else {
        part.nested = children;
    }
    return part;
}

static void forEachPart(QList<Part> &parts, const std::function<void(Part &)> &function)
{
    for (Part &part : parts) {
        function(part);
        forEachPart(part.nested, function);
    }
}

class LspSnippetParser
{
public:
    enum { MaxIndex = 9999, MaxNesting = 100 };
    enum class Nesting { TopLevel, InPlaceholder };

    LspSnippetParser(const QString &input, const SnippetVariableResolver &resolveVariable)
        : m_input(input)
        , m_resolveVariable(resolveVariable)
    {}

    ParsedSnippet parse()
    {
        QList<Part> parts = parseAny(Nesting::TopLevel);
        assignUnknownVariableIndexes(parts);
        fillMirrors(parts);

        ParsedSnippet result;
        result.parts = parts;
        return result;
    }

private:
    bool atEnd() const { return m_pos >= m_input.size(); }
    QChar current() const { return peek(0); }
    QChar peek(int offset = 1) const
    {
        const int pos = m_pos + offset;
        return pos < m_input.size() ? m_input.at(pos) : QChar();
    }

    bool consume(QChar c)
    {
        if (atEnd() || current() != c)
            return false;
        ++m_pos;
        return true;
    }

    // Consumes a backslash escaping one of the escapable characters and returns that character.
    std::optional<QChar> consumeEscape(QStringView escapable)
    {
        if (current() != u'\\' || peek().isNull() || !escapable.contains(peek()))
            return std::nullopt;
        m_pos += 2;
        return m_input.at(m_pos - 1);
    }

    QList<Part> parseAny(Nesting nesting)
    {
        QList<Part> parts;
        QString text;
        while (!atEnd()) {
            if (const std::optional<QChar> escaped = consumeEscape(u"$}\\")) {
                text += *escaped;
                continue;
            }
            const QChar c = current();
            if (nesting == Nesting::InPlaceholder && c == u'}')
                break;
            if (c == u'$') {
                appendText(parts, text);
                text.clear();
                if (parseDollar(parts))
                    continue;
            }
            text += c;
            ++m_pos;
        }
        appendText(parts, text);
        return parts;
    }

    // Numbers above the limit are not accepted, the construct containing them becomes text.
    std::optional<int> parseInt()
    {
        const int start = m_pos;
        int result = 0;
        while (!atEnd() && current() >= u'0' && current() <= u'9') {
            result = 10 * result + current().unicode() - u'0';
            ++m_pos;
            if (result > MaxIndex) {
                m_pos = start;
                return std::nullopt;
            }
        }
        if (m_pos == start)
            return std::nullopt;
        return result;
    }

    QString parseVariableName()
    {
        if (!isVariableStart(current()))
            return {};
        const int start = m_pos;
        while (!atEnd() && isVariableChar(current()))
            ++m_pos;
        return m_input.mid(start, m_pos - start);
    }

    // Parses a construct starting with '$'. Leaves the position untouched on failure.
    bool parseDollar(QList<Part> &parts)
    {
        const int start = m_pos;
        // The result only depends on the position, remembering failures avoids
        // exponential backtracking over unterminated placeholders. Constructs nested
        // deeper than the limit become text.
        if (m_depth >= MaxNesting || m_failedDollars.contains(start))
            return false;
        ++m_depth;
        const auto restoreDepth = qScopeGuard([this] { --m_depth; });
        const auto fail = [this, start] {
            m_pos = start;
            m_failedDollars.insert(start);
            return false;
        };

        ++m_pos;
        if (const std::optional<int> index = parseInt()) {
            parts.append(createTabstop(*index));
            return true;
        }
        if (const QString name = parseVariableName(); !name.isEmpty()) {
            appendVariable(parts, name, std::nullopt, std::nullopt);
            return true;
        }
        if (!consume(u'{'))
            return fail();

        if (const std::optional<int> index = parseInt()) {
            if (consume(u'}')) {
                parts.append(createTabstop(*index));
                return true;
            }
            if (consume(u':')) {
                const QList<Part> children = parseAny(Nesting::InPlaceholder);
                if (!consume(u'}'))
                    return fail();
                parts.append(createPlaceholder(*index, children));
                return true;
            }
            if (consume(u'|')) {
                const std::optional<QStringList> choices = parseChoices();
                if (!choices)
                    return fail();
                Part part = createTabstop(*index);
                part.text = choices->constFirst();
                part.choices = *choices;
                parts.append(part);
                return true;
            }
            if (consume(u'/')) {
                const std::optional<SnippetTransform> transform = parseTransform();
                if (!transform || !consume(u'}'))
                    return fail();
                Part part = createTabstop(*index);
                part.mangler = std::make_shared<TransformMangler>(*transform);
                parts.append(part);
                return true;
            }
            return fail();
        }

        const QString name = parseVariableName();
        if (name.isEmpty())
            return fail();
        if (consume(u'}')) {
            appendVariable(parts, name, std::nullopt, std::nullopt);
            return true;
        }
        if (consume(u':')) {
            const QList<Part> children = parseAny(Nesting::InPlaceholder);
            if (!consume(u'}'))
                return fail();
            appendVariable(parts, name, children, std::nullopt);
            return true;
        }
        if (consume(u'/')) {
            const std::optional<SnippetTransform> transform = parseTransform();
            if (!transform || !consume(u'}'))
                return fail();
            appendVariable(parts, name, std::nullopt, transform);
            return true;
        }
        return fail();
    }

    // Parses the choices after "${n|" up to and including the closing "|}".
    std::optional<QStringList> parseChoices()
    {
        QStringList choices;
        QString text;
        while (!atEnd()) {
            if (const std::optional<QChar> escaped = consumeEscape(u",|\\")) {
                text += *escaped;
                continue;
            }
            const QChar c = current();
            if (c == u',') {
                choices << text;
                text.clear();
            } else if (c == u'|') {
                if (peek() != u'}')
                    return std::nullopt;
                m_pos += 2;
                return choices << text;
            } else {
                text += c;
            }
            ++m_pos;
        }
        return std::nullopt;
    }

    // Parses the transform after "${n/" up to the closing brace.
    std::optional<SnippetTransform> parseTransform()
    {
        QString pattern;
        while (true) {
            if (atEnd())
                return std::nullopt;
            if (const std::optional<QChar> escaped = consumeEscape(u"/")) {
                pattern += *escaped;
                continue;
            }
            if (consume(u'/'))
                break;
            if (current() == u'\\' && !peek().isNull()) {
                pattern += current();
                ++m_pos;
            }
            pattern += current();
            ++m_pos;
        }

        SnippetTransform transform;
        QString text;
        const auto flushText = [&] {
            if (text.isEmpty())
                return;
            transform.format.append({SnippetTransform::FormatItem::Text, text});
            text.clear();
        };
        while (true) {
            if (atEnd())
                return std::nullopt;
            if (const std::optional<QChar> escaped = consumeEscape(u"$\\/")) {
                text += *escaped;
                continue;
            }
            if (consume(u'/'))
                break;
            if (current() == u'$') {
                if (const std::optional<SnippetTransform::FormatItem> item = parseFormatItem()) {
                    flushText();
                    transform.format.append(*item);
                    continue;
                }
            }
            text += current();
            ++m_pos;
        }
        flushText();

        QRegularExpression::PatternOptions options;
        while (!atEnd() && current().isLetter()) {
            const QChar option = current();
            if (option == u'g')
                transform.global = true;
            else if (option == u'i')
                options |= QRegularExpression::CaseInsensitiveOption;
            else if (option == u'm')
                options |= QRegularExpression::MultilineOption;
            else if (option == u's')
                options |= QRegularExpression::DotMatchesEverythingOption;
            ++m_pos;
        }
        transform.regex = QRegularExpression(pattern, options);
        if (!transform.regex.isValid())
            return std::nullopt;
        return transform;
    }

    QString parseConditionText(QStringView stopChars)
    {
        QString result;
        while (!atEnd()) {
            if (const std::optional<QChar> escaped = consumeEscape(u"$}\\/:")) {
                result += *escaped;
                continue;
            }
            if (stopChars.contains(current()))
                break;
            result += current();
            ++m_pos;
        }
        return result;
    }

    // Parses a format item starting with '$'. Leaves the position untouched on failure.
    std::optional<SnippetTransform::FormatItem> parseFormatItem()
    {
        using FormatItem = SnippetTransform::FormatItem;
        const int start = m_pos;
        const auto fail = [this, start]() -> std::optional<FormatItem> {
            m_pos = start;
            return std::nullopt;
        };

        ++m_pos;
        FormatItem item;
        if (const std::optional<int> group = parseInt()) {
            item.kind = FormatItem::Group;
            item.group = *group;
            return item;
        }
        if (!consume(u'{'))
            return fail();
        const std::optional<int> group = parseInt();
        if (!group)
            return fail();
        item.group = *group;
        if (consume(u'}')) {
            item.kind = FormatItem::Group;
            return item;
        }
        if (!consume(u':'))
            return fail();

        const int modifierStart = m_pos;
        if (consume(u'/')) {
            static constexpr std::pair<QStringView, FormatItem::Kind> modifiers[]
                = {{u"upcase", FormatItem::Upcase},
                   {u"downcase", FormatItem::Downcase},
                   {u"capitalize", FormatItem::Capitalize},
                   {u"camelcase", FormatItem::Camelcase},
                   {u"pascalcase", FormatItem::Pascalcase}};
            const QString name = parseVariableName();
            for (const auto &[modifier, kind] : modifiers) {
                if (name == modifier && consume(u'}')) {
                    item.kind = kind;
                    return item;
                }
            }
            m_pos = modifierStart;
        }

        item.kind = FormatItem::Condition;
        if (consume(u'+')) {
            item.ifText = parseConditionText(u"}");
        } else if (consume(u'?')) {
            item.ifText = parseConditionText(u":}");
            if (!consume(u':'))
                return fail();
            item.elseText = parseConditionText(u"}");
        } else {
            consume(u'-');
            item.elseText = parseConditionText(u"}");
        }
        if (!consume(u'}'))
            return fail();
        return item;
    }

    void appendVariable(QList<Part> &parts,
                        const QString &name,
                        const std::optional<QList<Part>> &defaultParts,
                        const std::optional<SnippetTransform> &transform)
    {
        if (const std::optional<QString> value = m_resolveVariable ? m_resolveVariable(name)
                                                                   : std::nullopt) {
            const QString text = transform ? transform->apply(*value) : *value;
            if (!text.isEmpty())
                appendText(parts, text);
            else if (defaultParts)
                appendParts(parts, *defaultParts);
            return;
        }

        // Unknown variables become placeholders, indexed after all tabstops once those are known.
        int unknownIndex = m_unknownVariables.indexOf(name);
        if (unknownIndex < 0) {
            unknownIndex = m_unknownVariables.size();
            m_unknownVariables.append(name);
        }
        Part namePart;
        namePart.text = name;
        parts.append(createPlaceholder(-2 - unknownIndex, defaultParts.value_or(QList<Part>{namePart})));
    }

    void assignUnknownVariableIndexes(QList<Part> &parts)
    {
        if (m_unknownVariables.isEmpty())
            return;
        // Variables dropped together with a default or a construct that became text leave
        // no gap in the indexes.
        int maxIndex = 0;
        QList<int> usedUnknownIndexes;
        forEachPart(parts, [&maxIndex, &usedUnknownIndexes](Part &part) {
            maxIndex = qMax(maxIndex, part.variableIndex);
            if (part.variableIndex <= -2)
                usedUnknownIndexes.append(-2 - part.variableIndex);
        });
        Utils::sort(usedUnknownIndexes);
        usedUnknownIndexes.erase(std::unique(usedUnknownIndexes.begin(), usedUnknownIndexes.end()),
                                 usedUnknownIndexes.end());
        forEachPart(parts, [maxIndex, &usedUnknownIndexes](Part &part) {
            if (part.variableIndex <= -2) {
                part.variableIndex = maxIndex + 1
                                     + usedUnknownIndexes.indexOf(-2 - part.variableIndex);
            }
        });
    }

    // The first placeholder of an index with a value defines the text of all others.
    static void fillMirrors(QList<Part> &parts)
    {
        QHash<int, QList<Part>> candidates;
        forEachPart(parts, [&candidates](Part &part) {
            if (part.variableIndex >= 0 && !part.mangler)
                candidates[part.variableIndex].append(part);
        });

        QHash<int, QString> texts;
        QSet<int> resolving;
        // Chained mirrors like ${1:$2} ${2:$3} recurse without being nested themselves.
        int depth = 0;
        std::function<QString(int)> resolve;
        // Mirrors nested in a placeholder contribute the text they will be filled with.
        const std::function<QString(const Part &)> resolvedText = [&](const Part &part) {
            if (!part.nested.isEmpty()) {
                if (depth >= MaxNesting)
                    return QString();
                ++depth;
                const auto restoreDepth = qScopeGuard([&depth] { --depth; });
                QString result;
                for (const Part &nested : part.nested)
                    result += resolvedText(nested);
                return result;
            }
            if (part.variableIndex < 0 || !part.text.isEmpty())
                return part.text;
            const QString text = resolve(part.variableIndex);
            return part.mangler ? part.mangler->mangle(text) : text;
        };
        resolve = [&](int index) {
            if (const auto it = texts.constFind(index); it != texts.cend())
                return *it;
            if (resolving.contains(index) || depth >= MaxNesting)
                return QString();
            ++depth;
            const auto restoreDepth = qScopeGuard([&depth] { --depth; });
            resolving.insert(index);
            QString text;
            for (const Part &candidate : candidates.value(index)) {
                text = resolvedText(candidate);
                if (!text.isEmpty())
                    break;
            }
            resolving.remove(index);
            texts.insert(index, text);
            return text;
        };

        forEachPart(parts, [&](Part &part) {
            if (part.variableIndex < 0 || !part.text.isEmpty() || !part.nested.isEmpty())
                return;
            const QString text = resolve(part.variableIndex);
            if (part.mangler) {
                part.text = part.mangler->mangle(text);
                part.unmangledText = text;
            } else {
                part.text = text;
            }
        });
    }

    const QString m_input;
    const SnippetVariableResolver m_resolveVariable;
    int m_pos = 0;
    int m_depth = 0;
    QStringList m_unknownVariables;
    QSet<int> m_failedDollars;
};

SnippetParseResult parseSnippet(const QString &snippet,
                                const SnippetVariableResolver &resolveVariable)
{
    return LspSnippetParser(snippet, resolveVariable).parse();
}

static std::optional<QString> projectVariable(const QString &name, const FilePath &filePath)
{
    if (filePath.isEmpty())
        return std::nullopt;
    const Project *project = ProjectManager::projectForFile(filePath);
    if (name == "RELATIVE_FILEPATH") {
        if (project && filePath.isChildOf(project->projectDirectory()))
            return filePath.relativeChildPath(project->projectDirectory()).toUserOutput();
        return filePath.toUserOutput();
    }
    if (!project)
        return std::nullopt;
    if (name == "WORKSPACE_NAME")
        return project->displayName();
    return project->projectDirectory().toUserOutput();
}

static std::optional<QString> dateVariable(const QString &name)
{
    static const QHash<QString, QString> formats{{"CURRENT_YEAR", "yyyy"},
                                                 {"CURRENT_YEAR_SHORT", "yy"},
                                                 {"CURRENT_MONTH", "MM"},
                                                 {"CURRENT_MONTH_NAME", "MMMM"},
                                                 {"CURRENT_MONTH_NAME_SHORT", "MMM"},
                                                 {"CURRENT_DATE", "dd"},
                                                 {"CURRENT_DAY_NAME", "dddd"},
                                                 {"CURRENT_DAY_NAME_SHORT", "ddd"},
                                                 {"CURRENT_HOUR", "HH"},
                                                 {"CURRENT_MINUTE", "mm"},
                                                 {"CURRENT_SECOND", "ss"}};
    const QDateTime now = QDateTime::currentDateTime();
    if (const auto it = formats.constFind(name); it != formats.cend())
        return QLocale::c().toString(now, *it);
    if (name == "CURRENT_SECONDS_UNIX")
        return QString::number(now.toSecsSinceEpoch());
    if (name == "CURRENT_TIMEZONE_OFFSET") {
        const int offset = now.offsetFromUtc();
        return QString("%1%2:%3")
            .arg(offset < 0 ? QChar(u'-') : QChar(u'+'))
            .arg(qAbs(offset) / 3600, 2, 10, QChar(u'0'))
            .arg(qAbs(offset) % 3600 / 60, 2, 10, QChar(u'0'));
    }
    return std::nullopt;
}

SnippetVariableResolver snippetVariableResolver(TextEditorWidget *editorWidget)
{
    QTC_ASSERT(editorWidget, return {});

    // Values depending on the cursor or the document are taken before the snippet replaces
    // any text, the others are only looked up when a snippet uses them.
    QHash<QString, QString> values;
    const QTextCursor cursor = editorWidget->textCursor();
    values.insert("TM_SELECTED_TEXT",
                  cursor.selectedText().replace(QChar::ParagraphSeparator, u'\n'));
    values.insert("TM_CURRENT_LINE", cursor.block().text());
    QTextCursor wordCursor = cursor;
    wordCursor.select(QTextCursor::WordUnderCursor);
    values.insert("TM_CURRENT_WORD", wordCursor.selectedText());
    values.insert("TM_LINE_INDEX", QString::number(cursor.blockNumber()));
    values.insert("TM_LINE_NUMBER", QString::number(cursor.blockNumber() + 1));
    values.insert("CURSOR_INDEX", "0");
    values.insert("CURSOR_NUMBER", "1");

    const FilePath filePath = editorWidget->textDocument()->filePath();
    if (!filePath.isEmpty()) {
        values.insert("TM_FILENAME", filePath.fileName());
        values.insert("TM_FILENAME_BASE", filePath.completeBaseName());
        values.insert("TM_DIRECTORY", filePath.parentDir().toUserOutput());
        values.insert("TM_FILEPATH", filePath.toUserOutput());
    }

    const CommentDefinition comment = editorWidget->commentDefinition();
    values.insert("BLOCK_COMMENT_START", comment.multiLineStart);
    values.insert("BLOCK_COMMENT_END", comment.multiLineEnd);
    values.insert("LINE_COMMENT", comment.singleLine);

    return [values, filePath](const QString &name) -> std::optional<QString> {
        if (const auto it = values.constFind(name); it != values.cend())
            return *it;
        if (name == "CLIPBOARD")
            return QGuiApplication::clipboard()->text();
        if (name == "WORKSPACE_NAME" || name == "WORKSPACE_FOLDER" || name == "RELATIVE_FILEPATH")
            return projectVariable(name, filePath);
        if (name.startsWith("CURRENT_"))
            return dateVariable(name);
        if (name == "RANDOM")
            return QString("%1").arg(QRandomGenerator::global()->bounded(1000000), 6, 10, QChar(u'0'));
        if (name == "RANDOM_HEX")
            return QString("%1").arg(QRandomGenerator::global()->bounded(0x1000000), 6, 16, QChar(u'0'));
        if (name == "UUID")
            return QUuid::createUuid().toString(QUuid::WithoutBraces);
        return std::nullopt;
    };
}

SnippetParser snippetParser(TextEditorWidget *editorWidget)
{
    return [resolveVariable = snippetVariableResolver(editorWidget)](const QString &snippet) {
        return parseSnippet(snippet, resolveVariable);
    };
}

} // namespace LanguageClient

#ifdef WITH_TESTS

const char NOMANGLER_ID[] = "TextEditor::NoMangler";

namespace LanguageClient {

struct SnippetPart
{
    SnippetPart() = default;
    explicit SnippetPart(const QString &text,
                         int index = -1,
                         const Utils::Id &manglerId = NOMANGLER_ID,
                         const QList<SnippetPart> &nested = {})
        : text(text)
        , variableIndex(index)
        , manglerId(manglerId)
        , nested(nested)
    {}
    QString text;
    int variableIndex = -1; // if variable index is >= 0 the text is interpreted as a variable
    Utils::Id manglerId;
    QList<SnippetPart> nested;
    QStringList choices;
};

} // namespace LanguageClient

Q_DECLARE_METATYPE(LanguageClient::SnippetPart);

namespace LanguageClient {

using Parts = QList<SnippetPart>;
using Variables = QMap<QString, QString>;

static SnippetPart nestedPart(int index, const Parts &nested)
{
    return SnippetPart({}, index, NOMANGLER_ID, nested);
}

static SnippetPart choicePart(int index, const QStringList &choices)
{
    SnippetPart part(choices.first(), index);
    part.choices = choices;
    return part;
}

static SnippetVariableResolver resolverFor(const Variables &variables)
{
    return [variables](const QString &name) -> std::optional<QString> {
        if (const auto it = variables.constFind(name); it != variables.cend())
            return *it;
        return std::nullopt;
    };
}

static SnippetParser plainSnippetParser()
{
    return [](const QString &snippet) { return parseSnippet(snippet); };
}

static void compareParts(const QList<ParsedSnippet::Part> &actual, const Parts &expected)
{
    QCOMPARE(actual.size(), expected.size());
    for (int i = 0; i < expected.size(); ++i) {
        const ParsedSnippet::Part &actualPart = actual.at(i);
        const SnippetPart &expectedPart = expected.at(i);
        QCOMPARE(actualPart.text, expectedPart.text);
        QCOMPARE(actualPart.variableIndex, expectedPart.variableIndex);
        QCOMPARE(actualPart.finalPart, expectedPart.variableIndex == 0);
        const Utils::Id manglerId = actualPart.mangler ? actualPart.mangler->id()
                                                       : Utils::Id(NOMANGLER_ID);
        QCOMPARE(manglerId, expectedPart.manglerId);
        QCOMPARE(actualPart.choices, expectedPart.choices);
        compareParts(actualPart.nested, expectedPart.nested);
        if (QTest::currentTestFailed())
            return;
    }
}

static BaseTextEditor *openTextEditor()
{
    QString title("snippet.txt");
    return qobject_cast<BaseTextEditor *>(
        Core::EditorManager::openEditorWithContents(Core::Constants::K_DEFAULT_TEXT_EDITOR_ID,
                                                    &title,
                                                    {}));
}

static GenericProposalWidget *visibleProposalWidget()
{
    for (QWidget *widget : QApplication::allWidgets()) {
        if (auto proposalWidget = qobject_cast<GenericProposalWidget *>(widget)) {
            if (proposalWidget->isVisible())
                return proposalWidget;
        }
    }
    return nullptr;
}

class CompletionItemsProcessor final : public IAssistProcessor
{
public:
    explicit CompletionItemsProcessor(const QList<LanguageServerProtocol::CompletionItem> &items)
        : m_items(items)
    {}

    IAssistProposal *perform() final
    {
        const QList<AssistProposalItemInterface *> items
            = Utils::transform(m_items, [](const LanguageServerProtocol::CompletionItem &item) {
                  return static_cast<AssistProposalItemInterface *>(
                      new LanguageClientCompletionItem(item));
              });
        return new GenericProposal(interface()->position(), items);
    }

private:
    const QList<LanguageServerProtocol::CompletionItem> m_items;
};

class CompletionItemsProvider final : public IAssistProvider
{
public:
    explicit CompletionItemsProvider(const QList<LanguageServerProtocol::CompletionItem> &items)
        : m_items(items)
    {}

    IAssistProcessor *createProcessor(const AssistInterface *) const final
    {
        return new CompletionItemsProcessor(m_items);
    }

private:
    const QList<LanguageServerProtocol::CompletionItem> m_items;
};

class SnippetParsingTest final : public QObject
{
    Q_OBJECT

private slots:
    void testSnippetParsing_data();
    void testSnippetParsing();
    void testSnippetTransform_data();
    void testSnippetTransform();
    void testSnippetLongMirrorChain();
    void testSnippetNestedTabOrder();
    void testSnippetTabOrderWithGaps();
    void testSnippetTransformedMirror();
    void testSnippetEditMangledOccurrence();
    void testSnippetChoices();
    void testSnippetChoicesFromCompletion();
    void testSnippetRepeatedFinalTabstop();
    void testSnippetNestedMirror();
    void testSnippetMirrorOfNestedTabstop();
    void testSnippetAdjacentPlaceholders();
    void testSnippetPlaceholderWithSameRangeAsNested();
    void testSnippetVariables();
};

void SnippetParsingTest::testSnippetParsing_data()
{
    QTest::addColumn<QString>("input");
    QTest::addColumn<Variables>("variables");
    QTest::addColumn<Parts>("parts");

    const Variables noVariables;
    const Variables fileVariables{{"TM_FILENAME", "main.cpp"}, {"TM_SELECTED_TEXT", ""}};
    const Utils::Id transform(TRANSFORMMANGLER_ID);

    QTest::newRow("no input") << QString() << noVariables << Parts();
    QTest::newRow("empty input") << QString("") << noVariables << Parts();

    QTest::newRow("empty tabstop") << QString("$1") << noVariables << Parts{SnippetPart("", 1)};
    QTest::newRow("empty tabstop with braces")
        << QString("${1}") << noVariables << Parts{SnippetPart("", 1)};
    QTest::newRow("double tabstop")
        << QString("$1$1") << noVariables << Parts{SnippetPart("", 1), SnippetPart("", 1)};
    QTest::newRow("different tabstop")
        << QString("$1$2") << noVariables << Parts{SnippetPart("", 1), SnippetPart("", 2)};
    QTest::newRow("final tabstop")
        << QString("foo$0") << noVariables << Parts{SnippetPart("foo"), SnippetPart("", 0)};
    QTest::newRow("multi digit tabstop")
        << QString("$12") << noVariables << Parts{SnippetPart("", 12)};
    QTest::newRow("largest tabstop")
        << QString("$9999") << noVariables << Parts{SnippetPart("", 9999)};
    QTest::newRow("too large tabstop")
        << QString("$10000") << noVariables << Parts{SnippetPart("$10000")};
    QTest::newRow("too large placeholder")
        << QString("${2147483648:a}") << noVariables << Parts{SnippetPart("${2147483648:a}")};
    QTest::newRow("double dollar")
        << QString("$$1") << noVariables << Parts{SnippetPart("$"), SnippetPart("", 1)};
    QTest::newRow("lonely dollar") << QString("a$") << noVariables << Parts{SnippetPart("a$")};
    QTest::newRow("dollar before space")
        << QString("$ 1") << noVariables << Parts{SnippetPart("$ 1")};
    QTest::newRow("escaped tabstop")
        << QString("\\$1") << noVariables << Parts{SnippetPart("$1")};
    QTest::newRow("escaped double tabstop")
        << QString("\\$$1") << noVariables << Parts{SnippetPart("$"), SnippetPart("", 1)};
    QTest::newRow("escaped closing brace")
        << QString("\\}") << noVariables << Parts{SnippetPart("}")};
    QTest::newRow("escaped backslash")
        << QString("\\\\$1") << noVariables << Parts{SnippetPart("\\"), SnippetPart("", 1)};
    QTest::newRow("backslash without escape")
        << QString("a\\nb\\") << noVariables << Parts{SnippetPart("a\\nb\\")};
    QTest::newRow("unescaped closing brace")
        << QString("}") << noVariables << Parts{SnippetPart("}")};

    QTest::newRow("placeholder")
        << QString("${1:foo}") << noVariables << Parts{SnippetPart("foo", 1)};
    QTest::newRow("placeholder with text")
        << QString("text${1:foo}text") << noVariables
        << Parts{SnippetPart("text"), SnippetPart("foo", 1), SnippetPart("text")};
    QTest::newRow("2 placeholder") << QString("${1:foo}${2:bar}") << noVariables
                                   << Parts{SnippetPart("foo", 1), SnippetPart("bar", 2)};
    QTest::newRow("2 placeholder same tabstop")
        << QString("${1:foo}${1:bar}") << noVariables
        << Parts{SnippetPart("foo", 1), SnippetPart("bar", 1)};
    QTest::newRow("placeholder with escaped brace")
        << QString("${1:a\\}b}") << noVariables << Parts{SnippetPart("a}b", 1)};
    QTest::newRow("final placeholder")
        << QString("${0:foo}") << noVariables << Parts{SnippetPart("foo", 0)};
    QTest::newRow("unterminated placeholder")
        << QString("${1:foo") << noVariables << Parts{SnippetPart("${1:foo")};
    QTest::newRow("many unterminated placeholders")
        << QString("${1:").repeated(40) + "x" << noVariables
        << Parts{SnippetPart(QString("${1:").repeated(40) + "x")};
    QTest::newRow("deeply nested unterminated placeholders")
        << QString("${1:").repeated(1000) + "x" << noVariables
        << Parts{SnippetPart(QString("${1:").repeated(1000) + "x")};
    QTest::newRow("non-ascii digits")
        << QString("$") + QChar(0x663) + " ${" + QChar(0xff13) + ":x}" << noVariables
        << Parts{SnippetPart(QString("$") + QChar(0x663) + " ${" + QChar(0xff13) + ":x}")};
    QTest::newRow("many unterminated variable placeholders")
        << QString("a${1:b ${FOO:").repeated(20) << noVariables
        << Parts{SnippetPart(QString("a${1:b ${FOO:").repeated(20))};
    QTest::newRow("invalid placeholder")
        << QString("${1;foo}") << noVariables << Parts{SnippetPart("${1;foo}")};

    QTest::newRow("nested placeholder")
        << QString("${1:a ${2:b} c}") << noVariables
        << Parts{nestedPart(1, {SnippetPart("a "), SnippetPart("b", 2), SnippetPart(" c")})};
    QTest::newRow("nested tabstop")
        << QString("${1:a$2}") << noVariables
        << Parts{nestedPart(1, {SnippetPart("a"), SnippetPart("", 2)})};
    QTest::newRow("double nested placeholder")
        << QString("${1:x${2:y${3:z}}}") << noVariables
        << Parts{nestedPart(1,
                            {SnippetPart("x"),
                             nestedPart(2, {SnippetPart("y"), SnippetPart("z", 3)})})};

    QTest::newRow("mirror") << QString("${1:foo} $1") << noVariables
                            << Parts{SnippetPart("foo", 1), SnippetPart(" "), SnippetPart("foo", 1)};
    QTest::newRow("mirror of placeholder with nested mirror")
        << QString("${1:a $2} ${2:b} $1") << noVariables
        << Parts{nestedPart(1, {SnippetPart("a "), SnippetPart("b", 2)}),
                 SnippetPart(" "),
                 SnippetPart("b", 2),
                 SnippetPart(" "),
                 SnippetPart("a b", 1)};
    QTest::newRow("transform of placeholder with nested mirror")
        << QString("${1:a $2} ${2:b} ${1/(.*)/${1:/upcase}/}") << noVariables
        << Parts{nestedPart(1, {SnippetPart("a "), SnippetPart("b", 2)}),
                 SnippetPart(" "),
                 SnippetPart("b", 2),
                 SnippetPart(" "),
                 SnippetPart("A B", 1, transform)};
    QTest::newRow("mirror before placeholder")
        << QString("$1 ${1:foo}") << noVariables
        << Parts{SnippetPart("foo", 1), SnippetPart(" "), SnippetPart("foo", 1)};

    QTest::newRow("choice") << QString("${1|one,two,three|}") << noVariables
                            << Parts{choicePart(1, {"one", "two", "three"})};
    QTest::newRow("choice with escapes")
        << QString("${1|a\\,b,c\\|d,e\\\\|}") << noVariables
        << Parts{choicePart(1, {"a,b", "c|d", "e\\"})};
    QTest::newRow("choice with dollar")
        << QString("${1|$a,}b|}") << noVariables << Parts{choicePart(1, {"$a", "}b"})};
    QTest::newRow("unterminated choice")
        << QString("${1|a,b}") << noVariables << Parts{SnippetPart("${1|a,b}")};

    QTest::newRow("variable") << QString("$TM_FILENAME") << fileVariables
                              << Parts{SnippetPart("main.cpp")};
    QTest::newRow("variable with braces") << QString("a${TM_FILENAME}b") << fileVariables
                                          << Parts{SnippetPart("amain.cppb")};
    QTest::newRow("variable with unused default")
        << QString("${TM_FILENAME:foo}") << fileVariables << Parts{SnippetPart("main.cpp")};
    QTest::newRow("empty variable") << QString("[$TM_SELECTED_TEXT]") << fileVariables
                                    << Parts{SnippetPart("[]")};
    QTest::newRow("empty variable with default")
        << QString("${TM_SELECTED_TEXT:foo}") << fileVariables << Parts{SnippetPart("foo")};
    QTest::newRow("empty variable with placeholder default")
        << QString("${TM_SELECTED_TEXT:${1:foo}}") << fileVariables
        << Parts{SnippetPart("foo", 1)};
    QTest::newRow("unknown variable")
        << QString("$FOO") << noVariables << Parts{SnippetPart("FOO", 1)};
    QTest::newRow("unknown variable in unused default")
        << QString("$1 ${TM_FILENAME:$FOO} $BAR") << fileVariables
        << Parts{SnippetPart("", 1), SnippetPart(" main.cpp "), SnippetPart("BAR", 2)};
    QTest::newRow("unknown variables after tabstops")
        << QString("${2:a} $FOO $BAR $FOO") << noVariables
        << Parts{SnippetPart("a", 2),
                 SnippetPart(" "),
                 SnippetPart("FOO", 3),
                 SnippetPart(" "),
                 SnippetPart("BAR", 4),
                 SnippetPart(" "),
                 SnippetPart("FOO", 3)};
    QTest::newRow("unknown variable with default")
        << QString("${FOO:bar}") << noVariables << Parts{SnippetPart("bar", 1)};
    QTest::newRow("variable transform")
        << QString("${TM_FILENAME/(.*)\\..+$/$1/}") << fileVariables << Parts{SnippetPart("main")};
    QTest::newRow("variable transform upcase")
        << QString("${TM_FILENAME/(.*)/${1:/upcase}/}") << fileVariables
        << Parts{SnippetPart("MAIN.CPP")};

    QTest::newRow("tabstop transform")
        << QString("${1:foo} ${1/(.*)/${1:/upcase}/}") << noVariables
        << Parts{SnippetPart("foo", 1), SnippetPart(" "), SnippetPart("FOO", 1, transform)};
    QTest::newRow("invalid regex")
        << QString("${1/(/x/}") << noVariables << Parts{SnippetPart("${1/(/x/}")};
    QTest::newRow("unterminated transform")
        << QString("${1/a/b}") << noVariables << Parts{SnippetPart("${1/a/b}")};
}

void SnippetParsingTest::testSnippetParsing()
{
    QFETCH(QString, input);
    QFETCH(Variables, variables);
    QFETCH(Parts, parts);

    SnippetParseResult result = LanguageClient::parseSnippet(input, resolverFor(variables));
    const auto snippet = std::get_if<ParsedSnippet>(&result);
    QVERIFY(snippet);
    compareParts(snippet->parts, parts);
}

void SnippetParsingTest::testSnippetTransform_data()
{
    QTest::addColumn<QString>("transform");
    QTest::addColumn<QString>("value");
    QTest::addColumn<QString>("expected");

    QTest::newRow("groups") << QString("/(\\w+)-(\\w+)/$2-$1/") << QString("ab-cd")
                            << QString("cd-ab");
    QTest::newRow("group with braces") << QString("/(a)/${1}x/") << QString("abc")
                                       << QString("axbc");
    QTest::newRow("whole match") << QString("/b/[$0]/") << QString("abc") << QString("a[b]c");
    QTest::newRow("first match only") << QString("/a/x/") << QString("aaa") << QString("xaa");
    QTest::newRow("global") << QString("/a/x/g") << QString("aaa") << QString("xxx");
    QTest::newRow("case insensitive") << QString("/A/x/gi") << QString("aAa") << QString("xxx");
    QTest::newRow("multiline") << QString("/^b/x/gm") << QString("a\nb") << QString("a\nx");
    QTest::newRow("dot matches newline") << QString("/a.b/x/s") << QString("a\nb")
                                         << QString("x");
    QTest::newRow("no match") << QString("/z/x/") << QString("abc") << QString("abc");
    QTest::newRow("escaped slash in regex") << QString("/a\\/b/x/") << QString("a/b")
                                            << QString("x");
    QTest::newRow("regex escape") << QString("/a\\.b/x/") << QString("a.b") << QString("x");
    QTest::newRow("escaped dollar in format") << QString("/a/\\$1/") << QString("a")
                                              << QString("$1");
    QTest::newRow("escaped slash in format") << QString("/a/\\//") << QString("a")
                                             << QString("/");
    QTest::newRow("upcase") << QString("/(.*)/${1:/upcase}/") << QString("abc")
                            << QString("ABC");
    QTest::newRow("downcase") << QString("/(.*)/${1:/downcase}/") << QString("ABC")
                              << QString("abc");
    QTest::newRow("capitalize") << QString("/(.*)/${1:/capitalize}/") << QString("abc def")
                                << QString("Abc def");
    QTest::newRow("camelcase") << QString("/(.*)/${1:/camelcase}/") << QString("Foo_bar-baz")
                               << QString("fooBarBaz");
    QTest::newRow("pascalcase") << QString("/(.*)/${1:/pascalcase}/") << QString("foo_bar-baz")
                                << QString("FooBarBaz");
    QTest::newRow("if matched") << QString("/(a)?b/${1:+yes}/") << QString("ab")
                                << QString("yes");
    QTest::newRow("if not matched") << QString("/(a)?b/${1:+yes}/") << QString("cb")
                                    << QString("c");
    QTest::newRow("if else matched") << QString("/(a)?b/${1:?yes:no}/") << QString("ab")
                                     << QString("yes");
    QTest::newRow("if else not matched") << QString("/(a)?b/${1:?yes:no}/") << QString("b")
                                         << QString("no");
    QTest::newRow("escaped colon in if") << QString("/(a)?b/${1:?y\\:s:no}/") << QString("ab")
                                         << QString("y:s");
    QTest::newRow("else matched") << QString("/(a)?b/${1:-no}/") << QString("ab")
                                  << QString("a");
    QTest::newRow("else not matched") << QString("/(a)?b/${1:-no}/") << QString("b")
                                      << QString("no");
    QTest::newRow("plain else") << QString("/(a)?b/${1:no}/") << QString("b") << QString("no");
    QTest::newRow("invalid format item") << QString("/a/$x/") << QString("a") << QString("$x");
}

void SnippetParsingTest::testSnippetTransform()
{
    QFETCH(QString, transform);
    QFETCH(QString, value);
    QFETCH(QString, expected);

    const QString input = "${VALUE" + transform + "}";
    SnippetParseResult result = parseSnippet(input, resolverFor({{"VALUE", value}}));
    const auto snippet = std::get_if<ParsedSnippet>(&result);
    QVERIFY(snippet);
    QString text;
    for (const ParsedSnippet::Part &part : snippet->parts) {
        QCOMPARE(part.variableIndex, -1);
        text += part.text;
    }
    QCOMPARE(text, expected);
}

void SnippetParsingTest::testSnippetLongMirrorChain()
{
    const int count = 1000;
    QString input;
    for (int i = 1; i <= count; ++i)
        input += QString("${%1:$%2} ").arg(i).arg(i + 1);
    const SnippetParseResult result = parseSnippet(input);
    QVERIFY(std::holds_alternative<ParsedSnippet>(result));
    const QList<ParsedSnippet::Part> parts = std::get<ParsedSnippet>(result).parts;
    QCOMPARE(parts.size(), 2 * count);
    QCOMPARE(parts.first().variableIndex, 1);
}

void SnippetParsingTest::testSnippetNestedTabOrder()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0, "f(${2:x}, ${1:a, ${3:b}})$0", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("f(x, a, b)"));
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a, b"));

    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("x"));

    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("b"));
    QTest::keyClicks(editorWidget, "c");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("f(x, a, c)"));

    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->position(), editorWidget->textDocument()->plainText().size());

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetTabOrderWithGaps()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0, "${1:a} ${3:b} ${7:c};$0", plainSnippetParser());
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("b"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("c"));
    QTest::keyClick(editorWidget, Qt::Key_Backtab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("b"));
    QTest::keyClick(editorWidget, Qt::Key_Backtab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a"));
    QTest::keyClick(editorWidget, Qt::Key_Backtab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("c"));

    // A placeholder ending where the final tabstop is does not finish the snippet.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:foo}$0 $1", plainSnippetParser());
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("foo"));
    QTest::keyClicks(editorWidget, "bar");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("bar bar"));

    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:a} ${2:b}$0 $2", plainSnippetParser());
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("b"));
    QTest::keyClicks(editorWidget, "c");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a c c"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetTransformedMirror()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0,
                                    "${1:foo} ${1/(.*)/<${1:/upcase}>/}",
                                    plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("foo <FOO>"));

    QTest::keyClicks(editorWidget, "bar");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("bar <BAR>"));

    // Accepting the snippet must not apply the transformation a second time.
    QTest::keyClick(editorWidget, Qt::Key_Escape);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("bar <BAR>"));

    // Accepting after an undo transforms the restored value.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0,
                                    "${1:foo} ${1/(.*)/<${1:/upcase}>/}",
                                    plainSnippetParser());
    QTest::keyClicks(editorWidget, "bar");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("bar <BAR>"));
    editorWidget->undo();
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("ba <BA>"));
    QTest::keyClick(editorWidget, Qt::Key_Escape);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("ba <BA>"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetEditMangledOccurrence()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0,
                                    "${1/(.*)/get${1:/capitalize}/} ${1:name}",
                                    plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("getName name"));
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("name"));

    QTest::keyClicks(editorWidget, "foo");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("getFoo foo"));

    // The text of the transformed occurrence is not the value of the tabstop.
    QTextCursor cursor = editorWidget->textCursor();
    cursor.setPosition(3);
    editorWidget->setTextCursor(cursor);
    QTest::keyClicks(editorWidget, "x");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("getxFoo foo"));

    QTest::keyClick(editorWidget, Qt::Key_Escape);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("getFoo foo"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetChoices()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();
    editorWidget->setFocus();

    editorWidget->insertCodeSnippet(0, "${1|one,two,three|} $1", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("one one"));
    QTRY_VERIFY(visibleProposalWidget());
    auto list = visibleProposalWidget()->findChild<QAbstractItemView *>();
    QVERIFY(list);

    QTest::keyClick(list, Qt::Key_Down);
    QTest::keyClick(list, Qt::Key_Return);
    QTRY_COMPARE(editorWidget->textDocument()->plainText(), QString("two two"));
    QVERIFY(!visibleProposalWidget());

    // Choices sharing a prefix must not get it appended to the placeholder.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1|public,private,protected|} $1", plainSnippetParser());
    QTRY_VERIFY(visibleProposalWidget());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("public public"));
    list = visibleProposalWidget()->findChild<QAbstractItemView *>();
    QVERIFY(list);

    QTest::keyClick(list, Qt::Key_Down);
    QTest::keyClick(list, Qt::Key_Return);
    QTRY_COMPARE(editorWidget->textDocument()->plainText(), QString("private private"));

    // A mirror before the placeholder offers its choices.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "$1 ${1|a,b|}", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a a"));
    QTRY_VERIFY(visibleProposalWidget());
    list = visibleProposalWidget()->findChild<QAbstractItemView *>();
    QVERIFY(list);
    QTest::keyClick(list, Qt::Key_Down);
    QTest::keyClick(list, Qt::Key_Return);
    QTRY_COMPARE(editorWidget->textDocument()->plainText(), QString("b b"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetChoicesFromCompletion()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();
    editorWidget->setFocus();

    CompletionItemsProvider provider(
        {LanguageServerProtocol::CompletionItem()
             .label("choice")
             .insertText("${1|one,two|}")
             .insertTextFormat(LanguageServerProtocol::InsertTextFormat::Snippet),
         LanguageServerProtocol::CompletionItem().label("other")});
    editorWidget->invokeAssist(Completion, &provider);
    QTRY_VERIFY(visibleProposalWidget());
    QTest::keyClick(visibleProposalWidget()->findChild<QAbstractItemView *>(), Qt::Key_Return);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("one"));

    // The popup of the completion is gone, the one for the choices shows up afterwards.
    QTRY_VERIFY(visibleProposalWidget());
    auto list = visibleProposalWidget()->findChild<QAbstractItemView *>();
    QVERIFY(list);
    QCOMPARE(list->model()->rowCount(), 2);
    QTest::keyClick(list, Qt::Key_Down);
    QTest::keyClick(list, Qt::Key_Return);
    QTRY_COMPARE(editorWidget->textDocument()->plainText(), QString("two"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetNestedMirror()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0,
                                    "${1:a ${2:b}} $1 ${1/(.*)/${1:/upcase}/}",
                                    plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a b a b A B"));
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a b"));

    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("b"));
    QTest::keyClicks(editorWidget, "c");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a c a c A C"));

    QTest::keyClick(editorWidget, Qt::Key_Escape);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a c a c A C"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetMirrorOfNestedTabstop()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0, "${1:a $2} ${2:b} $1", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a b b a b"));
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a b"));

    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectionStart(), 4);
    QTest::keyClicks(editorWidget, "c");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a c c a c"));

    QTest::keyClick(editorWidget, Qt::Key_Escape);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a c c a c"));

    // Overwriting the placeholder drops the tabstop nested in it.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:a $2} ${2:b} $1", plainSnippetParser());
    QTest::keyClicks(editorWidget, "x");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("x b x"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("b"));
    QTest::keyClicks(editorWidget, "c");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("x c x"));

    // Typing in the placeholder outside the nested one keeps the nested one.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:foo ${2:bar}} $2", plainSnippetParser());
    QTest::keyClick(editorWidget, Qt::Key_Left);
    QTest::keyClicks(editorWidget, "x");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("xfoo bar bar"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectionStart(), 5);
    QTest::keyClicks(editorWidget, "q");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("xfoo q q"));

    // Deleting the text around the nested placeholder keeps it as well.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:foo ${2:bar}} $2", plainSnippetParser());
    QTest::keyClick(editorWidget, Qt::Key_Left);
    for (int i = 0; i < 4; ++i)
        QTest::keyClick(editorWidget, Qt::Key_Right);
    for (int i = 0; i < 4; ++i)
        QTest::keyClick(editorWidget, Qt::Key_Backspace);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("bar bar"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QTest::keyClicks(editorWidget, "q");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("q q"));

    // Also with a mirror of the placeholder, which is rewritten on every edit.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:ab ${2:c}} $1", plainSnippetParser());
    QTest::keyClick(editorWidget, Qt::Key_Left);
    QTest::keyClick(editorWidget, Qt::Key_Right);
    QTest::keyClick(editorWidget, Qt::Key_Right);
    QTest::keyClick(editorWidget, Qt::Key_Backspace);
    QTest::keyClick(editorWidget, Qt::Key_Backspace);
    QCOMPARE(editorWidget->textDocument()->plainText(), QString(" c  c"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("c"));

    // A placeholder is updated again when a mirror in it changes later on.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${2:${1:a} $3} ${3:$1 x} $2", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a a x a x a a x"));
    QCOMPARE(editorWidget->textCursor().selectionStart(), 0);
    QTest::keyClicks(editorWidget, "z");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("z z x z x z z x"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetAdjacentPlaceholders()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0, "${1:a}${2:b} $2", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("ab b"));
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a"));

    QTest::keyClicks(editorWidget, "x");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("xb b"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetPlaceholderWithSameRangeAsNested()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    editorWidget->insertCodeSnippet(0, "${1:foo} ${2:$1};$0", plainSnippetParser());
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("foo foo;"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectionStart(), 4);
    QTest::keyClicks(editorWidget, "bar");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("foo bar;"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->position(), editorWidget->textDocument()->plainText().size());

    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:${2:foo}} ${3:bar}", plainSnippetParser());
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("foo"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("foo"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("bar"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetVariables()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath filePath = FilePath::fromString(dir.path()) / "snippet.toml";
    QVERIFY(filePath.writeFileContents("first line\nsecond line\n"));
    auto editor = qobject_cast<BaseTextEditor *>(
        Core::EditorManager::openEditor(filePath, Core::Constants::K_DEFAULT_TEXT_EDITOR_ID));
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();
    QTRY_COMPARE(editorWidget->commentDefinition().singleLine, QString("#"));

    QTextCursor cursor = editorWidget->textCursor();
    cursor.setPosition(6);
    cursor.setPosition(17, QTextCursor::KeepAnchor);
    editorWidget->setTextCursor(cursor);
    const SnippetVariableResolver resolve = snippetVariableResolver(editorWidget);
    const auto value = [&resolve](const QString &name) {
        return resolve(name).value_or("<unset>");
    };
    QCOMPARE(value("TM_SELECTED_TEXT"), QString("line\nsecond"));
    QCOMPARE(value("TM_LINE_NUMBER"), QString("2"));
    QCOMPARE(value("TM_LINE_INDEX"), QString("1"));
    QCOMPARE(value("TM_FILENAME"), QString("snippet.toml"));
    QCOMPARE(value("TM_FILENAME_BASE"), QString("snippet"));
    QCOMPARE(value("LINE_COMMENT"), QString("#"));
    QCOMPARE(value("RELATIVE_FILEPATH"), filePath.toUserOutput());
    QCOMPARE(value("UNKNOWN"), QString("<unset>"));
    const QString offset = value("CURRENT_TIMEZONE_OFFSET");
    QVERIFY2(QRegularExpression("^[+-]\\d\\d:\\d\\d$").match(offset).hasMatch(),
             qPrintable(offset));

    // The values are taken before the snippet replaces the typed prefix.
    cursor.setPosition(14);
    editorWidget->setTextCursor(cursor);
    editorWidget->insertCodeSnippet(11,
                                    "[$TM_CURRENT_WORD|$TM_LINE_NUMBER|$TM_CURRENT_LINE]",
                                    snippetParser(editorWidget));
    QCOMPARE(editorWidget->textDocument()->plainText(),
             QString("first line\n[second|2|second line]ond line\n"));

    Core::EditorManager::closeEditors({editor}, false);
}

void SnippetParsingTest::testSnippetRepeatedFinalTabstop()
{
    BaseTextEditor *editor = openTextEditor();
    QVERIFY(editor);
    TextEditorWidget *editorWidget = editor->editorWidget();

    // rust-analyzer's "ppd" snippet: the cursor goes to both $0 at once.
    editorWidget->insertCodeSnippet(0, "eprintln!(\"$0 = {:#?}\", $0);", plainSnippetParser());
    QCOMPARE(editorWidget->multiTextCursor().cursorCount(), 2);
    QTest::keyClicks(editorWidget, "foo");
    QCOMPARE(editorWidget->textDocument()->plainText(),
             QString("eprintln!(\"foo = {:#?}\", foo);"));

    // Reached by Tab after another tabstop.
    editorWidget->selectAll();
    QTest::keyClick(editorWidget, Qt::Key_Delete);
    editorWidget->insertCodeSnippet(0, "${1:a} [$0] [$0]", plainSnippetParser());
    QCOMPARE(editorWidget->textCursor().selectedText(), QString("a"));
    QTest::keyClick(editorWidget, Qt::Key_Tab);
    QCOMPARE(editorWidget->multiTextCursor().cursorCount(), 2);
    QTest::keyClicks(editorWidget, "x");
    QCOMPARE(editorWidget->textDocument()->plainText(), QString("a [x] [x]"));

    Core::EditorManager::closeEditors({editor}, false);
}

QObject *createSnippetParsingTest()
{
    return new SnippetParsingTest;
}

} // namespace LanguageClient

#include "snippet.moc"

#endif
