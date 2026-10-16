// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include <QList>
#include <QMetaType>
#include <QObject>
#include <QPromise>
#include <QTest>
#include <QPromise>
#include <QRandomGenerator>
#include <QTextDocument>
#include <QTextBlock>

#include <utils/differ.h>

Q_DECLARE_METATYPE(Utils::Diff)

using namespace Utils;

QT_BEGIN_NAMESPACE
namespace QTest {
    template<>
    char *toString(const Diff &diff)
    {
        QByteArray ba = diff.toString().toUtf8();
        return qstrdup(ba.data());
    }
}

namespace QTest {
    template<>
    char *toString(const QList<Diff> &diffList)
    {
        QByteArray ba = "QList(" + QByteArray::number(diffList.count()) + " diffs:";
        for (int i = 0; i < diffList.count(); i++) {
            if (i > 0)
                ba += ",";
            ba += " " + QByteArray::number(i + 1) + ". " + diffList.at(i).toString().toUtf8();
        }
        ba += ")";
        return qstrdup(ba.data());
    }
}
QT_END_NAMESPACE


class tst_Differ: public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void preprocess_data();
    void preprocess();
    void myers_data();
    void myers();
    void defaultMatchesMyers_data();
    void defaultMatchesMyers();
    void merge_data();
    void merge();
    void cleanupSemantics_data();
    void cleanupSemantics();
    void cleanupLineDiffSemantics_data();
    void cleanupLineDiffSemantics();
    void cleanupLineDiffSemanticsWithDiffer();
    void cleanupSemanticsLossless_data();
    void cleanupSemanticsLossless();
    void diffBetweenEqualitiesRepeatedSubstrings_data();
    void diffBetweenEqualitiesRepeatedSubstrings();
    void largeUnifiedDiff_data();
    void largeUnifiedDiff();
    void cancellation_data();
    void cancellation();
    void patience_data();
    void patience();
    void patienceLinesUpUniqueLines();
    void histogramFunctionExtraction();
    void histogramPrefersRarerAnchors();
    void histogramRoundTrip();
    void histogramCancellation();
};

// The lines of these two texts repeat, so the smallest set of changes is not
// unique: the Myers diff removes a fragment spanning two of the repeated lines,
// while the patience diff lines the two sides up at the lines that occur once on
// each side and removes a whole line between them.
static QString repeatedLinesText1()
{
    return QStringList{"beginBlock();", "step();", "flush();", "check();", "step();", "check();",
                       "step();", "notify();", "check();", "", "notify();", "flush();"}
               .join('\n')
           + '\n';
}

static QString repeatedLinesText2()
{
    return QStringList{"beginBlock();", "step();", "flush();", "endBlock();", "step();", "step();",
                       "notify();", "check();", "", "flush();"}
               .join('\n')
           + '\n';
}

// the text one side of the diff spells out: the equalities plus its own changes
static QString textOfSide(const QList<Diff> &diffList, Diff::Command side)
{
    QString text;
    for (const Diff &diff : diffList) {
        if (diff.command == Diff::Equal || diff.command == side)
            text += diff.text;
    }
    return text;
}

void tst_Differ::largeUnifiedDiff_data()
{
    QTest::addColumn<bool>("reverse");
    QTest::addColumn<bool>("patience");
    QTest::addColumn<int>("lineCount");
    for (bool reverse : {false, true}) {
        for (bool patience : {false, true}) {
            for (int lineCount : {32766, 32767, 32768, 40000, 65533, 65535, 65536, 70000}) {
                QTest::addRow("reverse%d-patience%d-lines%d", reverse, patience, lineCount)
                    << reverse << patience << lineCount;
            }
        }
    }
}

void tst_Differ::largeUnifiedDiff()
{
    QFETCH(bool, reverse);
    QFETCH(bool, patience);
    QFETCH(int, lineCount);
    QString left;
    for (int i = 0; i < lineCount; ++i)
        left += QString("line %1\n").arg(i);
    QString right = left;
    right.replace("line 2\n", "changed 2\n");
    right.replace(QString("line %1\n").arg(lineCount - 2), "changed near end\n");
    right += "additional line\n";
    if (reverse)
        left.swap(right);
    Differ differ;
    differ.setDiffAlgorithm(patience ? Differ::Patience : Differ::Myers);
    const QList<Diff> result = differ.unifiedDiff(left, right);
    QCOMPARE(textOfSide(result, Diff::Delete), left);
    QCOMPARE(textOfSide(result, Diff::Insert), right);
    QVERIFY(std::any_of(result.cbegin(), result.cend(), [](const Diff &diff) {
        return diff.command == Diff::Equal && diff.text.contains("line 100\n");
    }));
    if (lineCount == 40000) {
        QString removed;
        QString added;
        for (const Diff &diff : result) {
            if (diff.command == Diff::Delete)
                removed += diff.text;
            if (diff.command == Diff::Insert)
                added += diff.text;
        }
        const QString original = "line 2\nline 39998\n";
        const QString replacement = "changed 2\nchanged near end\nadditional line\n";
        QCOMPARE(removed, reverse ? replacement : original);
        QCOMPARE(added, reverse ? original : replacement);
    }
    const QList<Diff> refined = differ.diff(left, right);
    QCOMPARE(textOfSide(refined, Diff::Delete), left);
    QCOMPARE(textOfSide(refined, Diff::Insert), right);
    QCOMPARE(differ.unifiedDiff(left, left), QList<Diff>{Diff(Diff::Equal, left)});
}

void tst_Differ::cancellation_data()
{
    QTest::addColumn<int>("operation");
    QTest::newRow("diff") << 0;
    QTest::newRow("unified-diff") << 1;
    QTest::newRow("whitespace-reduced") << 2;
    QTest::newRow("ignore-whitespace") << 3;
    QTest::newRow("between-equalities") << 4;
}

void tst_Differ::cancellation()
{
    QFETCH(int, operation);
    QPromise<void> promise;
    promise.start();
    QFuture<void> future = promise.future();
    future.cancel();
    Differ differ(future);
    if (operation == 0) {
        QVERIFY(differ.diff("unchanged", "unchanged").isEmpty());
    } else if (operation == 1) {
        QVERIFY(differ.unifiedDiff("unchanged\n", "unchanged\n").isEmpty());
    } else {
        QList<Diff> left = {Diff(Diff::Equal, "previous result")};
        QList<Diff> right = left;
        const QList<Diff> leftInput = {Diff(Diff::Equal, "unchanged\n"),
                                      Diff(Diff::Delete, "a = 1;\n")};
        const QList<Diff> rightInput = {Diff(Diff::Equal, "unchanged\n"),
                                       Diff(Diff::Insert, "a  = 2;\n")};
        if (operation == 2) {
            Differ::diffWithWhitespaceReduced("a = 1;\n", "a  = 2;\n", &left, &right, future);
        } else if (operation == 3) {
            Differ::ignoreWhitespaceBetweenEqualities(leftInput, rightInput, &left, &right, future);
        } else {
            Differ::diffBetweenEqualities(leftInput, rightInput, &left, &right, future);
        }
        QVERIFY(left.isEmpty());
        QVERIFY(right.isEmpty());
    }
    promise.finish();
}

void tst_Differ::patience_data()
{
    QTest::addColumn<QString>("text1");
    QTest::addColumn<QString>("text2");
    QTest::addColumn<QList<Diff>>("expected");

    QTest::newRow("Null texts") << QString() << QString() << QList<Diff>();
    QTest::newRow("Equal texts") << QString("a\nb\n") << QString("a\nb\n")
                                 << QList<Diff>{Diff(Diff::Equal, "a\nb\n")};
    QTest::newRow("All inserted") << QString() << QString("a\nb\n")
                                  << QList<Diff>{Diff(Diff::Insert, "a\nb\n")};
    QTest::newRow("All deleted") << QString("a\nb\n") << QString()
                                 << QList<Diff>{Diff(Diff::Delete, "a\nb\n")};
    // the common prefix covers all of the shorter text, so what is left of the
    // longer one is answered before any anchor is looked for
    QTest::newRow("Trimmed to nothing") << QString("x\nx\nx\n") << QString("x\nx\n")
                                        << QList<Diff>{Diff(Diff::Equal, "x\nx\n"),
                                                       Diff(Diff::Delete, "x\n")};
    // no symbol is unique on both sides here either, but nothing is trimmed
    // away first, so this is the region-without-anchors case
    QTest::newRow("No anchors at all") << QString("a\nb\na\n") << QString("b\na\nb\n")
                                       << QList<Diff>{Diff(Diff::Delete, "a\n"),
                                                      Diff(Diff::Equal, "b\na\n"),
                                                      Diff(Diff::Insert, "b\n")};
    // a changed line is still diffed character wise between its anchors
    QTest::newRow("Modified line") << QString("one\ntwo\nthree\n")
                                   << QString("one\ntwo changed\nthree\n")
                                   << QList<Diff>{Diff(Diff::Equal, "one\ntwo"),
                                                  Diff(Diff::Insert, " changed"),
                                                  Diff(Diff::Equal, "\nthree\n")};
    QTest::newRow("Repeated lines")
        << repeatedLinesText1() << repeatedLinesText2()
        << QList<Diff>{Diff(Diff::Equal, "beginBlock();\nstep();\nflush();\n"),
                       Diff(Diff::Delete, "ch"),
                       Diff(Diff::Equal, "e"),
                       Diff(Diff::Insert, "ndBlo"),
                       Diff(Diff::Equal, "ck();\nstep();\n"),
                       Diff(Diff::Delete, "check();\n"),
                       Diff(Diff::Equal, "step();\nnotify();\ncheck();\n"),
                       Diff(Diff::Delete, "\nnotify();"),
                       Diff(Diff::Equal, "\nflush();\n")};
}

void tst_Differ::patience()
{
    QFETCH(QString, text1);
    QFETCH(QString, text2);
    QFETCH(QList<Diff>, expected);

    Differ differ;
    differ.setDiffAlgorithm(Differ::Patience);
    const QList<Diff> result = differ.diff(text1, text2);
    QCOMPARE(result, expected);
    // whatever the alignment, the two sides must spell out the inputs again
    QCOMPARE(textOfSide(result, Diff::Delete), text1);
    QCOMPARE(textOfSide(result, Diff::Insert), text2);
}

void tst_Differ::patienceLinesUpUniqueLines()
{
    const QString text1 = repeatedLinesText1();
    const QString text2 = repeatedLinesText2();

    // the removed line is removed as a whole line ...
    Differ patienceDiffer;
    patienceDiffer.setDiffAlgorithm(Differ::Patience);
    QVERIFY(patienceDiffer.diff(text1, text2).contains(Diff(Diff::Delete, "check();\n")));

    // ... which the Myers diff, free to pick any of the equally small sets of
    // changes, does not do here: this is what the option is good for
    Differ myersDiffer;
    QCOMPARE(myersDiffer.diffAlgorithm(), Differ::Myers);
    QVERIFY(!myersDiffer.diff(text1, text2).contains(Diff(Diff::Delete, "check();\n")));
}

void tst_Differ::histogramFunctionExtraction()
{
    const QString queryBefore = "    QString realQuery = query.trimmed();\n"
                                "    if (realQuery.isEmpty()) {\n"
                                "        realQuery = \"status:open\";\n"
                                "        const QString user = m_server->user.userName;\n"
                                "        if (!user.isEmpty())\n"
                                "            realQuery += user;\n"
                                "    }\n";
    const QString queryAfter = "    QString realQuery = query.trimmed();\n"
                               "    if (realQuery.isEmpty()) {\n"
                               "        realQuery = \"NOT (status:merged OR status:abandoned)\";\n"
                               "        const QString user = server.user.userName;\n"
                               "        if (!user.isEmpty())\n"
                               "            realQuery += user;\n"
                               "    }\n";
    const QString refresh = "void refresh()\n{\n    clearData();\n    setServer();\n\n";
    const QString tail = "\n    FilePath binary;\n    QStringList arguments;\n}\n";
    const QString before = refresh + queryBefore + tail;
    const QString after = "static QString gerritQuery()\n{\n" + queryAfter
                          + "    return realQuery;\n}\n\n" + refresh
                          + "    const QString realQuery = gerritQuery();\n" + tail;
    Differ differ;
    differ.setDiffAlgorithm(Differ::Histogram);
    const QList<Diff> result = differ.unifiedDiff(before, after);
    QCOMPARE(textOfSide(result, Diff::Delete), before);
    QCOMPARE(textOfSide(result, Diff::Insert), after);
    QVERIFY(result.contains(Diff(Diff::Equal, refresh)));
    differ.setDiffAlgorithm(Differ::Patience);
    QVERIFY(!differ.unifiedDiff(before, after).contains(Diff(Diff::Equal, refresh)));
}

void tst_Differ::histogramPrefersRarerAnchors()
{
    const QString before = "common\ncommon\nrare\n";
    const QString after = "rare\ncommon\ncommon\n";
    Differ differ;
    differ.setDiffAlgorithm(Differ::Histogram);
    const QList<Diff> result = differ.unifiedDiff(before, after);
    QVERIFY(result.contains(Diff(Diff::Equal, "rare\n")));
    QCOMPARE(textOfSide(result, Diff::Delete), before);
    QCOMPARE(textOfSide(result, Diff::Insert), after);
}

void tst_Differ::histogramRoundTrip()
{
    Differ differ;
    differ.setDiffAlgorithm(Differ::Histogram);
    QRandomGenerator random(12345);
    for (int test = 0; test < 500; ++test) {
        QString before;
        QString after;
        for (int i = random.bounded(80); i > 0; --i)
            before += QString(QChar('a' + random.bounded(5))) + '\n';
        for (int i = random.bounded(80); i > 0; --i)
            after += QString(QChar('a' + random.bounded(5))) + '\n';
        if (!before.isEmpty() && random.bounded(2))
            before.chop(1);
        if (!after.isEmpty() && random.bounded(2))
            after.chop(1);
        const QList<Diff> result = differ.unifiedDiff(before, after);
        QCOMPARE(textOfSide(result, Diff::Delete), before);
        QCOMPARE(textOfSide(result, Diff::Insert), after);
        const QList<Diff> refined = differ.diff(before, after);
        QCOMPARE(textOfSide(refined, Diff::Delete), before);
        QCOMPARE(textOfSide(refined, Diff::Insert), after);
    }
    const QString before = QString("a\nb\n").repeated(100);
    const QString after = QString("b\na\n").repeated(100);
    const QList<Diff> repeated = differ.unifiedDiff(before, after);
    QCOMPARE(textOfSide(repeated, Diff::Delete), before);
    QCOMPARE(textOfSide(repeated, Diff::Insert), after);

    differ.setDiffMode(Differ::CharMode);
    Differ myers;
    myers.setDiffMode(Differ::CharMode);
    QCOMPARE(differ.diff("abcde", "bcdef"), myers.diff("abcde", "bcdef"));
}

void tst_Differ::defaultMatchesMyers_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<QString>("before");
    QTest::addColumn<QString>("after");

    const QString longText = QString("a\nb\nc\nd\n").repeated(625);
    const QString shortText = QString("b\na\nd\nc\n").repeated(6);
    for (Differ::DiffMode mode : {Differ::CharMode, Differ::WordMode, Differ::LineMode}) {
        QTest::newRow(qPrintable(QString("%1 long-short").arg(mode)))
            << int(mode) << longText << shortText;
        QTest::newRow(qPrintable(QString("%1 short-long").arg(mode)))
            << int(mode) << shortText << longText;
    }
}

void tst_Differ::defaultMatchesMyers()
{
    QFETCH(int, mode);
    QFETCH(QString, before);
    QFETCH(QString, after);

    Differ defaultDiffer;
    defaultDiffer.setDiffMode(Differ::DiffMode(mode));
    defaultDiffer.setDiffAlgorithm(Differ::Default);
    Differ myers;
    myers.setDiffMode(Differ::DiffMode(mode));
    myers.setDiffAlgorithm(Differ::Myers);
    QCOMPARE(defaultDiffer.diff(before, after), myers.diff(before, after));
    QCOMPARE(defaultDiffer.unifiedDiff(before, after), myers.unifiedDiff(before, after));
}

void tst_Differ::histogramCancellation()
{
    QPromise<void> promise;
    promise.start();
    QFuture<void> future = promise.future();
    future.cancel();
    Differ differ(future);
    differ.setDiffAlgorithm(Differ::Histogram);
    QVERIFY(differ.unifiedDiff("a\nb\nc\n", "c\nb\na\n").isEmpty());
    promise.finish();
}

void tst_Differ::preprocess_data()
{
    QTest::addColumn<QString>("text1");
    QTest::addColumn<QString>("text2");
    QTest::addColumn<QList<Diff> >("expected");

    QTest::newRow("Null texts") << QString() << QString() << QList<Diff>();
    QTest::newRow("Empty texts") << QString("") << QString("") << QList<Diff>();
    QTest::newRow("Null and empty text") << QString() << QString("") << QList<Diff>();
    QTest::newRow("Empty and null text") << QString("") << QString() << QList<Diff>();
    QTest::newRow("Simple delete") << QString("A") << QString() << (QList<Diff>() << Diff(Diff::Delete, QString("A")));
    QTest::newRow("Simple insert") << QString() << QString("A") << (QList<Diff>() << Diff(Diff::Insert, QString("A")));
    QTest::newRow("Simple equal") << QString("A") << QString("A") << (QList<Diff>()
               << Diff(Diff::Equal, QString("A")));
    QTest::newRow("Common prefix 1") << QString("ABCD") << QString("AB") << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Delete, QString("CD")));
    QTest::newRow("Common prefix 2") << QString("AB") << QString("ABCD") << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CD")));
    QTest::newRow("Common suffix 1") << QString("ABCD") << QString("CD") << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Equal, QString("CD")));
    QTest::newRow("Common suffix 2") << QString("CD") << QString("ABCD") << (QList<Diff>()
               << Diff(Diff::Insert, QString("AB"))
               << Diff(Diff::Equal, QString("CD")));
    QTest::newRow("Common prefix and suffix 1") << QString("ABCDEF") << QString("ABEF") << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Delete, QString("CD"))
               << Diff(Diff::Equal, QString("EF")));
    QTest::newRow("Common prefix and suffix 2") << QString("ABEF") << QString("ABCDEF") << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Equal, QString("EF")));
    QTest::newRow("Two edits 1") << QString("ABCDEF") << QString("ACDF") << (QList<Diff>()
               << Diff(Diff::Equal, QString("A")) // prefix
               << Diff(Diff::Delete, QString("B"))
               << Diff(Diff::Equal, QString("CD")) // CD inside BCDE
               << Diff(Diff::Delete, QString("E"))
               << Diff(Diff::Equal, QString("F"))); // suffix
    QTest::newRow("Two edits 2") << QString("ACDF") << QString("ABCDEF") << (QList<Diff>()
               << Diff(Diff::Equal, QString("A")) // prefix
               << Diff(Diff::Insert, QString("B"))
               << Diff(Diff::Equal, QString("CD")) // CD inside BCDE
               << Diff(Diff::Insert, QString("E"))
               << Diff(Diff::Equal, QString("F"))); // suffix
    QTest::newRow("Single char not in the other text 1") << QString("ABCDEF") << QString("AXF") << (QList<Diff>()
               << Diff(Diff::Equal, QString("A")) // prefix
               << Diff(Diff::Delete, QString("BCDE"))
               << Diff(Diff::Insert, QString("X")) // single char not in the other text
               << Diff(Diff::Equal, QString("F"))); // suffix
    QTest::newRow("Single char not in the other text 2") << QString("AXF") << QString("ABCDEF") << (QList<Diff>()
               << Diff(Diff::Equal, QString("A")) // prefix
               << Diff(Diff::Delete, QString("X")) // single char not in the other text
               << Diff(Diff::Insert, QString("BCDE"))
               << Diff(Diff::Equal, QString("F"))); // suffix
}

void tst_Differ::preprocess()
{
    QFETCH(QString, text1);
    QFETCH(QString, text2);
    QFETCH(QList<Diff>, expected);

    Differ differ;
    QList<Diff> result = differ.diff(text1, text2);
    QCOMPARE(result, expected);
}

void tst_Differ::myers_data()
{
    QTest::addColumn<QString>("text1");
    QTest::addColumn<QString>("text2");
    QTest::addColumn<QList<Diff> >("expected");

    QTest::newRow("Myers 1") << QString("XAXCXABC") << QString("ABCY") << (QList<Diff>()
               << Diff(Diff::Delete, QString("XAXCX"))
               << Diff(Diff::Equal, QString("ABC"))
               << Diff(Diff::Insert, QString("Y")));
}

void tst_Differ::myers()
{
    QFETCH(QString, text1);
    QFETCH(QString, text2);
    QFETCH(QList<Diff>, expected);

    Differ differ;
    QList<Diff> result = differ.diff(text1, text2);
    QCOMPARE(result, expected);
}

void tst_Differ::merge_data()
{
    QTest::addColumn<QList<Diff> >("input");
    QTest::addColumn<QList<Diff> >("expected");

    QTest::newRow("Remove null insert")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString()))
               << QList<Diff>();
    QTest::newRow("Remove null delete")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString()))
               << QList<Diff>();
    QTest::newRow("Remove null equal")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString()))
               << QList<Diff>();
    QTest::newRow("Remove empty insert")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("")))
               << QList<Diff>();
    QTest::newRow("Remove empty delete")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("")))
               << QList<Diff>();
    QTest::newRow("Remove empty equal")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("")))
               << QList<Diff>();
    QTest::newRow("Remove empty inserts")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString(""))
               << Diff(Diff::Insert, QString()))
               << QList<Diff>();
    QTest::newRow("Remove empty deletes")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString(""))
               << Diff(Diff::Delete, QString()))
               << QList<Diff>();
    QTest::newRow("Remove empty equals")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString(""))
               << Diff(Diff::Equal, QString()))
               << QList<Diff>();
    QTest::newRow("Remove empty inserts / deletes / equals")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString(""))
               << Diff(Diff::Delete, QString(""))
               << Diff(Diff::Equal, QString(""))
               << Diff(Diff::Insert, QString())
               << Diff(Diff::Delete, QString())
               << Diff(Diff::Equal, QString()))
               << QList<Diff>();
    QTest::newRow("Two equals")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Equal, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD")));
    QTest::newRow("Two deletes")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Delete, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCD")));
    QTest::newRow("Two inserts")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("AB"))
               << Diff(Diff::Insert, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("ABCD")));
    QTest::newRow("Change order of insert / delete")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("AB"))
               << Diff(Diff::Delete, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("CD"))
               << Diff(Diff::Insert, QString("AB")));
    QTest::newRow("Squash into equal 1")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("AB"))
               << Diff(Diff::Delete, QString("AB")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB")));
    QTest::newRow("Squash into equal 2")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("A"))
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Insert, QString("B"))
               << Diff(Diff::Delete, QString("D"))
               << Diff(Diff::Insert, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD")));
    QTest::newRow("Prefix and suffix detection 1")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("A"))
               << Diff(Diff::Insert, QString("ABC"))
               << Diff(Diff::Delete, QString("DC")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("D"))
               << Diff(Diff::Insert, QString("B"))
               << Diff(Diff::Equal, QString("C")));
    QTest::newRow("Prefix and suffix detection 2")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("X"))
               << Diff(Diff::Delete, QString("A"))
               << Diff(Diff::Insert, QString("ABC"))
               << Diff(Diff::Delete, QString("DC"))
               << Diff(Diff::Equal, QString("Y")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("XA"))
               << Diff(Diff::Delete, QString("D"))
               << Diff(Diff::Insert, QString("B"))
               << Diff(Diff::Equal, QString("CY")));
    QTest::newRow("Merge inserts")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("AB"))
               << Diff(Diff::Delete, QString("CD"))
               << Diff(Diff::Insert, QString("EF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("CD"))
               << Diff(Diff::Insert, QString("ABEF")));
    QTest::newRow("Merge deletes")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Delete, QString("EF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABEF"))
               << Diff(Diff::Insert, QString("CD")));
    QTest::newRow("Merge many")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Equal, QString("B"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Delete, QString("EF"))
               << Diff(Diff::Insert, QString("GH"))
               << Diff(Diff::Delete, QString("IJ"))
               << Diff(Diff::Equal, QString("K"))
               << Diff(Diff::Equal, QString("L")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Delete, QString("EFIJ"))
               << Diff(Diff::Insert, QString("CDGH"))
               << Diff(Diff::Equal, QString("KL")));
    QTest::newRow("Don't merge")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Equal, QString("EF"))
               << Diff(Diff::Delete, QString("GH"))
               << Diff(Diff::Insert, QString("IJ")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Equal, QString("EF"))
               << Diff(Diff::Delete, QString("GH"))
               << Diff(Diff::Insert, QString("IJ")));
    QTest::newRow("Squash equalities surrounding insert sliding edit left")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CDAB"))
               << Diff(Diff::Equal, QString("EF")))
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("ABCD"))
               << Diff(Diff::Equal, QString("ABEF")));
    QTest::newRow("Squash equalities surrounding insert sliding edit right")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CDEF"))
               << Diff(Diff::Equal, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD"))
               << Diff(Diff::Insert, QString("EFCD")));
    QTest::newRow("Squash equalities surrounding delete sliding edit left")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Delete, QString("CDAB"))
               << Diff(Diff::Equal, QString("EF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCD"))
               << Diff(Diff::Equal, QString("ABEF")));
    QTest::newRow("Squash equalities surrounding delete sliding edit right")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Delete, QString("CDEF"))
               << Diff(Diff::Equal, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD"))
               << Diff(Diff::Delete, QString("EFCD")));
    QTest::newRow("Squash equalities complex 1")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CDGH"))
               << Diff(Diff::Equal, QString("CD"))
               << Diff(Diff::Insert, QString("EFIJ"))
               << Diff(Diff::Equal, QString("EF")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD"))
               << Diff(Diff::Insert, QString("GHCDEFIJ"))
               << Diff(Diff::Equal, QString("EF")));
    QTest::newRow("Squash equalities complex 2")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CDGH"))
               << Diff(Diff::Equal, QString("CD"))
               << Diff(Diff::Delete, QString("EFIJ"))
               << Diff(Diff::Equal, QString("EF")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD"))
               << Diff(Diff::Delete, QString("EFIJ"))
               << Diff(Diff::Insert, QString("GHCD"))
               << Diff(Diff::Equal, QString("EF")));
    QTest::newRow("Squash equalities complex 3")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CDEF"))
               << Diff(Diff::Equal, QString("CD"))
               << Diff(Diff::Insert, QString("GH")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCD"))
               << Diff(Diff::Insert, QString("EFCDGH")));
    QTest::newRow("Squash equalities complex 4")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("CDEF"))
               << Diff(Diff::Equal, QString("CD"))
               << Diff(Diff::Insert, QString("GH"))
               << Diff(Diff::Equal, QString("EF"))
               << Diff(Diff::Insert, QString("IJ"))
               << Diff(Diff::Equal, QString("CD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABCDEFCD"))
               << Diff(Diff::Insert, QString("GHEFIJCD")));
}

void tst_Differ::merge()
{
    QFETCH(QList<Diff>, input);
    QFETCH(QList<Diff>, expected);

    QList<Diff> result = Differ::merge(input);
    QCOMPARE(result, expected);
}

void tst_Differ::cleanupSemantics_data()
{
    QTest::addColumn<QList<Diff> >("input");
    QTest::addColumn<QList<Diff> >("expected");

    QTest::newRow("Empty")
               << QList<Diff>()
               << QList<Diff>();
    QTest::newRow("Don't cleanup 1")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Equal, QString("EF"))
               << Diff(Diff::Delete, QString("G")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Insert, QString("CD"))
               << Diff(Diff::Equal, QString("EF"))
               << Diff(Diff::Delete, QString("G")));
    QTest::newRow("Don't cleanup 2")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Insert, QString("DEF"))
               << Diff(Diff::Equal, QString("GHIJ"))
               << Diff(Diff::Delete, QString("KLMN")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Insert, QString("DEF"))
               << Diff(Diff::Equal, QString("GHIJ"))
               << Diff(Diff::Delete, QString("KLMN")));
    QTest::newRow("Don't cleanup 3")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Insert, QString("DEF"))
               << Diff(Diff::Equal, QString("GHIJ"))
               << Diff(Diff::Delete, QString("KLMNO"))
               << Diff(Diff::Insert, QString("PQRST")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Insert, QString("DEF"))
               << Diff(Diff::Equal, QString("GHIJ"))
               << Diff(Diff::Delete, QString("KLMNO"))
               << Diff(Diff::Insert, QString("PQRST")));
    QTest::newRow("Don't cleanup 4")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("DE"))
               << Diff(Diff::Delete, QString("F")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("DE"))
               << Diff(Diff::Delete, QString("F")));
    QTest::newRow("Simple cleanup")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("A"))
               << Diff(Diff::Equal, QString("B"))
               << Diff(Diff::Delete, QString("C")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Insert, QString("B")));
    QTest::newRow("Backward cleanup")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("AB"))
               << Diff(Diff::Equal, QString("CD"))
               << Diff(Diff::Delete, QString("E"))
               << Diff(Diff::Equal, QString("F"))
               << Diff(Diff::Insert, QString("G")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCDEF"))
               << Diff(Diff::Insert, QString("CDFG")));
    QTest::newRow("Multi cleanup")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("A"))
               << Diff(Diff::Equal, QString("B"))
               << Diff(Diff::Delete, QString("C"))
               << Diff(Diff::Insert, QString("D"))
               << Diff(Diff::Equal, QString("E"))
               << Diff(Diff::Insert, QString("F"))
               << Diff(Diff::Equal, QString("G"))
               << Diff(Diff::Delete, QString("H"))
               << Diff(Diff::Insert, QString("I")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("BCEGH"))
               << Diff(Diff::Insert, QString("ABDEFGI")));
    QTest::newRow("Fraser's example")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("H"))
               << Diff(Diff::Insert, QString("My g"))
               << Diff(Diff::Equal, QString("over"))
               << Diff(Diff::Delete, QString("i"))
               << Diff(Diff::Equal, QString("n"))
               << Diff(Diff::Delete, QString("g"))
               << Diff(Diff::Insert, QString("ment")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("Hovering"))
               << Diff(Diff::Insert, QString("My government")));
    QTest::newRow("Overlap keep without equality")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCXXX"))
               << Diff(Diff::Insert, QString("XXXDEF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCXXX"))
               << Diff(Diff::Insert, QString("XXXDEF")));
    QTest::newRow("Overlap remove equality")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("XXX"))
               << Diff(Diff::Insert, QString("DEF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCXXX"))
               << Diff(Diff::Insert, QString("XXXDEF")));
    QTest::newRow("Overlap add equality")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCXXXX"))
               << Diff(Diff::Insert, QString("XXXXDEF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("XXXX"))
               << Diff(Diff::Insert, QString("DEF")));
    QTest::newRow("Overlap keep equality")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("XXXX"))
               << Diff(Diff::Insert, QString("DEF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("XXXX"))
               << Diff(Diff::Insert, QString("DEF")));
    QTest::newRow("Reverse overlap keep without equality")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("XXXABC"))
               << Diff(Diff::Insert, QString("DEFXXX")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("XXXABC"))
               << Diff(Diff::Insert, QString("DEFXXX")));
    QTest::newRow("Reverse overlap remove equality")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("ABC"))
               << Diff(Diff::Equal, QString("XXX"))
               << Diff(Diff::Delete, QString("DEF")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("XXXDEF"))
               << Diff(Diff::Insert, QString("ABCXXX")));
    QTest::newRow("Reverse overlap add equality")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("XXXXABC"))
               << Diff(Diff::Insert, QString("DEFXXXX")))
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("DEF"))
               << Diff(Diff::Equal, QString("XXXX"))
               << Diff(Diff::Delete, QString("ABC")));
    QTest::newRow("Reverse overlap keep equality")
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("ABC"))
               << Diff(Diff::Equal, QString("XXXX"))
               << Diff(Diff::Delete, QString("DEF")))
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("ABC"))
               << Diff(Diff::Equal, QString("XXXX"))
               << Diff(Diff::Delete, QString("DEF")));
    QTest::newRow("Two overlaps")
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABCDEFG"))
               << Diff(Diff::Insert, QString("DEFGHIJKLM"))
               << Diff(Diff::Equal, QString("NOPQR"))
               << Diff(Diff::Delete, QString("STU"))
               << Diff(Diff::Insert, QString("TUVW")))
               << (QList<Diff>()
               << Diff(Diff::Delete, QString("ABC"))
               << Diff(Diff::Equal, QString("DEFG"))
               << Diff(Diff::Insert, QString("HIJKLM"))
               << Diff(Diff::Equal, QString("NOPQR"))
               << Diff(Diff::Delete, QString("S"))
               << Diff(Diff::Equal, QString("TU"))
               << Diff(Diff::Insert, QString("VW")));
    // All ambiguous tests below should return the same result, but they don't.
    QTest::newRow("Ambiguous 1")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W  "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("Z"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W  "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("Z"))
               << Diff(Diff::Equal, QString("B")));
    QTest::newRow("Ambiguous 2")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString(" Z"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X  Y"))
               << Diff(Diff::Insert, QString("W    Z"))
               << Diff(Diff::Equal, QString("B")));
    QTest::newRow("Ambiguous 3")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W"))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("  Z"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W"))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("  Z"))
               << Diff(Diff::Equal, QString("B")));
}

void tst_Differ::cleanupSemantics()
{
    QFETCH(QList<Diff>, input);
    QFETCH(QList<Diff>, expected);

    QList<Diff> result = Differ::cleanupSemantics(input);
    QCOMPARE(result, expected);
}

void tst_Differ::cleanupLineDiffSemantics_data()
{
    QTest::addColumn<QList<Diff> >("input");
    QTest::addColumn<QList<Diff> >("expected");

    QTest::newRow("Insertion between partial lines")
            << (QList<Diff>()
                << Diff(Diff::Equal, "prefix\n* ")
                << Diff(Diff::Insert, "(K)Ubuntu Linux 26.04\n* ")
                << Diff(Diff::Equal, "macOS 13 or later"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "prefix\n")
                << Diff(Diff::Insert, "* (K)Ubuntu Linux 26.04\n")
                << Diff(Diff::Equal, "* macOS 13 or later"));

    QTest::newRow("Deletion between partial lines")
            << (QList<Diff>()
                << Diff(Diff::Equal, "prefix\n* ")
                << Diff(Diff::Delete, "(K)Ubuntu Linux 26.04\n* ")
                << Diff(Diff::Equal, "macOS 13 or later"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "prefix\n")
                << Diff(Diff::Delete, "* (K)Ubuntu Linux 26.04\n")
                << Diff(Diff::Equal, "* macOS 13 or later"));

    QTest::newRow("Insertion inside a line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "foo(a")
                << Diff(Diff::Insert, ",\n    b")
                << Diff(Diff::Equal, ");\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "foo(a")
                << Diff(Diff::Insert, ",\n    b")
                << Diff(Diff::Equal, ");\n"));

    QTest::newRow("Insertion after a line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "int x = 1;")
                << Diff(Diff::Insert, " // c\nint y;")
                << Diff(Diff::Equal, "\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "int x = 1;")
                << Diff(Diff::Insert, " // c\nint y;")
                << Diff(Diff::Equal, "\n"));

    QTest::newRow("Unchanged line between large edits")
            << (QList<Diff>()
                << Diff(Diff::Insert, "// A comment that outweighs the line below.\n")
                << Diff(Diff::Equal, "int unchanged;\n")
                << Diff(Diff::Insert, "void added()\n{\n    return;\n}\n")
                << Diff(Diff::Equal, "int y;\n")
                << Diff(Diff::Delete, "int z;\n"))
            << (QList<Diff>()
                << Diff(Diff::Insert, "// A comment that outweighs the line below.\n")
                << Diff(Diff::Equal, "int unchanged;\n")
                << Diff(Diff::Insert, "void added()\n{\n    return;\n}\n")
                << Diff(Diff::Equal, "int y;\n")
                << Diff(Diff::Delete, "int z;\n"));

    QTest::newRow("Deletion ending inside the next line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "int m_red;\nint m_blue")
                << Diff(Diff::Delete, ";\nint m_alpha")
                << Diff(Diff::Equal, ";\n};\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "int m_red;\nint m_blue;\n")
                << Diff(Diff::Delete, "int m_alpha;\n")
                << Diff(Diff::Equal, "};\n"));

    QTest::newRow("Insertion ending inside the next line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "int m_red;\nint m_blue")
                << Diff(Diff::Insert, ";\nint m_alpha")
                << Diff(Diff::Equal, ";\n};\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "int m_red;\nint m_blue;\n")
                << Diff(Diff::Insert, "int m_alpha;\n")
                << Diff(Diff::Equal, "};\n"));

    QTest::newRow("Deletion of the first line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "a")
                << Diff(Diff::Delete, "b\na")
                << Diff(Diff::Equal, "c\n"))
            << (QList<Diff>()
                << Diff(Diff::Delete, "ab\n")
                << Diff(Diff::Equal, "ac\n"));

    QTest::newRow("Deletion of the last line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "a\nb")
                << Diff(Diff::Delete, "\nc")
                << Diff(Diff::Equal, "\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "a\nb\n")
                << Diff(Diff::Delete, "c\n"));

    QTest::newRow("Two deletions ending inside the next lines")
            << (QList<Diff>()
                << Diff(Diff::Equal, "int a")
                << Diff(Diff::Delete, ";\nint b")
                << Diff(Diff::Equal, ";\nint c")
                << Diff(Diff::Delete, ";\nint d")
                << Diff(Diff::Equal, ";\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "int a;\n")
                << Diff(Diff::Delete, "int b;\n")
                << Diff(Diff::Equal, "int c;\n")
                << Diff(Diff::Delete, "int d;\n"));

    QTest::newRow("Deletion after a deleted line")
            << (QList<Diff>()
                << Diff(Diff::Delete, "x\n")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Delete, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"))
            << (QList<Diff>()
                << Diff(Diff::Delete, "x\n#include <b>\n")
                << Diff(Diff::Equal, "#include <c>\n"));

    QTest::newRow("Two deletions after indentation")
            << (QList<Diff>()
                << Diff(Diff::Equal, "{\n  ")
                << Diff(Diff::Delete, "x;\n  ")
                << Diff(Diff::Equal, "int ")
                << Diff(Diff::Delete, "b;\n  int ")
                << Diff(Diff::Equal, "c;\n}"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "{\n")
                << Diff(Diff::Delete, "  x;\n  int b;\n")
                << Diff(Diff::Equal, "  int c;\n}"));

    QTest::newRow("Insertion after an inserted line")
            << (QList<Diff>()
                << Diff(Diff::Insert, "x\n")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Insert, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"))
            << (QList<Diff>()
                << Diff(Diff::Insert, "x\n#include <b>\n")
                << Diff(Diff::Equal, "#include <c>\n"));

    QTest::newRow("Deletion where only the old text starts a line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "a")
                << Diff(Diff::Delete, "x\n")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Delete, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "a")
                << Diff(Diff::Delete, "x\n")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Delete, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"));

    QTest::newRow("Insertion where only the new text starts a line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "a")
                << Diff(Diff::Insert, "x\n")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Insert, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "a")
                << Diff(Diff::Insert, "x\n")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Insert, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"));

    QTest::newRow("Deletion completing a deleted partial line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "a\n")
                << Diff(Diff::Delete, "x")
                << Diff(Diff::Equal, "#include <")
                << Diff(Diff::Delete, "b>\n#include <")
                << Diff(Diff::Equal, "c>\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "a\n")
                << Diff(Diff::Delete, "x#include <b>\n")
                << Diff(Diff::Equal, "#include <c>\n"));

    QTest::newRow("Deletion of blank lines")
            << (QList<Diff>()
                << Diff(Diff::Equal, "a")
                << Diff(Diff::Delete, "\n\n")
                << Diff(Diff::Equal, "\nb\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "a\n")
                << Diff(Diff::Delete, "\n\n")
                << Diff(Diff::Equal, "b\n"));

    QTest::newRow("Deletion with CRLF line endings")
            << (QList<Diff>()
                << Diff(Diff::Equal, "int m_blue")
                << Diff(Diff::Delete, ";\r\nint m_alpha")
                << Diff(Diff::Equal, ";\r\n};\r\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "int m_blue;\r\n")
                << Diff(Diff::Delete, "int m_alpha;\r\n")
                << Diff(Diff::Equal, "};\r\n"));

    QTest::newRow("Deletion inside a line")
            << (QList<Diff>()
                << Diff(Diff::Equal, "foo(a")
                << Diff(Diff::Delete, ",\n    b")
                << Diff(Diff::Equal, ");\n"))
            << (QList<Diff>()
                << Diff(Diff::Equal, "foo(a")
                << Diff(Diff::Delete, ",\n    b")
                << Diff(Diff::Equal, ");\n"));
}

void tst_Differ::cleanupLineDiffSemantics()
{
    QFETCH(QList<Diff>, input);
    QFETCH(QList<Diff>, expected);

    QCOMPARE(Differ::cleanupLineDiffSemantics(input), expected);
}

void tst_Differ::cleanupLineDiffSemanticsWithDiffer()
{
    Differ differ;

    const QString baseline = "prefix\n* macOS 13 or later\n";
    const QString editor = "prefix\n* Ubuntu Linux 26.04\n* macOS 13 or later\n";
    QCOMPARE(Differ::cleanupLineDiffSemantics(differ.diff(baseline, editor)),
             QList<Diff>()
                 << Diff(Diff::Equal, "prefix\n")
                 << Diff(Diff::Insert, "* Ubuntu Linux 26.04\n")
                 << Diff(Diff::Equal, "* macOS 13 or later\n"));

    const QString inlineBaseline = "foo(a);\n";
    const QString inlineEditor = "foo(a,\nfoo(a);\n";
    const QList<Diff> rawDiff = differ.diff(inlineBaseline, inlineEditor);
    QCOMPARE(Differ::cleanupLineDiffSemantics(rawDiff), rawDiff);

    const QString unchangedBlock = "namespace {\nclass Greeter\n{\npublic:\n    int x;\n};\n";
    const QString blockBaseline = "// TODO: Add a farewell.\n" + unchangedBlock + "int a = 1;\n";
    const QString blockEditor = "// A long comment that is added above the unchanged block\n"
                                "// and continues for a good number of characters.\n"
                                + unchangedBlock + "class Farewell\n{\npublic:\n    int farewellCount = 0;\n};\nint a = 2;\n";
    const QList<Diff> blockDiff
        = Differ::cleanupLineDiffSemantics(differ.diff(blockBaseline, blockEditor));
    bool foundBlock = false;
    for (const Diff &diff : blockDiff)
        foundBlock |= diff.command == Diff::Equal && diff.text.contains(unchangedBlock);
    QVERIFY(foundBlock);

    const QString colorBaseline = "struct Color\n{\n    Color(int red, int blue, int alpha);\n\n"
                                  "    int m_red;\n    int m_blue;\n    int m_alpha;\n};\n";
    const QString colorEditor = "struct Color\n{\n    Color(int red, int blue);\n\n"
                                "    int m_red;\n    int m_blue;\n};\n";
    for (const auto algorithm : {Differ::Myers, Differ::Patience, Differ::Histogram}) {
        differ.setDiffAlgorithm(algorithm);
        const QList<Diff> colorDiff
            = Differ::cleanupLineDiffSemantics(differ.diff(colorBaseline, colorEditor));
        QVERIFY(colorDiff.contains(Diff(Diff::Delete, "    int m_alpha;\n")));
    }
    differ.setDiffAlgorithm(Differ::Myers);
}

void tst_Differ::cleanupSemanticsLossless_data()
{
    QTest::addColumn<QList<Diff> >("input");
    QTest::addColumn<QList<Diff> >("expected");

    QTest::newRow("Empty")
               << QList<Diff>()
               << QList<Diff>();
    QTest::newRow("Start edge")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Insert, QString("A"))
               << Diff(Diff::Equal, QString("AB")))
               << (QList<Diff>()
               << Diff(Diff::Insert, QString("A"))
               << Diff(Diff::Equal, QString("AAB")));
    QTest::newRow("End edge")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AB"))
               << Diff(Diff::Insert, QString("B"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("ABB"))
               << Diff(Diff::Insert, QString("B")));
    QTest::newRow("Blank lines")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAA\r\n\r\nBBB"))
               << Diff(Diff::Insert, QString("\r\nCCC\r\n\r\nBBB"))
               << Diff(Diff::Equal, QString("\r\nDDD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAA\r\n\r\n"))
               << Diff(Diff::Insert, QString("BBB\r\nCCC\r\n\r\n"))
               << Diff(Diff::Equal, QString("BBB\r\nDDD")));
    QTest::newRow("Line breaks")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAA\r\nBBB"))
               << Diff(Diff::Insert, QString("CCC\r\nBBB"))
               << Diff(Diff::Equal, QString(" DDD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAA\r\n"))
               << Diff(Diff::Insert, QString("BBBCCC\r\n"))
               << Diff(Diff::Equal, QString("BBB DDD")));
    QTest::newRow("The end of sentence")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAA BBB. AAA "))
               << Diff(Diff::Insert, QString("CCC. AAA "))
               << Diff(Diff::Equal, QString("DDD.")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAA BBB. "))
               << Diff(Diff::Insert, QString("AAA CCC. "))
               << Diff(Diff::Equal, QString("AAA DDD.")));
    QTest::newRow("Whitespaces")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAAX BBB"))
               << Diff(Diff::Insert, QString("CCCX BBB"))
               << Diff(Diff::Equal, QString("DDD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAAX "))
               << Diff(Diff::Insert, QString("BBBCCCX "))
               << Diff(Diff::Equal, QString("BBBDDD")));
    QTest::newRow("Non-alphanumeric")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAAX,BBB"))
               << Diff(Diff::Insert, QString("CCCX,BBB"))
               << Diff(Diff::Equal, QString("DDD")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("AAAX,"))
               << Diff(Diff::Insert, QString("BBBCCCX,"))
               << Diff(Diff::Equal, QString("BBBDDD")));
    QTest::newRow("Fraser's example")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("Th"))
               << Diff(Diff::Insert, QString("at c"))
               << Diff(Diff::Equal, QString("at cartoon")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("That "))
               << Diff(Diff::Insert, QString("cat "))
               << Diff(Diff::Equal, QString("cartoon")));
    // All ambiguous tests below should return the same result, but they don't.
    QTest::newRow("Ambiguous 1")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W  "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("Z"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W  "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("Z"))
               << Diff(Diff::Equal, QString("B")));
    QTest::newRow("Ambiguous 2")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString(" Z"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W "))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString(" Z"))
               << Diff(Diff::Equal, QString("B")));
    QTest::newRow("Ambiguous 3")
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W"))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("  Z"))
               << Diff(Diff::Equal, QString("B")))
               << (QList<Diff>()
               << Diff(Diff::Equal, QString("A"))
               << Diff(Diff::Delete, QString("X"))
               << Diff(Diff::Insert, QString("W"))
               << Diff(Diff::Equal, QString("  "))
               << Diff(Diff::Delete, QString("Y"))
               << Diff(Diff::Insert, QString("  Z"))
               << Diff(Diff::Equal, QString("B")));
}

void tst_Differ::cleanupSemanticsLossless()
{
    QFETCH(QList<Diff>, input);
    QFETCH(QList<Diff>, expected);

    QList<Diff> result = Differ::cleanupSemanticsLossless(input);
    QCOMPARE(result, expected);
}

// QTCREATORBUG-33879: a repeated substring across several lines of a
// delete/insert block (e.g. "bar" in "foo=bar" / "bar=foo") must not get
// matched across the line boundary; each line pair should be highlighted
// independently.
void tst_Differ::diffBetweenEqualitiesRepeatedSubstrings_data()
{
    QTest::addColumn<QString>("leftText");
    QTest::addColumn<QString>("rightText");
    QTest::addColumn<QList<Diff> >("expectedLeft");
    QTest::addColumn<QList<Diff> >("expectedRight");

    QTest::newRow("all lines change, substrings repeat across lines")
            << QString("foo=bar\nbar=foo\nfoobar=barfoo")
            << QString("foo=foo\nbar=bar\nfoobar=foobar")
            << (QList<Diff>()
                << Diff(Diff::Equal, QString("foo="))
                << Diff(Diff::Delete, QString("bar"))
                << Diff(Diff::Equal, QString("\nbar="))
                << Diff(Diff::Delete, QString("foo"))
                << Diff(Diff::Equal, QString("\nfoobar="))
                << Diff(Diff::Delete, QString("barfoo")))
            << (QList<Diff>()
                << Diff(Diff::Equal, QString("foo="))
                << Diff(Diff::Insert, QString("foo"))
                << Diff(Diff::Equal, QString("\nbar="))
                << Diff(Diff::Insert, QString("bar"))
                << Diff(Diff::Equal, QString("\nfoobar="))
                << Diff(Diff::Insert, QString("foobar")));

    QTest::newRow("one line changes to a unique word")
            << QString("foo=bar\nbar=foo\nfoobar=barfoo")
            << QString("foo=foo\nbar=baz\nfoobar=foobar")
            << (QList<Diff>()
                << Diff(Diff::Equal, QString("foo="))
                << Diff(Diff::Delete, QString("bar"))
                << Diff(Diff::Equal, QString("\nbar="))
                << Diff(Diff::Delete, QString("foo"))
                << Diff(Diff::Equal, QString("\nfoobar="))
                << Diff(Diff::Delete, QString("barfoo")))
            << (QList<Diff>()
                << Diff(Diff::Equal, QString("foo="))
                << Diff(Diff::Insert, QString("foo"))
                << Diff(Diff::Equal, QString("\nbar="))
                << Diff(Diff::Insert, QString("baz"))
                << Diff(Diff::Equal, QString("\nfoobar="))
                << Diff(Diff::Insert, QString("foobar")));
}

void tst_Differ::diffBetweenEqualitiesRepeatedSubstrings()
{
    QFETCH(QString, leftText);
    QFETCH(QString, rightText);
    QFETCH(QList<Diff>, expectedLeft);
    QFETCH(QList<Diff>, expectedRight);

    const QList<Diff> leftInput = {Diff(Diff::Delete, leftText)};
    const QList<Diff> rightInput = {Diff(Diff::Insert, rightText)};

    QList<Diff> leftOutput;
    QList<Diff> rightOutput;
    Differ::diffBetweenEqualities(leftInput, rightInput, &leftOutput, &rightOutput);

    QCOMPARE(leftOutput, expectedLeft);
    QCOMPARE(rightOutput, expectedRight);
}

QTEST_GUILESS_MAIN(tst_Differ)

#include "tst_differ.moc"


