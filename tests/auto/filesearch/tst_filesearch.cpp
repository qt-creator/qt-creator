// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <utils/filesearch.h>
#include <utils/mimeutils.h>

#include <QFutureWatcher>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Utils;

class tst_FileSearch : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void multipleResults();
    void caseSensitive();
    void caseInSensitive();
    void wholeWords();
    void wholeWords_data();
    void emptyTerm();
    void matchCaseReplacement();
    void acrossLines();
    void acrossLines_data();
    void acrossLinesCapturedTexts();
    void binaryFileBytes_data();
    void binaryFileBytes();
    void binaryFileContext();
    void binaryFileIgnoresCase();
    void binaryFileTermNotInEncoding();
    void manyMatchesOnOneLine();
    void textFileHasNoBytes();
    void textFileWithoutSuffixHasNoBytes();

private:
    const FilePath m_filePath = FilePath::fromString(":/tst_filesearch/testfile.txt");
};

SearchResultItem searchResult(const FilePath &fileName, const QString &matchingLine,
                              int lineNumber, int matchStart, int matchLength,
                              const QStringList &regexpCapturedTexts = {})
{
    SearchResultItem result;
    result.setFilePath(fileName);
    result.setLineText(matchingLine);
    result.setMainRange(lineNumber, matchStart, matchLength);
    result.setUserData(regexpCapturedTexts);
    result.setUseTextEditorFont(true);
    return result;
}

void test_helper(const FilePath &filePath, const SearchResultItems &expectedResults,
                 const QString &term, FindFlags flags = {})
{
    const FileListContainer container({filePath}, {TextEncoding::encodingForLocale()});
    QFutureWatcher<SearchResultItems> watcher;
    QSignalSpy ready(&watcher, &QFutureWatcherBase::resultsReadyAt);
    watcher.setFuture(Utils::findInFiles(term, container, flags, {}));
    watcher.future().waitForFinished();
    QTest::qWait(100); // process events
    QCOMPARE(ready.count(), 1);
    SearchResultItems results = watcher.resultAt(0);
    QCOMPARE(results.count(), expectedResults.count());
    for (int i = 0; i < expectedResults.size(); ++i)
        QCOMPARE(results.at(i), expectedResults.at(i));
}

// One entry per hit, as "line:column:length".
static QStringList searchHits(const QString &term, FindFlags flags, const QString &contents)
{
    QPromise<SearchResultItems> promise;
    const QFuture<SearchResultItems> future = promise.future();
    promise.start();
    Utils::searchInContents(promise, term, flags, FilePath::fromString("test.txt"), contents);
    promise.finish();

    QStringList hits;
    for (const SearchResultItems &items : future.results()) {
        for (const SearchResultItem &item : items) {
            const Text::Range range = item.mainRange();
            hits << QString("%1:%2:%3").arg(range.begin.line).arg(range.begin.column)
                        .arg(range.length(contents));
        }
    }
    return hits;
}

struct Hit
{
    Text::Position begin;
    Text::Position end;
    QString lineText;
};
Q_DECLARE_METATYPE(QList<Hit>)

static QList<Hit> searchAcross(const QString &term, FindFlags flags, const QString &contents)
{
    QPromise<SearchResultItems> promise;
    const QFuture<SearchResultItems> future = promise.future();
    promise.start();
    Utils::searchInContents(promise, term, flags, FilePath::fromString("test.txt"), contents);
    promise.finish();

    QList<Hit> hits;
    for (const SearchResultItems &items : future.results()) {
        for (const SearchResultItem &item : items)
            hits.append({item.mainRange().begin, item.mainRange().end, item.lineText()});
    }
    return hits;
}

void tst_FileSearch::initTestCase()
{
    // As the plugin manager does
    for (MimeStartupPhase phase : {MimeStartupPhase::PluginsLoading,
                                   MimeStartupPhase::PluginsInitializing,
                                   MimeStartupPhase::PluginsDelayedInitializing,
                                   MimeStartupPhase::UpAndRunning}) {
        Utils::setMimeStartupPhase(phase);
    }
}

void tst_FileSearch::multipleResults()
{
    SearchResultItems expectedResults;
    expectedResults << searchResult(m_filePath, "search to find multiple find results", 2, 10, 4);
    expectedResults << searchResult(m_filePath, "search to find multiple find results", 2, 24, 4);
    expectedResults << searchResult(m_filePath, "here you find another result", 4, 9, 4);
    test_helper(m_filePath, expectedResults, "find");

    expectedResults.clear();
    expectedResults << searchResult(m_filePath,
                                    "aaaaaaaa this line has 2 results for four a in a row",
                                    5, 0, 4);
    expectedResults << searchResult(m_filePath,
                                    "aaaaaaaa this line has 2 results for four a in a row",
                                    5, 4, 4);
    test_helper(m_filePath, expectedResults, "aaaa");

    expectedResults.clear();
    expectedResults << searchResult(m_filePath,
                                    "aaaaaaaa this line has 2 results for four a in a row",
                                    5, 0, 4, {"aaaa"});
    expectedResults << searchResult(m_filePath,
                                    "aaaaaaaa this line has 2 results for four a in a row",
                                    5, 4, 4, {"aaaa"});
    test_helper(m_filePath, expectedResults, "aaaa", FindRegularExpression);
}

void tst_FileSearch::caseSensitive()
{
    SearchResultItems expectedResults;
    expectedResults << searchResult(m_filePath, "search CaseSensitively for casesensitive",
                                    3, 7, 13);
    test_helper(m_filePath, expectedResults, "CaseSensitive", FindCaseSensitively);
}

void tst_FileSearch::caseInSensitive()
{
    SearchResultItems expectedResults;
    expectedResults << searchResult(m_filePath, "search CaseSensitively for casesensitive", 3, 7, 13);
    expectedResults << searchResult(m_filePath, "search CaseSensitively for casesensitive", 3, 27, 13);
    test_helper(m_filePath, expectedResults, "CaseSensitive");
}

void tst_FileSearch::wholeWords()
{
    QFETCH(QString, contents);
    QFETCH(QString, term);
    QFETCH(QString, regExpTerm);
    QFETCH(QStringList, expected);

    const FindFlags flags = FindWholeWords | FindCaseSensitively;
    QCOMPARE(searchHits(term, flags, contents), expected);
    // Both search implementations must answer the same query alike.
    QCOMPARE(searchHits(regExpTerm, flags | FindRegularExpression, contents), expected);
}

void tst_FileSearch::wholeWords_data()
{
    QTest::addColumn<QString>("contents");
    QTest::addColumn<QString>("term");
    QTest::addColumn<QString>("regExpTerm");
    QTest::addColumn<QStringList>("expected");

    // A term made of word characters keeps requiring a separator on both sides.
    QTest::newRow("word alone") << "foo bar" << "foo" << "foo" << QStringList{"1:0:3"};
    QTest::newRow("word glued after") << "foobar" << "foo" << "foo" << QStringList();
    QTest::newRow("word glued before") << "xfoo" << "foo" << "foo" << QStringList();
    QTest::newRow("word between punctuation") << "x-foo-y" << "foo" << "foo"
                                              << QStringList{"1:2:3"};
    QTest::newRow("two lines") << "foo\nfoo" << "foo" << "foo" << QStringList{"1:0:3", "2:0:3"};

    // A term starting with a non-word character is its own separator at the front.
    QTest::newRow("hash at line start") << "#include <a>" << "#include" << "\\#include"
                                        << QStringList{"1:0:8"};
    QTest::newRow("hash after word char") << "x#include <a>" << "#include" << "\\#include"
                                          << QStringList{"1:1:8"};
    QTest::newRow("underscore is a word char") << "x_foo" << "_foo" << "_foo" << QStringList();

    // A term ending with a non-word character is its own separator at the back.
    QTest::newRow("paren at term end") << "foo(1)" << "foo(" << "foo\\(" << QStringList{"1:0:4"};
    QTest::newRow("paren before non-word char") << "foo()" << "foo(" << "foo\\("
                                                << QStringList{"1:0:4"};
    QTest::newRow("paren after word char") << "xfoo(1)" << "foo(" << "foo\\(" << QStringList();
    QTest::newRow("plus at term end") << "c++" << "c++" << "c\\+\\+" << QStringList{"1:0:3"};
    QTest::newRow("plus before word char") << "c++x" << "c++" << "c\\+\\+"
                                           << QStringList{"1:0:3"};
    QTest::newRow("plus after word char") << "ac++" << "c++" << "c\\+\\+" << QStringList();
    QTest::newRow("non-word term only") << "a::b" << "::" << "::" << QStringList{"1:1:2"};
}

void tst_FileSearch::emptyTerm()
{
    QCOMPARE(searchHits({}, FindWholeWords, "foo bar"), QStringList());
    QCOMPARE(searchHits({}, FindWholeWords, {}), QStringList());
    QCOMPARE(searchHits({}, FindWholeWords, "\n\n"), QStringList());
}

void tst_FileSearch::matchCaseReplacement()
{
    QCOMPARE(Utils::matchCaseReplacement("", "foobar"), QString("foobar"));          //empty string

    QCOMPARE(Utils::matchCaseReplacement("testpad", "foobar"), QString("foobar"));   //lower case
    QCOMPARE(Utils::matchCaseReplacement("TESTPAD", "foobar"), QString("FOOBAR"));   //upper case
    QCOMPARE(Utils::matchCaseReplacement("Testpad", "foobar"), QString("Foobar"));   //capitalized
    QCOMPARE(Utils::matchCaseReplacement("tESTPAD", "foobar"), QString("fOOBAR"));   //un-capitalized
    QCOMPARE(Utils::matchCaseReplacement("tEsTpAd", "foobar"), QString("foobar"));   //mixed case, use replacement as specified
    QCOMPARE(Utils::matchCaseReplacement("TeStPaD", "foobar"), QString("foobar"));   //mixed case, use replacement as specified

    QCOMPARE(Utils::matchCaseReplacement("testpad", "fooBar"), QString("foobar"));   //lower case
    QCOMPARE(Utils::matchCaseReplacement("TESTPAD", "fooBar"), QString("FOOBAR"));   //upper case
    QCOMPARE(Utils::matchCaseReplacement("Testpad", "fooBar"), QString("Foobar"));   //capitalized
    QCOMPARE(Utils::matchCaseReplacement("tESTPAD", "fooBar"), QString("fOOBAR"));   //un-capitalized
    QCOMPARE(Utils::matchCaseReplacement("tEsTpAd", "fooBar"), QString("fooBar"));   //mixed case, use replacement as specified
    QCOMPARE(Utils::matchCaseReplacement("TeStPaD", "fooBar"), QString("fooBar"));   //mixed case, use replacement as specified

    //with common prefix
    QCOMPARE(Utils::matchCaseReplacement("pReFiXtestpad", "prefixfoobar"), QString("pReFiXfoobar"));   //lower case
    QCOMPARE(Utils::matchCaseReplacement("pReFiXTESTPAD", "prefixfoobar"), QString("pReFiXFOOBAR"));   //upper case
    QCOMPARE(Utils::matchCaseReplacement("pReFiXTestpad", "prefixfoobar"), QString("pReFiXFoobar"));   //capitalized
    QCOMPARE(Utils::matchCaseReplacement("pReFiXtESTPAD", "prefixfoobar"), QString("pReFiXfOOBAR"));   //un-capitalized
    QCOMPARE(Utils::matchCaseReplacement("pReFiXtEsTpAd", "prefixfoobar"), QString("pReFiXfoobar"));   //mixed case, use replacement as specified
    QCOMPARE(Utils::matchCaseReplacement("pReFiXTeStPaD", "prefixfoobar"), QString("pReFiXfoobar"));   //mixed case, use replacement as specified

    //with common suffix
    QCOMPARE(Utils::matchCaseReplacement("testpadSuFfIx", "foobarsuffix"), QString("foobarSuFfIx"));   //lower case
    QCOMPARE(Utils::matchCaseReplacement("TESTPADSuFfIx", "foobarsuffix"), QString("FOOBARSuFfIx"));   //upper case
    QCOMPARE(Utils::matchCaseReplacement("TestpadSuFfIx", "foobarsuffix"), QString("FoobarSuFfIx"));   //capitalized
    QCOMPARE(Utils::matchCaseReplacement("tESTPADSuFfIx", "foobarsuffix"), QString("fOOBARSuFfIx"));   //un-capitalized
    QCOMPARE(Utils::matchCaseReplacement("tEsTpAdSuFfIx", "foobarsuffix"), QString("foobarSuFfIx"));   //mixed case, use replacement as specified
    QCOMPARE(Utils::matchCaseReplacement("TeStPaDSuFfIx", "foobarsuffix"), QString("foobarSuFfIx"));   //mixed case, use replacement as specified

    //with common prefix and suffix
    QCOMPARE(Utils::matchCaseReplacement("pReFiXtestpadSuFfIx", "prefixfoobarsuffix"), QString("pReFiXfoobarSuFfIx"));   //lower case
    QCOMPARE(Utils::matchCaseReplacement("pReFiXTESTPADSuFfIx", "prefixfoobarsuffix"), QString("pReFiXFOOBARSuFfIx"));   //upper case
    QCOMPARE(Utils::matchCaseReplacement("pReFiXTestpadSuFfIx", "prefixfoobarsuffix"), QString("pReFiXFoobarSuFfIx"));   //capitalized
    QCOMPARE(Utils::matchCaseReplacement("pReFiXtESTPADSuFfIx", "prefixfoobarsuffix"), QString("pReFiXfOOBARSuFfIx"));   //un-capitalized
    QCOMPARE(Utils::matchCaseReplacement("pReFiXtEsTpAdSuFfIx", "prefixfoobarsuffix"), QString("pReFiXfoobarSuFfIx"));   //mixed case, use replacement as specified
    QCOMPARE(Utils::matchCaseReplacement("pReFiXTeStPaDSuFfIx", "prefixfoobarsuffix"), QString("pReFiXfoobarSuFfIx"));   //mixed case, use replacement as specified
}

void tst_FileSearch::acrossLines_data()
{
    QTest::addColumn<QString>("term");
    QTest::addColumn<int>("flags");
    QTest::addColumn<QString>("contents");
    QTest::addColumn<QList<Hit>>("expected");

    const int regex = FindRegularExpression;
    const QString text = "int a;\nint b;\nint c;\n";

    QTest::newRow("regex") << "a;\\nint b" << regex << text
        << QList<Hit>{{{1, 4}, {2, 5}, "int a;\nint b;"}};
    QTest::newRow("regex-crlf-in-pattern") << "a;\\r\\nint b" << regex << text
        << QList<Hit>{{{1, 4}, {2, 5}, "int a;\nint b;"}};
    QTest::newRow("regex-crlf-in-file") << "a;\\nint b" << regex
        << QString("int a;\r\nint b;\r\nint c;\r\n")
        << QList<Hit>{{{1, 4}, {2, 5}, "int a;\nint b;"}};
    QTest::newRow("three-lines") << "a;\\n.*\\n.*c" << regex << text
        << QList<Hit>{{{1, 4}, {3, 5}, "int a;\nint b;\nint c;"}};
    QTest::newRow("plain-literal-newline") << "a;\nint" << 0 << text
        << QList<Hit>{{{1, 4}, {2, 3}, "int a;\nint b;"}};
    QTest::newRow("plain-is-not-a-regex") << "a.\nint" << 0 << text << QList<Hit>{};
    QTest::newRow("case-insensitive") << "A;\\nINT" << regex << text
        << QList<Hit>{{{1, 4}, {2, 3}, "int a;\nint b;"}};
    QTest::newRow("case-sensitive") << "A;\\nint" << (regex | FindCaseSensitively) << text
        << QList<Hit>{};
    QTest::newRow("several") << "x\\ny" << regex << "x\ny\nx\ny\nxy"
        << QList<Hit>{{{1, 0}, {2, 1}, "x\ny"}, {{3, 0}, {4, 1}, "x\ny"}};
    QTest::newRow("whole-words-match") << "b;\\nint" << (regex | FindWholeWords) << text
        << QList<Hit>{{{2, 4}, {3, 3}, "int b;\nint c;"}};
    QTest::newRow("whole-words-reject") << "t b;\\nin" << (regex | FindWholeWords) << text
        << QList<Hit>{};
    QTest::newRow("line-anchors") << "^int b;\\n^int" << regex << text
        << QList<Hit>{{{2, 0}, {3, 3}, "int b;\nint c;"}};
    QTest::newRow("match-ends-after-newline") << "c;\\n" << regex << text
        << QList<Hit>{{{3, 4}, {4, 0}, "int c;\n"}};
}

void tst_FileSearch::acrossLines()
{
    QFETCH(QString, term);
    QFETCH(int, flags);
    QFETCH(QString, contents);
    QFETCH(QList<Hit>, expected);

    const QList<Hit> hits = searchAcross(term, FindFlags::fromInt(flags), contents);
    QCOMPARE(hits.size(), expected.size());
    for (int i = 0; i < expected.size(); ++i) {
        QCOMPARE(hits.at(i).begin.line, expected.at(i).begin.line);
        QCOMPARE(hits.at(i).begin.column, expected.at(i).begin.column);
        QCOMPARE(hits.at(i).end.line, expected.at(i).end.line);
        QCOMPARE(hits.at(i).end.column, expected.at(i).end.column);
        QCOMPARE(hits.at(i).lineText, expected.at(i).lineText);
    }
}

void tst_FileSearch::acrossLinesCapturedTexts()
{
    const auto userData = [](const QString &term, FindFlags flags) {
        QPromise<SearchResultItems> promise;
        const QFuture<SearchResultItems> future = promise.future();
        promise.start();
        Utils::searchInContents(promise, term, flags, FilePath::fromString("test.txt"),
                                "int a;\nint b;\n");
        promise.finish();
        QList<QStringList> data;
        for (const SearchResultItems &items : future.results()) {
            for (const SearchResultItem &item : items)
                data.append(item.userData().toStringList());
        }
        return data;
    };
    // The replacement of a search result expands the captures of a regular expression, but only
    // that: a plain text search leaves them empty, as the one for a single line does.
    QCOMPARE(userData("a;\nint", {}), (QList<QStringList>{QStringList()}));
    QCOMPARE(userData("(a);\nint", FindRegularExpression),
             (QList<QStringList>{QStringList{"a;\nint", "a"}}));
}

// The results of searching a file with the given contents for the term.
static SearchResultItems searchFile(const QString &fileName, const QByteArray &contents,
                                    const QString &term, FindFlags flags,
                                    const TextEncoding &encoding)
{
    QTemporaryDir dir;
    if (!dir.isValid())
        return {};
    const FilePath filePath = FilePath::fromString(dir.path()) / fileName;
    if (!filePath.writeFileContents(contents))
        return {};
    QFuture<SearchResultItems> future
        = Utils::findInFiles(term, FileListContainer({filePath}, {encoding}), flags, {});
    future.waitForFinished();
    SearchResultItems items;
    for (const SearchResultItems &result : future.results())
        items += result;
    return items;
}

void tst_FileSearch::binaryFileBytes_data()
{
    QTest::addColumn<QByteArray>("encodingName");
    QTest::addColumn<QByteArray>("contents");
    QTest::addColumn<QString>("term");
    QTest::addColumn<FindFlags>("flags");
    QTest::addColumn<qint64>("begin");
    QTest::addColumn<qint64>("end");

    const QByteArray utf8 = "UTF-8";
    const QString needle = "NEEDLE";
    QTest::newRow("first line") << utf8 << QByteArray("\x01\x02NEEDLE") << needle
                                << FindFlags() << qint64(2) << qint64(8);
    QTest::newRow("later line") << utf8 << QByteArray("ab\ncd\r\n\x01NEEDLE") << needle
                                << FindFlags() << qint64(8) << qint64(14);
    QTest::newRow("carriage return") << utf8 << QByteArray("ab\rcd\x01NEEDLE") << needle
                                     << FindFlags() << qint64(6) << qint64(12);
    QTest::newRow("invalid UTF-8") << utf8 << QByteArray("\n\xff\x80\xc3NEEDLE") << needle
                                   << FindFlags() << qint64(4) << qint64(10);
    QTest::newRow("truncated sequence in front") << utf8 << QByteArray("\xe2\x82NEEDLE")
                                                 << needle << FindFlags() << qint64(2)
                                                 << qint64(8);
    QTest::newRow("lead byte behind") << utf8 << QByteArray("\x01NEEDLE\xcc\x01") << needle
                                      << FindFlags() << qint64(1) << qint64(7);
    QTest::newRow("multi-byte UTF-8")
        << utf8 << QByteArray("\xc3\xa4\xe2\x82\xac\xf0\x9f\x98\x80NEEDLE") << needle
        << FindFlags() << qint64(9) << qint64(15);
    QTest::newRow("bytes above ASCII")
        << utf8 << QByteArray("\xff\xc3\x84x\xcc") << QString::fromUtf8("\xc3\x84x") << FindFlags()
        << qint64(1) << qint64(4);
    QTest::newRow("term above ASCII")
        << utf8 << QByteArray("\x01\xe4\xc3\xa4\xff") << QString::fromUtf8("\xc3\xa4")
        << FindFlags() << qint64(2) << qint64(4);
    QTest::newRow("term above ASCII in Latin-1")
        << QByteArray("ISO-8859-1") << QByteArray("\x01\xc3\xa4\xe4\xff")
        << QString::fromUtf8("\xc3\xa4") << FindFlags() << qint64(3) << qint64(4);
    QTest::newRow("byte order mark") << utf8 << QByteArray("\xef\xbb\xbfNEEDLE") << needle
                                     << FindFlags() << qint64(3) << qint64(9);
    QTest::newRow("Latin-1") << QByteArray("ISO-8859-1") << QByteArray("\xff\xc3\xa4NEEDLE")
                             << needle << FindFlags() << qint64(3) << qint64(9);
    QTest::newRow("UTF-16") << QByteArray("UTF-16LE")
                            << QByteArray("\x00\xd8\x01NEEDLEN\0E\0E\0D\0L\0E\0", 21) << needle
                            << FindFlags() << qint64(9) << qint64(21);
    QTest::newRow("NUL before a digit") << QByteArray("UTF-16LE")
                                        << QByteArray("\x01\x00N\0E\0E\0\n\0D\0L\0E\0" "1\0", 18)
                                        << "NEE\nDLE1" << FindFlags() << qint64(2) << qint64(18);
    QTest::newRow("invalid byte in the match") << utf8 << QByteArray("\xffNEEDLE") << ".NEEDLE"
                                               << FindFlags(FindRegularExpression) << qint64(0)
                                               << qint64(7);
    QTest::newRow("bytes in a regular expression")
        << utf8 << QByteArray("\x01\xe4\xc3\xa4\xff") << "\\x{c3}\\x{a4}"
        << FindFlags(FindRegularExpression) << qint64(2) << qint64(4);
    QTest::newRow("invalid byte after text") << utf8 << QByteArray("\x01" "bcd\xffNEEDLE")
                                             << ".NEEDLE" << FindFlags(FindRegularExpression)
                                             << qint64(4) << qint64(11);
    QTest::newRow("across lines") << utf8 << QByteArray("\x01NEE\r\nDLE\xcc") << "NEE\nDLE"
                                  << FindFlags() << qint64(1) << qint64(9);
    QTest::newRow("up to a line break") << utf8 << QByteArray("\x01NEEDLE\n\xcc")
                                        << "NEEDLE\\n" << FindFlags(FindRegularExpression)
                                        << qint64(1) << qint64(8);
    const QByteArray manyLines = QByteArray("x\n").repeated(800000);
    QTest::newRow("many lines") << utf8 << manyLines + "\x01NEEDLE" << needle << FindFlags()
                                << qint64(manyLines.size() + 1) << qint64(manyLines.size() + 7);
    const QByteArray longLine = QByteArray("\x01").repeated(2 * 1024 * 1024);
    QTest::newRow("long line") << utf8 << longLine + "NEEDLE\xcc" << needle << FindFlags()
                               << qint64(longLine.size()) << qint64(longLine.size() + 6);
}

// A match in a file that is not text is located by the bytes it covers, whatever the encoding
// it is read with.
void tst_FileSearch::binaryFileBytes()
{
    QFETCH(QByteArray, encodingName);
    QFETCH(QByteArray, contents);
    QFETCH(QString, term);
    QFETCH(FindFlags, flags);
    QFETCH(qint64, begin);
    QFETCH(qint64, end);

    const SearchResultItems items
        = searchFile("data.bin", contents, term, flags | FindCaseSensitively, encodingName);
    QCOMPARE(items.size(), 1);
    const std::optional<SearchResultItem::Bytes> bytes = items.first().bytes();
    QVERIFY(bytes);
    QCOMPARE(bytes->begin, begin);
    QCOMPARE(bytes->end, end);
}

// The bytes around the match show as printable ASCII or a dot.
void tst_FileSearch::binaryFileContext()
{
    const SearchResultItems items = searchFile("data.bin",
                                               "0123456789abcdefghij\x01NEEDLE\xff\nxyz",
                                               "NEEDLE", FindCaseSensitively, TextEncoding::Utf8);
    QCOMPARE(items.size(), 1);
    const std::optional<SearchResultItem::Bytes> bytes = items.first().bytes();
    QVERIFY(bytes);
    QCOMPARE(bytes->contextBegin, 5);
    QCOMPARE(bytes->context, QString::fromUtf8("56789abcdefghij\xc2\xb7NEEDLE\xc2\xb7\xc2\xb7xyz"));
}

// Case is ignored for each character of the term, not for the bytes as Latin-1 characters.
void tst_FileSearch::binaryFileIgnoresCase()
{
    // Upper and lower case "a" with umlaut in UTF-8, then the bytes of the lower case one with
    // the case of the first byte as a Latin-1 character changed
    const SearchResultItems items = searchFile(
        "data.bin",
        "\x01\xc3\x84\x01\xc3\xa4\x01\xe3\xa4\x01Needle",
        QString::fromUtf8("\xc3\xa4"),
        FindFlags(),
        TextEncoding::Utf8);
    QList<std::pair<qint64, qint64>> ranges;
    for (const SearchResultItem &item : items) {
        const std::optional<SearchResultItem::Bytes> bytes = item.bytes();
        QVERIFY(bytes);
        ranges.append({bytes->begin, bytes->end});
    }
    QCOMPARE(ranges, (QList<std::pair<qint64, qint64>>{{1, 3}, {4, 6}}));
    // Replaced as text, not as the match of a regular expression
    QCOMPARE(items.first().userData().toStringList(), QStringList());

    // In UTF-16BE, the "1" is a NUL byte and the byte of the digit
    const SearchResultItems utf16 = searchFile("data.bin", QByteArray("\x01\x01\x00\xc4\x00" "1", 6),
                                               QString::fromUtf8("\xc3\xa4" "1"), FindFlags(),
                                               QByteArray("UTF-16BE"));
    QCOMPARE(utf16.size(), 1);
    QVERIFY(utf16.first().bytes());
    QCOMPARE(utf16.first().bytes()->begin, 2);
    QCOMPARE(utf16.first().bytes()->end, 6);

    const SearchResultItems ascii
        = searchFile("data.bin", "\x01\xc3\x84\x01Needle", "nEEDLE", FindFlags(), TextEncoding::Utf8);
    QCOMPARE(ascii.size(), 1);
    QVERIFY(ascii.first().bytes());
    QCOMPARE(ascii.first().bytes()->begin, 4);
}

// A file can not hold a term that its encoding cannot represent, whatever the encoding puts in
// its place.
void tst_FileSearch::binaryFileTermNotInEncoding()
{
    const SearchResultItems items = searchFile(
        "data.bin",
        "\x01?\x80\xa4\xff",
        QString::fromUtf8("\xe2\x82\xac"),
        FindCaseSensitively,
        QByteArray("ISO-8859-1"));
    QCOMPARE(items.size(), 0);
}

void tst_FileSearch::manyMatchesOnOneLine()
{
    const int count = 200000;
    const SearchResultItems items = searchFile("data.bin", QByteArray("\x01\xff" "A").repeated(count),
                                               "A", FindCaseSensitively, TextEncoding::Utf8);
    QCOMPARE(items.size(), count);
    for (int i = 0; i < count; ++i) {
        const std::optional<SearchResultItem::Bytes> bytes = items.at(i).bytes();
        QVERIFY(bytes);
        QCOMPARE(bytes->begin, 3 * i + 2);
        QCOMPARE(bytes->end, 3 * i + 3);
    }
}

void tst_FileSearch::textFileHasNoBytes()
{
    const SearchResultItems items = searchFile("data.txt", "some text\nwith a NEEDLE\n",
                                               "NEEDLE", FindCaseSensitively, TextEncoding::Utf8);
    QCOMPARE(items.size(), 1);
    QVERIFY(!items.first().bytes());
}

void tst_FileSearch::textFileWithoutSuffixHasNoBytes()
{
    const SearchResultItems items = searchFile("notes", "some text\nwith a NEEDLE\n",
                                               "NEEDLE", FindCaseSensitively, TextEncoding::Utf8);
    QCOMPARE(items.size(), 1);
    QVERIFY(!items.first().bytes());
}

QTEST_GUILESS_MAIN(tst_FileSearch)

#include "tst_filesearch.moc"
