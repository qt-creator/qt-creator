// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "filesearch.h"

#include "algorithm.h"
#include "async.h"
#include "mimeutils.h"
#include "mimetypes2/mimedatabase.h"
#include "qtcassert.h"
#include "stringutils.h"
#include "utilstr.h"

#include <QDir>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStack>
#include <QTimer>

#include <algorithm>

static Q_LOGGING_CATEGORY(searchLog, "qtc.utils.filesearch", QtWarningMsg)

namespace Utils {

const int MAX_LINE_SIZE = 400;

static QString clippedText(const QString &text, int maxLength)
{
    if (text.size() > maxLength)
        return text.left(maxLength) + QChar(0x2026); // '...'
    return text;
}

QTextDocument::FindFlags textDocumentFlagsForFindFlags(FindFlags flags)
{
    QTextDocument::FindFlags textDocFlags;
    if (flags & FindBackward)
        textDocFlags |= QTextDocument::FindBackward;
    if (flags & FindCaseSensitively)
        textDocFlags |= QTextDocument::FindCaseSensitively;
    if (flags & FindWholeWords)
        textDocFlags |= QTextDocument::FindWholeWords;
    return textDocFlags;
}

// A pattern can only match across lines if it names a line break.
static bool patternSpansLines(const QString &pattern)
{
    for (qsizetype i = 0; i < pattern.size(); ++i) {
        const QChar c = pattern.at(i);
        if (c == '\n')
            return true;
        if (c == '\\' && ++i < pattern.size()) {
            const QChar escaped = pattern.at(i);
            if (escaped == 'n' || escaped == 'r' || escaped == 'R' || escaped == '\n')
                return true;
        }
    }
    return false;
}

QRegularExpression findRegularExpression(const QString &term, FindFlags flags)
{
    QString pattern = term;
    pattern.replace("\r\n", "\n");
    if (flags & FindRegularExpression)
        pattern.replace("\\r\\n", "\\n");
    else
        pattern = QRegularExpression::escape(pattern);

    QRegularExpression::PatternOptions options = (flags & FindCaseSensitively)
        ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption;
    if (patternSpansLines(pattern))
        options |= QRegularExpression::MultilineOption;
    return QRegularExpression(pattern, options);
}

bool findExpressionSpansLines(const QRegularExpression &expression)
{
    return expression.patternOptions() & QRegularExpression::MultilineOption;
}

static bool isWordChar(const QChar &c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}

static SearchResultItems searchWithoutRegExp(const QFuture<void> &future, const QString &searchTerm,
                                             FindFlags flags, const FilePath &filePath,
                                             const QString &contents)
{
    if (searchTerm.isEmpty())
        return {};

    const bool caseSensitive = (flags & QTextDocument::FindCaseSensitively);
    const bool wholeWord = (flags & QTextDocument::FindWholeWords);
    const bool frontIsWordChar = isWordChar(searchTerm.front());
    const bool backIsWordChar = isWordChar(searchTerm.back());
    const QString searchTermLower = searchTerm.toLower();
    const QString searchTermUpper = searchTerm.toUpper();
    const int termMaxIndex = searchTerm.size() - 1;
    const QChar *termData = searchTerm.constData();
    const QChar *termDataLower = searchTermLower.constData();
    const QChar *termDataUpper = searchTermUpper.constData();

    SearchResultItems results;
    QString copy = contents;
    QTextStream stream(&copy);
    int lineNr = 0;

    while (!stream.atEnd()) {
        ++lineNr;
        const QString chunk = stream.readLine();
        const int chunkLength = chunk.size();
        const QChar *chunkPtr = chunk.constData();
        const QChar *chunkEnd = chunkPtr + chunkLength - 1;
        for (const QChar *regionPtr = chunkPtr; regionPtr + termMaxIndex <= chunkEnd; ++regionPtr) {
            const QChar *regionEnd = regionPtr + termMaxIndex;
            if ( /* optimization check for start and end of region */
                // case sensitive
                (caseSensitive && *regionPtr == termData[0]
                 && *regionEnd == termData[termMaxIndex])
                ||
                // case insensitive
                (!caseSensitive && (*regionPtr == termDataLower[0]
                                    || *regionPtr == termDataUpper[0])
                 && (*regionEnd == termDataLower[termMaxIndex]
                     || *regionEnd == termDataUpper[termMaxIndex]))
                ) {
                bool equal = true;

                // whole word check
                const QChar *beforeRegion = regionPtr - 1;
                const QChar *afterRegion = regionEnd + 1;
                if (wholeWord
                    && ((frontIsWordChar && beforeRegion >= chunkPtr
                         && isWordChar(*beforeRegion))
                        || (backIsWordChar && afterRegion <= chunkEnd
                            && isWordChar(*afterRegion)))) {
                    equal = false;
                } else {
                    // check all chars
                    int regionIndex = 1;
                    for (const QChar *regionCursor = regionPtr + 1;
                         regionCursor < regionEnd;
                         ++regionCursor, ++regionIndex) {
                        if (  // case sensitive
                            (caseSensitive
                             && *regionCursor != termData[regionIndex])
                            ||
                            // case insensitive
                            (!caseSensitive
                             && *regionCursor != termDataLower[regionIndex]
                             && *regionCursor != termDataUpper[regionIndex])
                            ) {
                            equal = false;
                            break;
                        }
                    }
                }
                if (equal) {
                    SearchResultItem result;
                    result.setFilePath(filePath);
                    result.setMainRange(lineNr, regionPtr - chunkPtr, termMaxIndex + 1);
                    result.setLineText(clippedText(chunk, MAX_LINE_SIZE));
                    result.setUserData(QStringList());
                    result.setUseTextEditorFont(true);
                    results << result;
                    regionPtr += termMaxIndex; // another +1 done by for-loop
                }
            }
        }
        if (future.isCanceled())
            return {};
    }
    if (future.isCanceled())
        return {};
    return results;
}

static QString wholeWordPattern(const QString &searchTerm)
{
    // Reject a match only when word characters sit on both sides of one of its boundaries, so a
    // term starting or ending with a non-word character still matches next to a word character.
    const QString boundary = "(?:(?<!\\w)|(?!\\w))";
    return boundary + searchTerm + boundary;
}

static SearchResultItems searchAcrossLines(const QFuture<void> &future,
                                           const QRegularExpression &expression,
                                           bool isRegularExpression, const FilePath &filePath,
                                           const QString &contents)
{
    // Match against the text as a document has it, with a single LF as the line break
    QString text = contents;
    if (text.contains('\r'))
        text.replace("\r\n", "\n");

    QList<qsizetype> lineStarts{0};
    for (qsizetype i = text.indexOf('\n'); i >= 0; i = text.indexOf('\n', i + 1))
        lineStarts.append(i + 1);
    const auto lineOf = [&lineStarts](qsizetype position) {
        return int(std::upper_bound(lineStarts.cbegin(), lineStarts.cend(), position)
                   - lineStarts.cbegin());
    };
    const auto lineText = [&](int line) {
        const qsizetype start = lineStarts.at(line - 1);
        const qsizetype end = line < lineStarts.size() ? lineStarts.at(line) - 1 : text.size();
        return clippedText(text.mid(start, end - start), MAX_LINE_SIZE);
    };

    SearchResultItems results;
    qsizetype pos = 0;
    while (pos <= text.size()) {
        const QRegularExpressionMatch match = expression.match(text, pos);
        if (!match.hasMatch())
            break;
        const qsizetype start = match.capturedStart();
        const qsizetype end = match.capturedEnd();
        pos = end > start ? end : start + 1;
        if (end == start)
            continue;

        const int beginLine = lineOf(start);
        const int endLine = lineOf(end);
        QStringList lines;
        for (int line = beginLine; line <= endLine; ++line)
            lines << lineText(line);

        SearchResultItem result;
        result.setFilePath(filePath);
        result.setMainRange(Text::Range{{beginLine, int(start - lineStarts.at(beginLine - 1))},
                                        {endLine, int(end - lineStarts.at(endLine - 1))}});
        result.setLineText(lines.join('\n'));
        // Only the results of a regular expression search are replaced as such
        result.setUserData(isRegularExpression ? match.capturedTexts() : QStringList());
        result.setUseTextEditorFont(true);
        results << result;
        if (future.isCanceled())
            return {};
    }
    return results;
}

static SearchResultItems searchWithRegExp(const QFuture<void> &future, const QString &searchTerm,
                                          FindFlags flags, const FilePath &filePath,
                                          const QString &contents)
{
    QRegularExpression expression = findRegularExpression(searchTerm, flags);
    if (flags & QTextDocument::FindWholeWords) {
        expression.setPattern(wholeWordPattern(expression.pattern()));
    }
    if (!expression.isValid()) {
        QFuture<void> nonConstFuture = future;
        nonConstFuture.cancel();
        return {};
    }

    if (findExpressionSpansLines(expression))
        return searchAcrossLines(future, expression, flags.testFlag(FindRegularExpression),
                                 filePath, contents);

    SearchResultItems results;
    QString copy = contents;
    QTextStream stream(&copy);
    int lineNr = 0;

    QRegularExpressionMatch match;
    while (!stream.atEnd()) {
        ++lineNr;
        const QString line = stream.readLine();
        const QString resultItemText = clippedText(line, MAX_LINE_SIZE);
        int lengthOfLine = line.size();
        int pos = 0;
        while ((match = expression.match(line, pos)).hasMatch()) {
            pos = match.capturedStart();
            SearchResultItem result;
            result.setFilePath(filePath);
            result.setMainRange(lineNr, pos, match.capturedLength());
            result.setLineText(resultItemText);
            result.setUserData(match.capturedTexts());
            result.setUseTextEditorFont(true);
            results << result;
            if (match.capturedLength() == 0)
                break;
            pos += match.capturedLength();
            if (pos >= lengthOfLine)
                break;
        }
        if (future.isCanceled())
            return {};
    }
    if (future.isCanceled())
        return {};
    return results;
}

static SearchResultItems searchInContents(const QFuture<void> &future, const QString &searchTerm,
                                          FindFlags flags, const FilePath &filePath,
                                          const QString &contents)
{
    if (future.isCanceled())
        return {};

    if (flags & DontFindBinaryFiles) {
        MimeType mimeType = mimeTypeForFile(filePath);
        if (!mimeType.inherits("text/plain")) {
            qCDebug(searchLog) << "Skipping binary file" << filePath;
            return {};
        }
    }

    if ((flags & FindRegularExpression) || searchTerm.contains('\n') || searchTerm.contains('\r'))
        return searchWithRegExp(future, searchTerm, flags, filePath, contents);
    return searchWithoutRegExp(future, searchTerm, flags, filePath, contents);
}

void searchInContents(QPromise<SearchResultItems> &promise, const QString &searchTerm,
                      FindFlags flags, const FilePath &filePath, const QString &contents)
{
    const QFuture<void> future(promise.future());
    const SearchResultItems results = searchInContents(future, searchTerm, flags, filePath,
                                                       contents);
    if (!promise.isCanceled())
        promise.addResult(results);
}

static QString msgCanceled(const QString &searchTerm, int numMatches, int numFilesSearched)
{
    return Tr::tr("%1: canceled. %n occurrences found in %2 files.",
                  nullptr, numMatches).arg(searchTerm).arg(numFilesSearched);
}

static QString msgFound(const QString &searchTerm, int numMatches, int numFilesSearched)
{
    return Tr::tr("%1: %n occurrences found in %2 files.",
                  nullptr, numMatches).arg(searchTerm).arg(numFilesSearched);
}

// In a file that is not text, line and column say little about where a match is, and the line
// around it is no more readable than the bytes, so add those. Such a file is read as Latin-1,
// so the bytes are the characters of contents.
static void addBytes(const QFuture<void> &future, SearchResultItems &items,
                     const QString &contents)
{
    const qint64 contextSize = 16;

    QList<qint64> lineStarts{0};
    for (qsizetype i = contents.indexOf('\n'); i >= 0; i = contents.indexOf('\n', i + 1))
        lineStarts.append(i + 1);
    const auto positionOf = [&](const Text::Position &position) -> std::optional<qint64> {
        if (position.line < 1 || position.line > lineStarts.size())
            return {};
        const qint64 offset = lineStarts.at(position.line - 1) + position.column;
        if (offset > contents.size())
            return {};
        return offset;
    };

    for (SearchResultItem &item : items) {
        if (future.isCanceled())
            return;
        const Text::Range range = item.mainRange();
        const std::optional<qint64> begin = positionOf(range.begin);
        const std::optional<qint64> end = positionOf(range.end);
        if (!begin || !end || *end <= *begin)
            continue;

        SearchResultItem::Bytes match;
        match.begin = *begin;
        match.end = *end;
        match.contextBegin = qMax(qint64(0), match.begin - contextSize);
        const qint64 contextEnd = qMin(qint64(contents.size()), match.end + contextSize);
        for (qint64 i = match.contextBegin; i < contextEnd; ++i) {
            const ushort byte = contents.at(i).unicode();
            match.context += byte >= 0x20 && byte < 0x7f ? QChar(byte) : QChar(0x00b7);
        }
        item.setBytes(match);
    }
}

// Whether a file is not text. A name that only text types match settles it: the bytes are then
// not looked at, which would match them against the magic of every type, under the lock of the
// MIME database that all search threads share.
static bool isBinaryFile(const FilePath &filePath, const QByteArray &content)
{
    if (content.isEmpty())
        return false;
    const MimeDatabase mimeDatabase;
    const QList<MimeType> byName = mimeDatabase.mimeTypesForFileName(filePath.fileName());
    if (!byName.isEmpty()
        && allOf(byName, [](const MimeType &type) { return type.inherits("text/plain"); })) {
        return false;
    }
    // The bytes are at hand, so this does not depend on the file name only, as it would for
    // a file on another device.
    return !mimeDatabase.mimeTypeForFileNameAndData(filePath.fileName(), content)
                .inherits("text/plain");
}

// A file that is not text is read as Latin-1, whatever its encoding is set to, so that every
// byte is a character of its own and a match can be located by its bytes.
static bool getFileContent(const FilePath &filePath, const TextEncoding &encoding,
                           QString *tempString, bool *isBinary,
                           const QMap<FilePath, QString> &fileToContentsMap)
{
    if (fileToContentsMap.contains(filePath)) {
        *tempString = fileToContentsMap.value(filePath);
    } else {
        const Result<QByteArray> content = filePath.fileContents();
        if (!content)
            return false;
        *isBinary = isBinaryFile(filePath, *content);
        if (*isBinary) {
            *tempString = QString::fromLatin1(*content);
        } else {
            QTC_CHECK(encoding.isValid());
            TextEncoding enc = encoding.isValid() ? encoding : TextEncoding::encodingForLocale();
            *tempString = enc.decode(*content);
        }
    }
    return true;
}

// The bytes of text in an encoding, one Latin-1 character for each, as a file that is not text is
// read. None if the encoding cannot represent the text.
static std::optional<QString> encodedAsLatin1(const QString &text, const TextEncoding &encoding)
{
    QStringEncoder encoder(encoding.name());
    const QByteArray bytes = encoder.encode(text);
    if (encoder.hasError())
        return {};
    return QString::fromLatin1(bytes);
}

// A pattern that matches bytes, one Latin-1 character for each, as they are. A NUL byte is not
// written as "\\0", as QRegularExpression::escape() does, because a digit after it would extend
// that to an octal escape.
static QString escapedBytes(const QString &bytes)
{
    QString pattern;
    for (const QChar byte : bytes)
        pattern += byte.isNull() ? QString("\\x{0}") : QRegularExpression::escape(QString(byte));
    return pattern;
}

// What to search the contents of a file that is not text for: the bytes the term has in the
// encoding of the file. A regular expression is matched against the bytes as they are, with
// one character for each, so "." matches a byte and "\x{c3}\x{a4}" a UTF-8 "a" with umlaut.
// None if the file cannot hold the term.
static std::optional<std::pair<QString, FindFlags>>
termForBytes(const QString &term, FindFlags flags, const TextEncoding &encoding)
{
    if (flags & FindRegularExpression)
        return std::pair(term, flags);

    QString text = term;
    text.replace("\r\n", "\n");
    const TextEncoding enc = encoding.isValid() ? encoding : TextEncoding::encodingForLocale();
    const std::optional<QString> bytes = encodedAsLatin1(text, enc);
    if (!bytes)
        return {};
    const auto isAscii = [](QChar c) { return c.unicode() < 0x80; };
    if ((flags & FindCaseSensitively) || allOf(*bytes, isAscii)) {
        // A term that spans lines would be escaped as a regular expression, NUL bytes included.
        if (bytes->contains(QChar::Null))
            return std::pair(escapedBytes(*bytes), flags | FindRegularExpression);
        return std::pair(*bytes, flags);
    }

    // The bytes of a character outside ASCII do not change with its case the way they do as
    // Latin-1 characters, so match the bytes of either case of each character instead.
    QString pattern;
    for (const char32_t codePoint : text.toUcs4()) {
        const QString character = QString::fromUcs4(&codePoint, 1);
        QStringList alternatives;
        for (const QString &variant : {character, character.toLower(), character.toUpper()}) {
            if (const std::optional<QString> variantBytes = encodedAsLatin1(variant, enc)) {
                const QString escaped = escapedBytes(*variantBytes);
                if (!alternatives.contains(escaped))
                    alternatives.append(escaped);
            }
        }
        pattern += "(?:" + alternatives.join('|') + ')';
    }
    return std::pair(pattern, flags | FindRegularExpression | FindCaseSensitively);
}

static void fileSearch(QPromise<SearchResultItems> &promise,
                       const FileContainerIterator::Item &item, const QString &searchTerm,
                       FindFlags flags, const QMap<FilePath, QString> &fileToContentsMap)
{
    if (promise.isCanceled())
        return;
    qCDebug(searchLog) << "Searching in" << item.filePath;
    promise.setProgressRange(0, 1);
    promise.setProgressValue(0);
    QString contents;
    bool isBinary = false;
    if (!getFileContent(item.filePath, item.encoding, &contents, &isBinary, fileToContentsMap)) {
        qCDebug(searchLog) << "- failed to get content for" << item.filePath;
        promise.future().cancel(); // failure
        return;
    }

    const QFuture<void> future(promise.future());
    SearchResultItems results;
    if (!isBinary) {
        results = searchInContents(future, searchTerm, flags, item.filePath, contents);
    } else if (const auto term = termForBytes(searchTerm, flags, item.encoding)) {
        results = searchInContents(future, term->first, term->second, item.filePath, contents);
        // Only the results of a regular expression search are replaced as such
        if (!(flags & FindRegularExpression)) {
            for (SearchResultItem &result : results)
                result.setUserData(QStringList());
        }
        addBytes(future, results, contents);
    }
    if (!promise.isCanceled()) {
        promise.addResult(results);
        promise.setProgressValue(1);
    }
    qCDebug(searchLog) << "- finished searching in" << item.filePath;
}

static void findInFilesImpl(QPromise<SearchResultItems> &promise, const QString &searchTerm,
                            const FileContainer &container, FindFlags flags,
                            const QMap<FilePath, QString> &fileToContentsMap)
{
    QEventLoop loop;
    // The states transition exactly in this order:
    enum State { BelowLimit, AboveLimit, Resumed };
    State state = BelowLimit;
    int reportedItemsCount = 0;
    int searchedFilesCount = 0;

    const int progressMaximum = container.progressMaximum();
    promise.setProgressRange(0, progressMaximum);
    promise.setProgressValueAndText(0, msgFound(searchTerm, 0, 0));
    const int threadsCount = qMax(1, QThread::idealThreadCount() / 2);
    QSet<QFutureWatcher<SearchResultItems> *> watchers;
    FutureSynchronizer futureSynchronizer;

    const auto cleanup = qScopeGuard([&] {
        qDeleteAll(watchers);
        const QString message = promise.isCanceled()
                              ? msgCanceled(searchTerm, reportedItemsCount, searchedFilesCount)
                              : msgFound(searchTerm, reportedItemsCount, searchedFilesCount);
        promise.setProgressValueAndText(progressMaximum, message);
    });

    FileContainerIterator it = container.begin();
    const FileContainerIterator itEnd = container.end();
    if (it == itEnd)
        return;

    std::function<void()> scheduleNext;
    scheduleNext = [&] {
        if (promise.isCanceled() || (it == itEnd && watchers.isEmpty())) {
            loop.quit();
            return;
        }
        if (it == itEnd)
            return;

        if (state == AboveLimit)
            return;

        if (watchers.size() == threadsCount)
            return;

        const FileContainerIterator::Item item = *it;
        const int progress = it.progressValue();
        ++it;
        const QFuture<SearchResultItems> future
            = Utils::asyncRun(fileSearch, item, searchTerm, flags, fileToContentsMap);
        QFutureWatcher<SearchResultItems> *watcher = new QFutureWatcher<SearchResultItems>;
        QObject::connect(watcher, &QFutureWatcherBase::finished, &loop,
                [watcher, progress, &searchTerm, &reportedItemsCount, &searchedFilesCount, &state,
                 &watchers, &promise, &scheduleNext] {
            const QFuture<SearchResultItems> future = watcher->future();
            if (future.resultCount()) {
                const SearchResultItems items = future.result();
                reportedItemsCount += items.size();
                if (state == BelowLimit && reportedItemsCount > 200000)
                    state = AboveLimit;
                if (!items.isEmpty())
                    promise.addResult(items);
            }
            ++searchedFilesCount;
            promise.setProgressValueAndText(progress, msgFound(searchTerm, reportedItemsCount,
                                                               searchedFilesCount));
            watcher->deleteLater();
            watchers.remove(watcher);
            scheduleNext();
        });
        watcher->setFuture(future);
        futureSynchronizer.addFuture(future);
        watchers.insert(watcher);
        scheduleNext();
    };

    QFutureWatcher<void> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::canceled, &loop, &QEventLoop::quit);
    QObject::connect(&watcher, &QFutureWatcherBase::resumed, &loop, [&state, &scheduleNext] {
        state = Resumed;
        scheduleNext();
    });

    watcher.setFuture(QFuture<void>(promise.future()));

    if (promise.isCanceled())
        return;

    QTimer::singleShot(0, &loop, scheduleNext);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
}

QFuture<SearchResultItems> findInFiles(const QString &searchTerm, const FileContainer &container,
                                       FindFlags flags,
                                       const QMap<FilePath, QString> &fileToContentsMap)
{
    return Utils::asyncRun(findInFilesImpl, searchTerm, container, flags, fileToContentsMap);
}

QString expandRegExpReplacement(const QString &replaceText, const QStringList &capturedTexts)
{
    // handles \1 \\ \& \t \n $1 $$ $&
    QString result;
    const int numCaptures = capturedTexts.size() - 1;
    const int replaceLength = replaceText.size();
    for (int i = 0; i < replaceLength; ++i) {
        QChar c = replaceText.at(i);
        if (c == QLatin1Char('\\') && i < replaceLength - 1) {
            c = replaceText.at(++i);
            if (c == QLatin1Char('\\')) {
                result += QLatin1Char('\\');
            } else if (c == QLatin1Char('&')) {
                result += QLatin1Char('&');
            } else if (c == QLatin1Char('t')) {
                result += QLatin1Char('\t');
            } else if (c == QLatin1Char('n')) {
                result += QLatin1Char('\n');
            } else if (c.isDigit()) {
                int index = c.unicode()-'1';
                if (index < numCaptures) {
                    result += capturedTexts.at(index+1);
                } // else add nothing
            } else {
                result += QLatin1Char('\\');
                result += c;
            }
        } else if (c== '$' && i < replaceLength - 1) {
            c = replaceText.at(++i);
            if (c == '$') {
                result += '$';
            } else if (c == '&') {
                result += capturedTexts.at(0);
            } else if (c.isDigit()) {
                int index = c.unicode()-'1';
                if (index < numCaptures) {
                    result += capturedTexts.at(index+1);
                } // else add nothing
            } else {
                result += '$';
                result += c;
            }
        } else {
            result += c;
        }
    }
    return result;
}

static QString matchCaseReplacementHelper(const QString &originalText, const QString &replaceText)
{
    if (originalText.isEmpty() || replaceText.isEmpty())
       return replaceText;

    //Now proceed with actual case matching
    bool firstIsUpperCase = originalText.at(0).isUpper();
    bool firstIsLowerCase = originalText.at(0).isLower();
    bool restIsLowerCase = true; // to be verified
    bool restIsUpperCase = true; // to be verified

    for (int i = 1; i < originalText.size(); ++i) {
        if (originalText.at(i).isUpper())
            restIsLowerCase = false;
        else if (originalText.at(i).isLower())
            restIsUpperCase = false;

        if (!restIsLowerCase && !restIsUpperCase)
            break;
    }

    if (restIsLowerCase) {
        QString res = replaceText.toLower();
        if (firstIsUpperCase)
            res.replace(0, 1, res.at(0).toUpper());
        return res;
    } else if (restIsUpperCase) {
        QString res = replaceText.toUpper();
        if (firstIsLowerCase)
            res.replace(0, 1, res.at(0).toLower());
        return res;
    } else {
        return replaceText; // mixed
    }
}

static QList<QRegularExpression> filtersToRegExps(const QStringList &filters)
{
    return Utils::transform(filters, [](const QString &filter) {
        return QRegularExpression(Utils::wildcardToRegularExpression(filter),
                                  QRegularExpression::CaseInsensitiveOption);
    });
}

static bool matches(const QList<QRegularExpression> &exprList, const FilePath &filePath)
{
    return Utils::anyOf(exprList, [&filePath](const QRegularExpression &reg) {
        return (reg.match(filePath.toUrlishString()).hasMatch()
                || reg.match(filePath.fileName()).hasMatch());
    });
}

static bool isFileIncluded(const QList<QRegularExpression> &filterRegs,
                           const QList<QRegularExpression> &exclusionRegs,
                           const FilePath &filePath)
{
    const bool isIncluded = filterRegs.isEmpty() || matches(filterRegs, filePath);
    return isIncluded && (exclusionRegs.isEmpty() || !matches(exclusionRegs, filePath));
}

FilterFilesFunction filterFilesFunction(const QStringList &filters,
                                        const QStringList &exclusionFilters,
                                        const FilterFileFunction &filterFileFuntion)
{
    const QList<QRegularExpression> filterRegs = filtersToRegExps(filters);
    const QList<QRegularExpression> exclusionRegs = filtersToRegExps(exclusionFilters);
    return [filterRegs, exclusionRegs, filterFileFuntion](const FilePaths &filePaths) {
        return Utils::filtered(filePaths, [&filterRegs, &exclusionRegs, filterFileFuntion](
                                              const FilePath &filePath) {
            return isFileIncluded(filterRegs, exclusionRegs, filePath) &&
                   (!filterFileFuntion || filterFileFuntion(filePath));
        });
    };
}

QStringList splitFilterUiText(const QString &text)
{
    const QStringList parts = text.split(',');
    const QStringList trimmedPortableParts = Utils::transform(parts, [](const QString &s) {
        return QDir::fromNativeSeparators(s.trimmed());
    });
    return Utils::filtered(trimmedPortableParts, [](const QString &s) { return !s.isEmpty(); });
}

QString msgFilePatternLabel()
{
    return Tr::tr("Fi&le pattern:");
}

QString msgExclusionPatternLabel()
{
    return Tr::tr("Excl&usion pattern:");
}

QString msgFilePatternToolTip(InclusionType inclusionType)
{
    return Tr::tr("List of comma separated wildcard filters.") + " "
        + (inclusionType == InclusionType::Included
            ? Tr::tr("Files with file name or full file path matching any filter are included.")
            : Tr::tr("Files with file name or full file path matching any filter are excluded."));
}

QString matchCaseReplacement(const QString &originalText, const QString &replaceText)
{
    if (originalText.isEmpty())
        return replaceText;

    //Find common prefix & suffix: these will be unaffected
    const int replaceTextLen = replaceText.size();
    const int originalTextLen = originalText.size();

    int prefixLen = 0;
    for (; prefixLen < replaceTextLen && prefixLen < originalTextLen; ++prefixLen)
        if (replaceText.at(prefixLen).toLower() != originalText.at(prefixLen).toLower())
            break;

    int suffixLen = 0;
    for (; suffixLen < replaceTextLen - prefixLen && suffixLen < originalTextLen - prefixLen; ++suffixLen)
        if (replaceText.at(replaceTextLen - 1 - suffixLen).toLower() != originalText.at(originalTextLen- 1 - suffixLen).toLower())
            break;

    //keep prefix and suffix, and do actual replacement on the 'middle' of the string
    return originalText.left(prefixLen)
            + matchCaseReplacementHelper(originalText.mid(prefixLen, originalTextLen - prefixLen - suffixLen),
                                         replaceText.mid(prefixLen, replaceTextLen - prefixLen - suffixLen))
            + originalText.right(suffixLen);
}

void FileContainerIterator::operator++()
{
    QTC_ASSERT(m_data.m_container, return);
    QTC_ASSERT(m_data.m_index >= 0, return);
    QTC_ASSERT(m_data.m_advancer, return);
    m_data.m_advancer(&m_data);
}

int FileContainerIterator::progressMaximum() const
{
    return m_data.m_container ? m_data.m_container->progressMaximum() : 0;
}

static QList<FileContainerIterator::Item> toFileListCache(const FilePaths &fileList,
                                                          const QList<TextEncoding> &encodings)
{
    QList<FileContainerIterator::Item> items;
    items.reserve(fileList.size());
    const TextEncoding defaultEncoding = TextEncoding::encodingForLocale();
    for (int i = 0; i < fileList.size(); ++i)
        items.append({fileList.at(i), encodings.value(i, defaultEncoding)});
    return items;
}

static FileContainerIterator::Advancer fileListAdvancer(
    const QList<FileContainerIterator::Item> &items)
{
    return [items](FileContainerIterator::Data *iterator) {
        ++iterator->m_index;
        if (iterator->m_index >= items.size() || iterator->m_index < 0) {
            iterator->m_value = {};
            iterator->m_index = -1;
            iterator->m_progressValue = items.size();
            return;
        }
        iterator->m_value = items.at(iterator->m_index);
        iterator->m_progressValue = iterator->m_index;
    };
}

static FileContainer::AdvancerProvider fileListAdvancerProvider(const FilePaths &fileList,
    const QList<TextEncoding> &encodings)
{
    return [initCache = toFileListCache(fileList, encodings)] { return fileListAdvancer(initCache); };
}

FileListContainer::FileListContainer(const FilePaths &fileList,
                                     const QList<TextEncoding> &encoding)
    : FileContainer(fileListAdvancerProvider(fileList, encoding), fileList.size())
{}

const int s_progressMaximum = 1000;

struct SubDirCache
{
    SubDirCache(const FilePaths &directories, const QStringList &filters,
                const QStringList &exclusionFilters,
                const FilterFileFunction &filterFileFuntion, const TextEncoding &encoding);

    std::optional<FileContainerIterator::Item> updateCache(int advanceIntoIndex,
                                                           const SubDirCache &initialCache);

    FilterFilesFunction m_filterFilesFunction;
    FilterFileFunction m_filterFileFunction;
    TextEncoding m_encoding;
    QStack<FilePath> m_dirs;
    QSet<FilePath> m_knownDirs;
    QStack<qreal> m_progressValues;
    QStack<bool> m_processedValues;
    qreal m_progress = 0;
    QList<FileContainerIterator::Item> m_items;
    // When forward iterating, we construct some results for the future iterations
    // and keep them in m_items cache. Later, when we iterated over all from the cache,
    // we don't want to keep the cache anymore, so we are clearing it.
    // In order to match the iterator's index with the position inside m_items cache,
    // we need to remember how many items were removed from the cache and subtract
    // this value from the iterator's index when a new advance comes.
    int m_removedItemsCount = 0;
};

SubDirCache::SubDirCache(const FilePaths &directories, const QStringList &filters,
                         const QStringList &exclusionFilters,
                         const FilterFileFunction &filterFileFuntion,
                         const TextEncoding &encoding)
    : m_filterFilesFunction(filterFilesFunction(filters, exclusionFilters, filterFileFuntion))
    , m_filterFileFunction(filterFileFuntion)
    , m_encoding(encoding.isValid() ? encoding : TextEncoding::encodingForLocale())
{
    const qreal maxPer = qreal(s_progressMaximum) / directories.count();
    for (const FilePath &directoryEntry : directories) {
        if (!directoryEntry.isEmpty()) {
            const FilePath canonicalPath = directoryEntry.canonicalPath();
            if (!canonicalPath.isEmpty() && directoryEntry.exists()) {
                m_dirs.push(directoryEntry);
                m_knownDirs.insert(canonicalPath);
                m_progressValues.push(maxPer);
                m_processedValues.push(false);
            }
        }
    }
}

std::optional<FileContainerIterator::Item> SubDirCache::updateCache(int advanceIntoIndex,
    const SubDirCache &initialCache)
{
    QTC_ASSERT(advanceIntoIndex >= 0, return {});
    if (advanceIntoIndex < m_removedItemsCount)
        *this = initialCache; // Regenerate the cache from scratch
    const int currentIndex = advanceIntoIndex - m_removedItemsCount;
    if (currentIndex < m_items.size())
        return m_items.at(currentIndex);

    m_removedItemsCount += m_items.size();
    m_items.clear();
    const int newCurrentIndex = advanceIntoIndex - m_removedItemsCount;

    while (!m_dirs.isEmpty() && newCurrentIndex >= m_items.size()) {
        const FilePath dir = m_dirs.pop();
        const qreal dirProgressMax = m_progressValues.pop();
        const bool processed = m_processedValues.pop();
        if (dir.exists() && (!m_filterFileFunction || m_filterFileFunction(dir))) {
            using Dir = FilePath;
            using CanonicalDir = FilePath;
            std::vector<std::pair<Dir, CanonicalDir>> subDirs;
            if (!processed) {
                const FilePaths entries = dir.dirEntries(
                    DirFilterFlag::Dirs | DirFilterFlag::Hidden | DirFilterFlag::NoDotAndDotDot);
                for (const FilePath &entry : entries) {
                    const FilePath canonicalDir = entry.canonicalPath();
                    if (!m_knownDirs.contains(canonicalDir))
                        subDirs.emplace_back(entry, canonicalDir);
                }
            }
            if (subDirs.empty()) {
                const FilePaths allFilePaths = dir.dirEntries(DirFilterFlag::Files | DirFilterFlag::Hidden);
                const FilePaths filePaths = m_filterFilesFunction(allFilePaths);
                m_items.reserve(m_items.size() + filePaths.size());
                Utils::reverseForeach(filePaths, [this](const FilePath &file) {
                    m_items.append({file, m_encoding});
                });
                m_progress += dirProgressMax;
            } else {
                const qreal subProgress = dirProgressMax / (subDirs.size() + 1);
                m_dirs.push(dir);
                m_progressValues.push(subProgress);
                m_processedValues.push(true);
                Utils::reverseForeach(subDirs,
                                      [this, subProgress](const std::pair<Dir, CanonicalDir> &dir) {
                                          m_dirs.push(dir.first);
                                          m_knownDirs.insert(dir.second);
                                          m_progressValues.push(subProgress);
                                          m_processedValues.push(false);
                                      });
            }
        } else {
            m_progress += dirProgressMax;
        }
    }
    if (newCurrentIndex < m_items.size())
        return m_items.at(newCurrentIndex);

    m_progress = s_progressMaximum;
    return {};
}

static FileContainerIterator::Advancer subDirAdvancer(const SubDirCache &initialCache)
{
    return [initialCache, sharedCache = std::make_shared<SubDirCache>(initialCache)]
        (FileContainerIterator::Data *iterator) {
        ++iterator->m_index;
        const std::optional<FileContainerIterator::Item> item
            = sharedCache->updateCache(iterator->m_index, initialCache);
        if (!item) {
            iterator->m_value = {};
            iterator->m_index = -1;
            iterator->m_progressValue = s_progressMaximum;
            return;
        }
        iterator->m_value = *item;
        iterator->m_progressValue = qMin(qRound(sharedCache->m_progress), s_progressMaximum);
    };
}

static FileContainer::AdvancerProvider subDirAdvancerProvider(const FilePaths &directories,
    const QStringList &filters, const QStringList &exclusionFilters,
    const FilterFileFunction &filterFileFuntion, const TextEncoding &encoding)
{
    const SubDirCache initialCache(directories, filters, exclusionFilters, filterFileFuntion,
                                   encoding);
    return [initialCache] { return subDirAdvancer(initialCache); };
}

SubDirFileContainer::SubDirFileContainer(const FilePaths &directories, const QStringList &filters,
                                         const QStringList &exclusionFilters, const TextEncoding &encoding)
    : FileContainer(subDirAdvancerProvider(directories, filters, exclusionFilters, {}, encoding),
                    s_progressMaximum)
{}

SubDirFileContainer::SubDirFileContainer(const FilePaths &directories,
                                         const FilterFileFunction &filterFileFuntion,
                                         const TextEncoding &encoding)
    : FileContainer(subDirAdvancerProvider(directories, {}, {}, filterFileFuntion, encoding),
                    s_progressMaximum)
{}

} // namespace Utils
