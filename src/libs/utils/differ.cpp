// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

/*
The main algorithm "diffMyers()" is based on "An O(ND) Difference Algorithm
and Its Variations" by Eugene W. Myers: http://www.xmailserver.org/diff2.pdf

Preprocessing and postprocessing functions inspired by "Diff Strategies"
publication by Neil Fraser: http://neil.fraser.name/writing/diff/
*/

#include "differ.h"

#include "utilstr.h"

#include <QMap>
#include <QPair>
#include <QRegularExpression>
#include <QStringList>

#include <limits>

namespace Utils {

static bool isCanceled(const std::optional<QFuture<void>> &future)
{
    return future && future->isCanceled();
}

static int commonPrefix(const QString &text1, const QString &text2)
{
    int i = 0;
    const int text1Count = text1.size();
    const int text2Count = text2.size();
    const int maxCount = qMin(text1Count, text2Count);
    while (i < maxCount) {
        if (text1.at(i) != text2.at(i))
            break;
        i++;
    }
    return i;
}

static int commonSuffix(const QString &text1, const QString &text2)
{
    int i = 0;
    const int text1Count = text1.size();
    const int text2Count = text2.size();
    const int maxCount = qMin(text1Count, text2Count);
    while (i < maxCount) {
        if (text1.at(text1Count - i - 1) != text2.at(text2Count - i - 1))
            break;
        i++;
    }
    return i;
}

static int commonOverlap(const QString &text1, const QString &text2)
{
    int i = 0;
    const int text1Count = text1.size();
    const int text2Count = text2.size();
    const int maxCount = qMin(text1Count, text2Count);
    while (i < maxCount) {
        if (QStringView(text1).mid(text1Count - maxCount + i) == QStringView(text2).left(maxCount - i))
            return maxCount - i;
        i++;
    }
    return 0;
}

static QList<Diff> decode(const QList<Diff> &diffList, const QStringList &lines)
{
    QList<Diff> newDiffList;
    newDiffList.reserve(diffList.size());
    for (const Diff &diff : diffList) {
        QString text;
        for (QChar c : diff.text) {
            const int idx = static_cast<ushort>(c.unicode());
            text += lines.value(idx);
        }
        newDiffList.append({diff.command, text});
    }
    return newDiffList;
}

static QList<Diff> squashEqualities(const QList<Diff> &diffList)
{
    if (diffList.size() < 3) // we need at least 3 items
        return diffList;

    QList<Diff> newDiffList;
    Diff prevDiff = diffList.at(0);
    Diff thisDiff = diffList.at(1);
    Diff nextDiff = diffList.at(2);
    int i = 2;
    while (i < diffList.size()) {
        if (prevDiff.command == Diff::Equal
                && nextDiff.command == Diff::Equal) {
            if (thisDiff.text.endsWith(prevDiff.text)) {
                thisDiff.text = prevDiff.text
                        + thisDiff.text.left(thisDiff.text.size()
                        - prevDiff.text.size());
                nextDiff.text = prevDiff.text + nextDiff.text;
            } else if (thisDiff.text.startsWith(nextDiff.text)) {
                prevDiff.text += nextDiff.text;
                thisDiff.text = thisDiff.text.mid(nextDiff.text.size())
                        + nextDiff.text;
                i++;
                if (i < diffList.size())
                    nextDiff = diffList.at(i);
                newDiffList.append(prevDiff);
            } else {
                newDiffList.append(prevDiff);
            }
        } else {
            newDiffList.append(prevDiff);
        }
        prevDiff = thisDiff;
        thisDiff = nextDiff;
        i++;
        if (i < diffList.size())
            nextDiff = diffList.at(i);
    }
    newDiffList.append(prevDiff);
    if (i == diffList.size())
        newDiffList.append(thisDiff);
    return newDiffList;
}

static QList<Diff> cleanupOverlaps(const QList<Diff> &diffList)
{
    // Find overlaps between deletions and insetions.
    // The "diffList" already contains at most one deletion and
    // one insertion between two equalities, in this order.
    // Eliminate overlaps, e.g.:
    // DEL(ABCXXXX), INS(XXXXDEF) -> DEL(ABC), EQ(XXXX), INS(DEF)
    // DEL(XXXXABC), INS(DEFXXXX) -> INS(DEF), EQ(XXXX), DEL(ABC)
    QList<Diff> newDiffList;
    int i = 0;
    while (i < diffList.size()) {
        Diff thisDiff = diffList.at(i);
        Diff nextDiff = i < diffList.size() - 1
                ? diffList.at(i + 1)
                : Diff(Diff::Equal);
        if (thisDiff.command == Diff::Delete
                && nextDiff.command == Diff::Insert) {
            const int delInsOverlap = commonOverlap(thisDiff.text, nextDiff.text);
            const int insDelOverlap = commonOverlap(nextDiff.text, thisDiff.text);
            if (delInsOverlap >= insDelOverlap) {
                if (delInsOverlap > thisDiff.text.size() / 2
                        || delInsOverlap > nextDiff.text.size() / 2) {
                    thisDiff.text = thisDiff.text.left(thisDiff.text.size() - delInsOverlap);
                    const Diff equality(Diff::Equal, nextDiff.text.left(delInsOverlap));
                    nextDiff.text = nextDiff.text.mid(delInsOverlap);
                    newDiffList.append(thisDiff);
                    newDiffList.append(equality);
                    newDiffList.append(nextDiff);
                } else {
                    newDiffList.append(thisDiff);
                    newDiffList.append(nextDiff);
                }
            } else {
                if (insDelOverlap > thisDiff.text.size() / 2
                        || insDelOverlap > nextDiff.text.size() / 2) {
                    nextDiff.text = nextDiff.text.left(nextDiff.text.size() - insDelOverlap);
                    const Diff equality(Diff::Equal, thisDiff.text.left(insDelOverlap));
                    thisDiff.text = thisDiff.text.mid(insDelOverlap);
                    newDiffList.append(nextDiff);
                    newDiffList.append(equality);
                    newDiffList.append(thisDiff);
                } else {
                    newDiffList.append(thisDiff);
                    newDiffList.append(nextDiff);
                }
            }
            i += 2;
        } else {
            newDiffList.append(thisDiff);
            i++;
        }
    }
    return newDiffList;
}

static int cleanupSemanticsScore(const QString &text1, const QString &text2)
{
    static const QRegularExpression blankLineEnd("\\n\\r?\\n$");
    static const QRegularExpression blankLineStart("^\\r?\\n\\r?\\n");
    static const QRegularExpression sentenceEnd("\\. $");

    if (text1.isEmpty() || text2.isEmpty()) // Edges
        return 6;

    const QChar char1 = text1[text1.size() - 1];
    const QChar char2 = text2[0];
    const bool nonAlphaNumeric1 = !char1.isLetterOrNumber();
    const bool nonAlphaNumeric2 = !char2.isLetterOrNumber();
    const bool whitespace1 = nonAlphaNumeric1 && char1.isSpace();
    const bool whitespace2 = nonAlphaNumeric2 && char2.isSpace();
    const bool lineBreak1 = whitespace1 && char1.category() == QChar::Other_Control;
    const bool lineBreak2 = whitespace2 && char2.category() == QChar::Other_Control;
    const bool blankLine1 = lineBreak1 && blankLineEnd.match(text1).hasMatch();
    const bool blankLine2 = lineBreak2 && blankLineStart.match(text2).hasMatch();

    if (blankLine1 || blankLine2) // Blank lines
      return 5;
    if (lineBreak1 || lineBreak2) // Line breaks
      return 4;
    if (sentenceEnd.match(text1).hasMatch()) // End of sentence
      return 3;
    if (whitespace1 || whitespace2) // Whitespaces
      return 2;
    if (nonAlphaNumeric1 || nonAlphaNumeric2) // Non-alphanumerics
      return 1;

    return 0;
}

static bool isWhitespace(const QChar &c)
{
    return c == ' ' || c == '\t';
}

static bool isNewLine(const QChar &c)
{
    return c == '\n';
}

/*
 * Splits the diffList into left and right diff lists.
 * The left diff list contains the original (insertions removed),
 * while the right diff list contains the destination (deletions removed).
 */
void Differ::splitDiffList(const QList<Diff> &diffList,
                          QList<Diff> *leftDiffList,
                          QList<Diff> *rightDiffList)
{
    if (!leftDiffList || !rightDiffList)
        return;

    leftDiffList->clear();
    rightDiffList->clear();

    for (const Diff &diff : diffList) {
        if (diff.command != Diff::Delete)
            rightDiffList->append(diff);
        if (diff.command != Diff::Insert)
            leftDiffList->append(diff);
    }
}

/*
 * Prerequisites:
 * input should be only the left or right list of diffs, not a mix of both.
 *
 * Moves whitespace characters from Diff::Delete or Diff::Insert into
 * surrounding Diff::Equal, if possible.
 * It may happen, that some Diff::Delete of Diff::Insert will disappear.
 */
QList<Diff> Differ::moveWhitespaceIntoEqualities(const QList<Diff> &input)
{
    QList<Diff> output = input;

    for (int i = 0; i < output.size(); i++) {
        Diff diff = output[i];

        if (diff.command != Diff::Equal) {
            if (i > 0) { // check previous equality
                Diff &previousDiff = output[i - 1];
                const int previousDiffCount = previousDiff.text.size();
                if (previousDiff.command == Diff::Equal
                        && previousDiffCount
                        && isWhitespace(previousDiff.text.at(previousDiffCount - 1))) {
                    // previous diff ends with whitespace
                    int j = 0;
                    while (j < diff.text.size()) {
                        if (!isWhitespace(diff.text.at(j)))
                            break;
                        ++j;
                    }
                    if (j > 0) {
                        // diff starts with j whitespaces, move them to the previous diff
                        previousDiff.text.append(diff.text.left(j));
                        diff.text = diff.text.mid(j);
                    }
                }
            }
            if (i < output.size() - 1) { // check next equality
                const int diffCount = diff.text.size();
                Diff &nextDiff = output[i + 1];
                const int nextDiffCount = nextDiff.text.size();
                if (nextDiff.command == Diff::Equal
                        && nextDiffCount
                        && (isWhitespace(nextDiff.text.at(0)) || isNewLine(nextDiff.text.at(0)))) {
                    // next diff starts with whitespace or with newline
                    int j = 0;
                    while (j < diffCount) {
                        if (!isWhitespace(diff.text.at(diffCount - j - 1)))
                            break;
                        ++j;
                    }
                    if (j > 0) {
                        // diff ends with j whitespaces, move them to the next diff
                        nextDiff.text.prepend(diff.text.mid(diffCount - j));
                        diff.text = diff.text.left(diffCount - j);
                    }
                }
            }
            // remove diff if empty
            if (diff.text.isEmpty()) {
                output.removeAt(i);
                --i;
            } else {
                output[i] = diff;
            }
        }
    }
    return output;
}

/*
 * Encodes any sentence of whitespaces with one simple space.
 *
 * The mapping is returned by codeMap argument, which contains
 * the position in output string of encoded whitespace character
 * and it's corresponding original sequence of whitespace characters.
 *
 * The returned string contains encoded version of the input string.
 */
static QString encodeReducedWhitespace(const QString &input,
                                       QMap<int, QString> *codeMap)
{
    QString output;
    if (!codeMap)
        return output;

    int inputIndex = 0;
    int outputIndex = 0;
    while (inputIndex < input.size()) {
        QChar c = input.at(inputIndex);

        if (isWhitespace(c)) {
            output.append(' ');
            codeMap->insert(outputIndex, QString(c));
            ++inputIndex;

            while (inputIndex < input.size()) {
                QChar reducedChar = input.at(inputIndex);

                if (!isWhitespace(reducedChar))
                    break;

                (*codeMap)[outputIndex].append(reducedChar);
                ++inputIndex;
            }
        } else {
            output.append(c);
            ++inputIndex;
        }
        ++outputIndex;
    }
    return output;
}

/*
 * This is corresponding function to encodeReducedWhitespace().
 *
 * The input argument contains version encoded with codeMap,
 * the returned value contains decoded diff list.
 */
static QList<Diff> decodeReducedWhitespace(const QList<Diff> &input,
                                           const QMap<int, QString> &codeMap)
{
    QList<Diff> output;

    int counter = 0;
    auto it = codeMap.constBegin();
    const auto itEnd = codeMap.constEnd();
    for (Diff diff : input) {
        const int diffCount = diff.text.size();
        while ((it != itEnd) && (it.key() < counter + diffCount)) {
            const int reversePosition = diffCount + counter - it.key();
            const int updatedDiffCount = diff.text.size();
            diff.text.replace(updatedDiffCount - reversePosition, 1, it.value());
            ++it;
        }
        output.append(diff);
        counter += diffCount;
    }
    return output;
}

/*
 * Prerequisites:
 * leftDiff is expected to be Diff::Delete and rightDiff is expected to be Diff::Insert.
 *
 * Encode any sentence of whitespaces with simple space (inside leftDiff and rightDiff),
 * diff without cleanup,
 * split diffs,
 * decode.
 */
void Differ::diffWithWhitespaceReduced(const QString &leftInput,
                                       const QString &rightInput,
                                       QList<Diff> *leftOutput,
                                       QList<Diff> *rightOutput,
                                       const std::optional<QFuture<void>> &future)
{
    if (!leftOutput || !rightOutput)
        return;

    leftOutput->clear();
    rightOutput->clear();

    if (isCanceled(future))
        return;

    QMap<int, QString> leftCodeMap;
    QMap<int, QString> rightCodeMap;
    const QString &leftString = encodeReducedWhitespace(leftInput, &leftCodeMap);
    const QString &rightString = encodeReducedWhitespace(rightInput, &rightCodeMap);

    Differ differ(future);
    QList<Diff> diffList = differ.diff(leftString, rightString);

    QList<Diff> leftDiffList;
    QList<Diff> rightDiffList;
    Differ::splitDiffList(diffList, &leftDiffList, &rightDiffList);

    *leftOutput = decodeReducedWhitespace(leftDiffList, leftCodeMap);
    *rightOutput = decodeReducedWhitespace(rightDiffList, rightCodeMap);
}

/*
 * Prerequisites:
 * leftDiff is expected to be Diff::Delete and rightDiff is expected to be Diff::Insert.
 *
 * Encode any sentence of whitespaces with simple space (inside leftDiff and rightDiff),
 * diff without cleanup,
 * split diffs,
 * decode.
 */
void Differ::unifiedDiffWithWhitespaceReduced(const QString &leftInput,
                                       const QString &rightInput,
                                       QList<Diff> *leftOutput,
                                       QList<Diff> *rightOutput)
{
    if (!leftOutput || !rightOutput)
        return;

    leftOutput->clear();
    rightOutput->clear();

    QMap<int, QString> leftCodeMap;
    QMap<int, QString> rightCodeMap;
    const QString &leftString = encodeReducedWhitespace(leftInput, &leftCodeMap);
    const QString &rightString = encodeReducedWhitespace(rightInput, &rightCodeMap);

    Differ differ;
    const QList<Diff> &diffList = differ.unifiedDiff(leftString, rightString);

    QList<Diff> leftDiffList;
    QList<Diff> rightDiffList;
    Differ::splitDiffList(diffList, &leftDiffList, &rightDiffList);

    *leftOutput = decodeReducedWhitespace(leftDiffList, leftCodeMap);
    *rightOutput = decodeReducedWhitespace(rightDiffList, rightCodeMap);
}

/*
 * Prerequisites:
 * leftEquality and rightEquality needs to be equal. They may differ only with
 * whitespaces character (count and kind).
 *
 * Replaces any corresponding sentence of whitespaces inside left and right equality
 * with space characters. The number of space characters inside
 * replaced sequence depends on the longest sequence of whitespace characters
 * either in left or right equlity.
 *
 * E.g., when:
 * leftEquality:   "a   b     c" (3 whitespace characters, 5 whitespace characters)
 * rightEquality:  "a /tb  /t    c" (2 whitespace characters, 7 whitespace characters)
 * then:
 * returned value: "a   b       c" (3 space characters, 7 space characters)
 *
 * The returned code maps contains the info about the encoding done.
 * The key on the map is the position of encoding inside the output string,
 * and the value, which is a pair of int and string,
 * describes how many characters were encoded in the output string
 * and what was the original whitespace sequence in the original
 * For the above example it would be:
 *
 * leftCodeMap:  <1, <3, "   "> >
 *               <5, <7, "     "> >
 * rightCodeMap: <1, <3, " /t"> >
 *               <5, <7, "  /t    "> >
 *
 */
static QString encodeExpandedWhitespace(const QString &leftEquality,
                                        const QString &rightEquality,
                                        QMap<int, QPair<int, QString>> *leftCodeMap,
                                        QMap<int, QPair<int, QString>> *rightCodeMap,
                                        bool *ok)
{
    if (ok)
        *ok = false;

    if (!leftCodeMap || !rightCodeMap)
        return {};

    leftCodeMap->clear();
    rightCodeMap->clear();
    QString output;

    const int leftCount = leftEquality.size();
    const int rightCount = rightEquality.size();
    int leftIndex = 0;
    int rightIndex = 0;
    while (leftIndex < leftCount && rightIndex < rightCount) {
        QString leftWhitespaces;
        QString rightWhitespaces;
        while (leftIndex < leftCount && isWhitespace(leftEquality.at(leftIndex))) {
            leftWhitespaces.append(leftEquality.at(leftIndex));
            ++leftIndex;
        }
        while (rightIndex < rightCount && isWhitespace(rightEquality.at(rightIndex))) {
            rightWhitespaces.append(rightEquality.at(rightIndex));
            ++rightIndex;
        }

        if (leftIndex < leftCount && rightIndex < rightCount) {
            if (leftEquality.at(leftIndex) != rightEquality.at(rightIndex))
                return {}; // equalities broken

        } else if (leftIndex == leftCount && rightIndex == rightCount) {
            ; // do nothing, the last iteration
        } else {
            return {}; // equalities broken
        }

        if (leftWhitespaces.isEmpty() != rightWhitespaces.isEmpty()) {
            // there must be at least 1 corresponding whitespace, equalities broken
            return {};
        }

        if (!leftWhitespaces.isEmpty() && !rightWhitespaces.isEmpty()) {
            const int replacementPosition = output.size();
            const int replacementSize = qMax(leftWhitespaces.size(), rightWhitespaces.size());
            const QString replacement(replacementSize, ' ');
            leftCodeMap->insert(replacementPosition, {replacementSize, leftWhitespaces});
            rightCodeMap->insert(replacementPosition, {replacementSize, rightWhitespaces});
            output.append(replacement);
        }

        if (leftIndex < leftCount)
            output.append(leftEquality.at(leftIndex)); // add common character

        ++leftIndex;
        ++rightIndex;
    }

    if (ok)
        *ok = true;

    return output;
}

/*
 * This is corresponding function to encodeExpandedWhitespace().
 *
 * The input argument contains version encoded with codeMap,
 * the returned value contains decoded diff list.
 */
static QList<Diff> decodeExpandedWhitespace(const QList<Diff> &input,
                                            const QMap<int, QPair<int, QString>> &codeMap,
                                            bool *ok)
{
    if (ok)
        *ok = false;

    QList<Diff> output;

    int counter = 0;
    auto it = codeMap.constBegin();
    const auto itEnd = codeMap.constEnd();
    for (Diff diff : input) {
        const int diffCount = diff.text.size();
        while ((it != itEnd) && (it.key() < counter + diffCount)) {
            const int replacementSize = it.value().first;
            const int reversePosition = diffCount + counter - it.key();
            if (reversePosition < replacementSize)
                return {}; // replacement exceeds one Diff
            const QString replacement = it.value().second;
            const int updatedDiffCount = diff.text.size();
            diff.text.replace(updatedDiffCount - reversePosition,
                              replacementSize, replacement);
            ++it;
        }
        output.append(diff);
        counter += diffCount;
    }

    if (ok)
        *ok = true;

    return output;
}

/*
 * Prerequisites:
 * leftInput and rightInput should contain the same number of equalities,
 * equalities should differ only in whitespaces.
 *
 * Encodes any sentence of whitespace characters in equalities only
 * with the maximal number of corresponding whitespace characters
 * (inside leftInput and rightInput), so that the leftInput and rightInput
 * can be merged together again,
 * diff merged sequence with cleanup,
 * decode.
 */
static bool diffWithWhitespaceExpandedInEqualities(const QList<Diff> &leftInput,
                                                   const QList<Diff> &rightInput,
                                                   QList<Diff> *leftOutput,
                                                   QList<Diff> *rightOutput,
                                                   const std::optional<QFuture<void>> &future)
{
    if (!leftOutput || !rightOutput)
        return false;

    leftOutput->clear();
    rightOutput->clear();

    if (isCanceled(future))
        return false;

    const int leftCount = leftInput.size();
    const int rightCount = rightInput.size();
    int l = 0;
    int r = 0;

    QString leftText;
    QString rightText;

    QMap<int, QPair<int, QString>> commonLeftCodeMap;
    QMap<int, QPair<int, QString>> commonRightCodeMap;

    while (l <= leftCount && r <= rightCount) {
        if (isCanceled(future))
            return false;

        const Diff leftDiff = l < leftCount ? leftInput.at(l) : Diff(Diff::Equal);
        const Diff rightDiff = r < rightCount ? rightInput.at(r) : Diff(Diff::Equal);

        if (leftDiff.command == Diff::Equal && rightDiff.command == Diff::Equal) {
            QMap<int, QPair<int, QString>> leftCodeMap;
            QMap<int, QPair<int, QString>> rightCodeMap;

            bool ok = false;
            const QString &commonEquality = encodeExpandedWhitespace(leftDiff.text,
                                          rightDiff.text,
                                          &leftCodeMap,
                                          &rightCodeMap,
                                          &ok);
            if (!ok)
                return false;

            // join code map positions with common maps
            for (auto it = leftCodeMap.cbegin(), end = leftCodeMap.cend(); it != end; ++it)
                commonLeftCodeMap.insert(leftText.size() + it.key(), it.value());

            for (auto it = rightCodeMap.cbegin(), end = rightCodeMap.cend(); it != end; ++it)
                commonRightCodeMap.insert(rightText.size() + it.key(), it.value());

            leftText.append(commonEquality);
            rightText.append(commonEquality);

            ++l;
            ++r;
        }

        if (leftDiff.command != Diff::Equal) {
            leftText.append(leftDiff.text);
            ++l;
        }
        if (rightDiff.command != Diff::Equal) {
            rightText.append(rightDiff.text);
            ++r;
        }
    }

    Differ differ(future);
    const QList<Diff> &diffList = Differ::cleanupSemantics(
                differ.diff(leftText, rightText));

    QList<Diff> leftDiffList;
    QList<Diff> rightDiffList;
    Differ::splitDiffList(diffList, &leftDiffList, &rightDiffList);

    leftDiffList = Differ::moveWhitespaceIntoEqualities(leftDiffList);
    rightDiffList = Differ::moveWhitespaceIntoEqualities(rightDiffList);

    bool ok = false;
    *leftOutput = decodeExpandedWhitespace(leftDiffList,
                                           commonLeftCodeMap, &ok);
    if (!ok)
        return false;
    *rightOutput = decodeExpandedWhitespace(rightDiffList,
                                            commonRightCodeMap, &ok);
    return ok;
}

static void appendWithEqualitiesSquashed(const QList<Diff> &leftInput,
                             const QList<Diff> &rightInput,
                             QList<Diff> *leftOutput,
                             QList<Diff> *rightOutput)
{
    if (!leftInput.isEmpty()
            && !rightInput.isEmpty()
            && !leftOutput->isEmpty()
            && !rightOutput->isEmpty()
            && leftInput.first().command == Diff::Equal
            && rightInput.first().command == Diff::Equal
            && leftOutput->last().command == Diff::Equal
            && rightOutput->last().command == Diff::Equal) {
        leftOutput->last().text += leftInput.first().text;
        rightOutput->last().text += rightInput.first().text;
        leftOutput->append(leftInput.mid(1));
        rightOutput->append(rightInput.mid(1));
        return;
    }
    leftOutput->append(leftInput);
    rightOutput->append(rightInput);
}

/*
 * Prerequisites:
 * leftInput cannot contain insertions, while right input cannot contain deletions.
 * The number of equalities on leftInput and rightInput lists should be the same.
 * Deletions and insertions need to be merged.
 *
 * For each corresponding insertion / deletion pair:
 * - diffWithWhitespaceReduced(): rediff them separately with whitespace reduced
 *                            (new equalities may appear)
 * - moveWhitespaceIntoEqualities(): move whitespace into new equalities
 * - diffWithWhitespaceExpandedInEqualities(): expand whitespace inside new
 *                            equalities only and rediff with cleanup
 */
void Differ::ignoreWhitespaceBetweenEqualities(const QList<Diff> &leftInput,
                                               const QList<Diff> &rightInput,
                                               QList<Diff> *leftOutput,
                                               QList<Diff> *rightOutput,
                                               const std::optional<QFuture<void>> &future)
{
    if (!leftOutput || !rightOutput)
        return;

    leftOutput->clear();
    rightOutput->clear();

    if (isCanceled(future))
        return;

    const int leftCount = leftInput.size();
    const int rightCount = rightInput.size();
    int l = 0;
    int r = 0;

    while (l <= leftCount && r <= rightCount) {
        if (isCanceled(future))
            return;

        const Diff leftDiff = l < leftCount
                ? leftInput.at(l)
                : Diff(Diff::Equal);
        const Diff rightDiff = r < rightCount
                ? rightInput.at(r)
                : Diff(Diff::Equal);

        if (leftDiff.command == Diff::Equal && rightDiff.command == Diff::Equal) {
            const Diff previousLeftDiff = l > 0 ? leftInput.at(l - 1) : Diff(Diff::Equal);
            const Diff previousRightDiff = r > 0 ? rightInput.at(r - 1) : Diff(Diff::Equal);

            if (previousLeftDiff.command == Diff::Delete
                    && previousRightDiff.command == Diff::Insert) {
                QList<Diff> outputLeftDiffList;
                QList<Diff> outputRightDiffList;

                QList<Diff> reducedLeftDiffList;
                QList<Diff> reducedRightDiffList;
                diffWithWhitespaceReduced(previousLeftDiff.text,
                                           previousRightDiff.text,
                                           &reducedLeftDiffList,
                                           &reducedRightDiffList, future);

                reducedLeftDiffList = moveWhitespaceIntoEqualities(reducedLeftDiffList);
                reducedRightDiffList = moveWhitespaceIntoEqualities(reducedRightDiffList);

                QList<Diff> cleanedLeftDiffList;
                QList<Diff> cleanedRightDiffList;
                if (diffWithWhitespaceExpandedInEqualities(reducedLeftDiffList,
                                                           reducedRightDiffList,
                                                           &cleanedLeftDiffList,
                                                           &cleanedRightDiffList, future)) {
                    outputLeftDiffList = cleanedLeftDiffList;
                    outputRightDiffList = cleanedRightDiffList;
                } else {
                    outputLeftDiffList = reducedLeftDiffList;
                    outputRightDiffList = reducedRightDiffList;
                }

                appendWithEqualitiesSquashed(outputLeftDiffList,
                                             outputRightDiffList,
                                             leftOutput,
                                             rightOutput);
            } else if (previousLeftDiff.command == Diff::Delete) {
                leftOutput->append(previousLeftDiff);
            } else if (previousRightDiff.command == Diff::Insert) {
                rightOutput->append(previousRightDiff);
            }

            QList<Diff> leftEquality;
            QList<Diff> rightEquality;
            if (l < leftCount)
                leftEquality.append(leftDiff);
            if (r < rightCount)
                rightEquality.append(rightDiff);

            appendWithEqualitiesSquashed(leftEquality,
                                         rightEquality,
                                         leftOutput,
                                         rightOutput);

            ++l;
            ++r;
        }

        if (leftDiff.command != Diff::Equal)
            ++l;
        if (rightDiff.command != Diff::Equal)
            ++r;
    }
}

/*
 * Prerequisites:
 * leftInput cannot contain insertions, while right input cannot contain deletions.
 * The number of equalities on leftInput and rightInput lists should be the same.
 * Deletions and insertions need to be merged.
 *
 * For each corresponding insertion / deletion pair do just diff and merge equalities
 */
void Differ::diffBetweenEqualities(const QList<Diff> &leftInput,
                                   const QList<Diff> &rightInput,
                                   QList<Diff> *leftOutput,
                                   QList<Diff> *rightOutput,
                                   const std::optional<QFuture<void>> &future)
{
    if (!leftOutput || !rightOutput)
        return;

    leftOutput->clear();
    rightOutput->clear();

    if (isCanceled(future))
        return;

    const int leftCount = leftInput.size();
    const int rightCount = rightInput.size();
    int l = 0;
    int r = 0;

    while (l <= leftCount && r <= rightCount) {
        if (isCanceled(future))
            return;

        const Diff leftDiff = l < leftCount
                ? leftInput.at(l)
                : Diff(Diff::Equal);
        const Diff rightDiff = r < rightCount
                ? rightInput.at(r)
                : Diff(Diff::Equal);

        if (leftDiff.command == Diff::Equal && rightDiff.command == Diff::Equal) {
            const Diff previousLeftDiff = l > 0 ? leftInput.at(l - 1) : Diff(Diff::Equal);
            const Diff previousRightDiff = r > 0 ? rightInput.at(r - 1) : Diff(Diff::Equal);

            if (previousLeftDiff.command == Diff::Delete
                    && previousRightDiff.command == Diff::Insert) {
                QList<Diff> outputLeftDiffList;
                QList<Diff> outputRightDiffList;

                // If both sides split into the same number of (more than one) lines,
                // diff each corresponding line pair separately instead of the whole
                // block at once. Otherwise, a character sequence that is repeated
                // across several of the lines (e.g. "bar" in "foo=bar"/"bar=foo") can
                // get matched across the line boundary, misattributing the character
                // highlighting to the wrong line or to the line separator itself.
                const QStringList leftLines = previousLeftDiff.text.split(QLatin1Char('\n'));
                const QStringList rightLines = previousRightDiff.text.split(QLatin1Char('\n'));
                if (leftLines.size() > 1 && leftLines.size() == rightLines.size()) {
                    for (int k = 0; k < leftLines.size(); ++k) {
                        if (isCanceled(future))
                            return;
                        if (k > 0) {
                            QList<Diff> newLineLeft = {Diff(Diff::Equal, QString(QLatin1Char('\n')))};
                            QList<Diff> newLineRight = {Diff(Diff::Equal, QString(QLatin1Char('\n')))};
                            appendWithEqualitiesSquashed(newLineLeft, newLineRight,
                                                         &outputLeftDiffList, &outputRightDiffList);
                        }
                        Differ lineDiffer(future);
                        lineDiffer.setDiffMode(Differ::CharMode);
                        const QList<Diff> lineOutput = cleanupSemantics(
                                    lineDiffer.diff(leftLines.at(k), rightLines.at(k)));
                        QList<Diff> lineLeftDiffList;
                        QList<Diff> lineRightDiffList;
                        Differ::splitDiffList(lineOutput, &lineLeftDiffList, &lineRightDiffList);
                        appendWithEqualitiesSquashed(lineLeftDiffList, lineRightDiffList,
                                                     &outputLeftDiffList, &outputRightDiffList);
                    }
                } else {
                    Differ differ(future);
                    differ.setDiffMode(Differ::CharMode);
                    const QList<Diff> commonOutput = cleanupSemantics(
                                differ.diff(previousLeftDiff.text, previousRightDiff.text));

                    Differ::splitDiffList(commonOutput, &outputLeftDiffList,
                                          &outputRightDiffList);
                }

                appendWithEqualitiesSquashed(outputLeftDiffList,
                                             outputRightDiffList,
                                             leftOutput,
                                             rightOutput);
            } else if (previousLeftDiff.command == Diff::Delete) {
                leftOutput->append(previousLeftDiff);
            } else if (previousRightDiff.command == Diff::Insert) {
                rightOutput->append(previousRightDiff);
            }

            QList<Diff> leftEquality;
            QList<Diff> rightEquality;
            if (l < leftCount)
                leftEquality.append(leftDiff);
            if (r < rightCount)
                rightEquality.append(rightDiff);

            appendWithEqualitiesSquashed(leftEquality,
                                         rightEquality,
                                         leftOutput,
                                         rightOutput);

            ++l;
            ++r;
        }

        if (leftDiff.command != Diff::Equal)
            ++l;
        if (rightDiff.command != Diff::Equal)
            ++r;
    }
}

///////////////

Diff::Diff(Command com, const QString &txt) :
    command(com),
    text(txt)
{
}

QString Diff::commandString(Command com)
{
    if (com == Delete)
        return ::Utils::Tr::tr("Delete");
    else if (com == Insert)
        return ::Utils::Tr::tr("Insert");
    return ::Utils::Tr::tr("Equal");
}

QString Diff::toString() const
{
    QString prettyText = text;
    // Replace linebreaks with pretty char
    prettyText.replace('\n', '\xb6');
    return commandString(command) + " \"" + prettyText + "\"";
}

///////////////

Differ::Differ(const std::optional<QFuture<void>> &future)
    : m_future(future)
{
}

QList<Diff> Differ::diff(const QString &text1, const QString &text2)
{
    m_currentDiffMode = m_diffMode;
    if (isCanceled(m_future))
        return {};
    const QList<Diff> result = merge(preprocess1AndDiff(text1, text2));
    return isCanceled(m_future) ? QList<Diff>{} : result;
}

QList<Diff> Differ::unifiedDiff(const QString &text1, const QString &text2)
{
    if (isCanceled(m_future))
        return {};
    if (text1 == text2)
        return text1.isEmpty() ? QList<Diff>{} : QList<Diff>{Diff(Diff::Equal, text1)};
    int prefix = 0;
    int suffix = 0;
    if (m_currentDiffMode == LineMode) {
        const int matchingPrefix = commonPrefix(text1, text2);
        if (matchingPrefix > 0) {
            const QStringView sharedPrefix = QStringView(text1).first(matchingPrefix);
            prefix = sharedPrefix.lastIndexOf('\n') + 1;
        }
        const int limit = qMin(text1.size(), text2.size()) - prefix;
        while (suffix < limit && text1.at(text1.size() - suffix - 1)
                                     == text2.at(text2.size() - suffix - 1)) {
            ++suffix;
        }
        if (suffix > 0
            && (text1.size() - suffix == 0 || text1.at(text1.size() - suffix - 1) != '\n'
                || text2.size() - suffix == 0 || text2.at(text2.size() - suffix - 1) != '\n')) {
            const auto tail = QStringView(text1).last(suffix);
            const auto newline = tail.indexOf('\n');
            suffix = newline < 0 ? 0 : suffix - newline - 1;
        }
    }

    QString encodedText1;
    QString encodedText2;
    const QStringList subtexts = encode(text1.mid(prefix, text1.size() - prefix - suffix),
                                        text2.mid(prefix, text2.size() - prefix - suffix),
                                        &encodedText1,
                                        &encodedText2);

    const DiffMode diffMode = m_currentDiffMode;
    m_currentDiffMode = CharMode;

    // Each different subtext is a separate symbol
    // process these symbols as text with bigger alphabet
    QList<Diff> diffList = merge(diffEncoded(encodedText1, encodedText2));

    diffList = decode(diffList, subtexts);
    m_currentDiffMode = diffMode;
    if (prefix)
        diffList.prepend(Diff(Diff::Equal, text1.left(prefix)));
    if (suffix)
        diffList.append(Diff(Diff::Equal, text1.right(suffix)));
    return isCanceled(m_future) ? QList<Diff>{} : diffList;
}

void Differ::setDiffMode(Differ::DiffMode mode)
{
    m_diffMode = mode;
}

Differ::DiffMode Differ::diffMode() const
{
    return m_diffMode;
}

void Differ::setDiffAlgorithm(DiffAlgorithm algorithm)
{
    m_diffAlgorithm = algorithm;
}

Differ::DiffAlgorithm Differ::diffAlgorithm() const
{
    return m_diffAlgorithm;
}

QList<Diff> Differ::diffEncoded(const QString &text1, const QString &text2)
{
    switch (m_diffAlgorithm) {
    case Default:
    case Myers: return preprocess1AndDiff(text1, text2);
    case Patience: return diffPatience(text1, text2);
    case Histogram: return diffHistogram(text1, text2);
    }
    return {};
}

QList<Diff> Differ::preprocess1AndDiff(const QString &text1, const QString &text2)
{
    if (isCanceled(m_future))
        return {};
    if (text1.isNull() && text2.isNull())
        return {};

    if (text1 == text2) {
        QList<Diff> diffList;
        if (!text1.isEmpty())
            diffList.append(Diff(Diff::Equal, text1));
        return diffList;
    }

    QString newText1 = text1;
    QString newText2 = text2;
    QString prefix;
    QString suffix;
    const int prefixCount = commonPrefix(text1, text2);
    if (prefixCount) {
        prefix = text1.left(prefixCount);
        newText1 = text1.mid(prefixCount);
        newText2 = text2.mid(prefixCount);
    }
    const int suffixCount = commonSuffix(newText1, newText2);
    if (suffixCount) {
        suffix = newText1.right(suffixCount);
        newText1 = newText1.left(newText1.size() - suffixCount);
        newText2 = newText2.left(newText2.size() - suffixCount);
    }
    QList<Diff> diffList = preprocess2AndDiff(newText1, newText2);
    if (prefixCount)
        diffList.prepend(Diff(Diff::Equal, prefix));
    if (suffixCount)
        diffList.append(Diff(Diff::Equal, suffix));
    return diffList;
}

QList<Diff> Differ::preprocess2AndDiff(const QString &text1, const QString &text2)
{
    QList<Diff> diffList;

    if (text1.isEmpty()) {
        diffList.append(Diff(Diff::Insert, text2));
        return diffList;
    }

    if (text2.isEmpty()) {
        diffList.append(Diff(Diff::Delete, text1));
        return diffList;
    }

    if (text1.size() != text2.size()) {
        const QString longtext = text1.size() > text2.size() ? text1 : text2;
        const QString shorttext = text1.size() > text2.size() ? text2 : text1;
        const int i = longtext.indexOf(shorttext);
        if (i != -1) {
            const Diff::Command command = (text1.size() > text2.size())
                    ? Diff::Delete : Diff::Insert;
            diffList.append(Diff(command, longtext.left(i)));
            diffList.append(Diff(Diff::Equal, shorttext));
            diffList.append(Diff(command, longtext.mid(i + shorttext.size())));
            return diffList;
        }

        if (shorttext.size() == 1) {
            diffList.append(Diff(Diff::Delete, text1));
            diffList.append(Diff(Diff::Insert, text2));
            return diffList;
        }
    }

    // Short texts are diffed character wise directly, which gives the same
    // result more cheaply - except with patience and histogram, which need
    // the subtexts to look for uncommon ones among them.
    if (m_currentDiffMode != Differ::CharMode
        && (m_diffAlgorithm == Patience || m_diffAlgorithm == Histogram
            || (text1.size() > 80 && text2.size() > 80))) {
        return diffNonCharMode(text1, text2);
    }

    return diffMyers(text1, text2);
}

QList<Diff> Differ::diffMyers(const QString &text1, const QString &text2)
{
    const int n = text1.size();
    const int m = text2.size();
    const bool odd = (n + m) % 2;
    const int D = odd ? (n + m) / 2 + 1 : (n + m) / 2;
    const int delta = n - m;
    const int vShift = D;
    int *forwardV = new int[2 * D + 1]; // free me
    int *reverseV = new int[2 * D + 1]; // free me
    for (int i = 0; i <= 2 * D; i++) {
        forwardV[i] = -1;
        reverseV[i] = -1;
    }
    forwardV[vShift + 1] = 0;
    reverseV[vShift + 1] = 0;
    int kMinForward = -D;
    int kMaxForward = D;
    int kMinReverse = -D;
    int kMaxReverse = D;
    for (int d = 0; d <= D; d++) {
        if (m_future && m_future->isCanceled()) {
            delete [] forwardV;
            delete [] reverseV;
            return {};
        }
        // going forward
        for (int k = qMax(-d, kMinForward + qAbs(d + kMinForward) % 2);
             k <= qMin(d, kMaxForward - qAbs(d + kMaxForward) % 2);
             k = k + 2) {
            int x;
            if (k == -d || (k < d && forwardV[k + vShift - 1] < forwardV[k + vShift + 1]))
                x = forwardV[k + vShift + 1]; // copy vertically from diagonal k + 1, y increases, y may exceed the graph
            else
                x = forwardV[k + vShift - 1] + 1; // copy horizontally from diagonal k - 1, x increases, x may exceed the graph
            int y = x - k;

            if (x > n) {
                kMaxForward = k - 1; // we are beyond the graph (right border), don't check diagonals >= current k anymore
            } else if (y > m) {
                kMinForward = k + 1; // we are beyond the graph (bottom border), don't check diagonals <= current k anymore
            } else {
                // find snake
                while (x < n && y < m) {
                    if (text1.at(x) != text2.at(y))
                        break;
                    x++;
                    y++;
                }
                forwardV[k + vShift] = x;
                if (odd) { // check if overlap
                    if (k >= delta - (d - 1) && k <= delta + (d - 1)) {
                        if (n - reverseV[delta - k + vShift] <= x) {
                            delete [] forwardV;
                            delete [] reverseV;
                            return diffMyersSplit(text1, x, text2, y);
                        }
                    }
                }
            }
        }
        // in reverse direction
        for (int k = qMax(-d, kMinReverse + qAbs(d + kMinReverse) % 2);
             k <= qMin(d, kMaxReverse - qAbs(d + kMaxReverse) % 2);
             k = k + 2) {
            int x;
            if (k == -d || (k < d && reverseV[k + vShift - 1] < reverseV[k + vShift + 1]))
                x = reverseV[k + vShift + 1];
            else
                x = reverseV[k + vShift - 1] + 1;
            int y = x - k;

            if (x > n) {
                kMaxReverse = k - 1; // we are beyond the graph (right border), don't check diagonals >= current k anymore
            } else if (y > m) {
                kMinReverse = k + 1; // we are beyond the graph (bottom border), don't check diagonals <= current k anymore
            } else {
                // find snake
                while (x < n && y < m) {
                    if (text1.at(n - x - 1) != text2.at(m - y - 1))
                        break;
                    x++;
                    y++;
                }
                reverseV[k + vShift] = x;
                if (!odd) { // check if overlap
                    if (k >= delta - d && k <= delta + d) {
                        if (n - forwardV[delta - k + vShift] <= x) {
                            delete [] forwardV;
                            delete [] reverseV;
                            return diffMyersSplit(text1, n - x, text2, m - x + k);
                        }
                    }
                }
            }
        }
    }
    delete [] forwardV;
    delete [] reverseV;

    // Completely different
    QList<Diff> diffList;
    diffList.append(Diff(Diff::Delete, text1));
    diffList.append(Diff(Diff::Insert, text2));
    return diffList;
}

QList<Diff> Differ::diffMyersSplit(
        const QString &text1, int x,
        const QString &text2, int y)
{
    const QString text11 = text1.left(x);
    const QString text12 = text1.mid(x);
    const QString text21 = text2.left(y);
    const QString text22 = text2.mid(y);

    const QList<Diff> &diffList1 = preprocess1AndDiff(text11, text21);
    const QList<Diff> &diffList2 = preprocess1AndDiff(text12, text22);
    return diffList1 + diffList2;
}

// The pairs of positions <in text1, in text2> of the symbols that occur exactly
// once in each text, reduced to the longest sequence that is increasing on both
// sides. Those are the anchors of a patience diff: they can be lined up without
// crossing each other, and no other pairing of them is more plausible.
static QList<QPair<int, int>> patienceAnchors(const QString &text1, const QString &text2)
{
    QHash<QChar, int> count1;
    QHash<QChar, int> count2;
    QHash<QChar, int> position2;
    for (const QChar &c : text1)
        ++count1[c];
    for (int i = 0; i < text2.size(); ++i) {
        const QChar c = text2.at(i);
        ++count2[c];
        position2.insert(c, i);
    }

    // the candidates, in the order of text1
    QList<QPair<int, int>> candidates;
    for (int i = 0; i < text1.size(); ++i) {
        const QChar c = text1.at(i);
        if (count1.value(c) == 1 && count2.value(c) == 1)
            candidates.append({i, position2.value(c)});
    }
    if (candidates.size() < 2)
        return candidates;

    // longest strictly increasing subsequence of the text2 positions, by
    // patience sorting: tails[n] is the candidate ending the shortest
    // increasing sequence of length n + 1 found so far
    QList<int> tails;
    QList<int> previous(candidates.size(), -1);
    for (int candidate = 0; candidate < candidates.size(); ++candidate) {
        const int position = candidates.at(candidate).second;
        int low = 0;
        int high = tails.size();
        while (low < high) {
            const int middle = (low + high) / 2;
            if (candidates.at(tails.at(middle)).second < position)
                low = middle + 1;
            else
                high = middle;
        }
        if (low > 0)
            previous[candidate] = tails.at(low - 1);
        if (low == tails.size())
            tails.append(candidate);
        else
            tails[low] = candidate;
    }

    QList<QPair<int, int>> anchors;
    for (int candidate = tails.isEmpty() ? -1 : tails.last(); candidate >= 0;
         candidate = previous.at(candidate)) {
        anchors.prepend(candidates.at(candidate));
    }
    return anchors;
}

QList<Diff> Differ::diffPatience(const QString &text1, const QString &text2)
{
    if (m_future && m_future->isCanceled())
        return {};

    if (text1 == text2) {
        if (text1.isEmpty())
            return {};
        return {Diff(Diff::Equal, text1)};
    }
    if (text1.isEmpty())
        return {Diff(Diff::Insert, text2)};
    if (text2.isEmpty())
        return {Diff(Diff::Delete, text1)};

    // the common ends need no anchors, and trimming them lets a symbol that
    // occurs once in the rest of the texts act as one
    QString newText1 = text1;
    QString newText2 = text2;
    const int prefixCount = commonPrefix(text1, text2);
    if (prefixCount) {
        newText1 = text1.mid(prefixCount);
        newText2 = text2.mid(prefixCount);
    }
    const int suffixCount = commonSuffix(newText1, newText2);
    if (suffixCount) {
        newText1.chop(suffixCount);
        newText2.chop(suffixCount);
    }

    QList<Diff> diffList = diffPatienceBetweenAnchors(newText1, newText2);
    if (prefixCount)
        diffList.prepend(Diff(Diff::Equal, text1.left(prefixCount)));
    if (suffixCount)
        diffList.append(Diff(Diff::Equal, text1.right(suffixCount)));
    return diffList;
}

// Splits the texts at their anchors and diffs the regions between them the same
// way, recursively. A region without anchors - no symbol of it is unique on both
// sides - is left to the Myers diff.
QList<Diff> Differ::diffPatienceBetweenAnchors(const QString &text1, const QString &text2)
{
    if (text1.isEmpty() && text2.isEmpty())
        return {};
    if (text1.isEmpty())
        return {Diff(Diff::Insert, text2)};
    if (text2.isEmpty())
        return {Diff(Diff::Delete, text1)};

    const QList<QPair<int, int>> anchors = patienceAnchors(text1, text2);
    if (anchors.isEmpty())
        return preprocess2AndDiff(text1, text2);

    QList<Diff> diffList;
    int position1 = 0;
    int position2 = 0;
    for (const QPair<int, int> &anchor : anchors) {
        // the anchors themselves are equal, the regions in between are diffed
        // with the anchors found inside them
        diffList += diffPatience(text1.mid(position1, anchor.first - position1),
                                 text2.mid(position2, anchor.second - position2));
        diffList.append(Diff(Diff::Equal, text1.mid(anchor.first, 1)));
        position1 = anchor.first + 1;
        position2 = anchor.second + 1;
    }
    diffList += diffPatience(text1.mid(position1), text2.mid(position2));
    return diffList;
}

QList<Diff> Differ::diffHistogram(const QString &text1, const QString &text2)
{
    struct Region {
        int start1;
        int end1;
        int start2;
        int end2;
        bool equal = false;
    };
    QList<Region> pending{{0, int(text1.size()), 0, int(text2.size())}};
    QList<Diff> result;
    while (!pending.isEmpty()) {
        if (m_future && m_future->isCanceled())
            return {};
        Region region = pending.takeLast();
        if (region.equal) {
            result.append(Diff(Diff::Equal,
                               text1.mid(region.start1, region.end1 - region.start1)));
            continue;
        }
        const int prefixStart = region.start1;
        while (region.start1 < region.end1 && region.start2 < region.end2
               && text1.at(region.start1) == text2.at(region.start2)) {
            ++region.start1;
            ++region.start2;
        }
        if (region.start1 > prefixStart)
            result.append(Diff(Diff::Equal, text1.mid(prefixStart, region.start1 - prefixStart)));
        const int suffixEnd = region.end1;
        while (region.start1 < region.end1 && region.start2 < region.end2
               && text1.at(region.end1 - 1) == text2.at(region.end2 - 1)) {
            --region.end1;
            --region.end2;
        }
        if (region.end1 < suffixEnd)
            pending.append({region.end1, suffixEnd, 0, 0, true});
        if (region.start1 == region.end1 || region.start2 == region.end2) {
            if (region.start1 < region.end1) {
                result.append(Diff(Diff::Delete,
                                   text1.mid(region.start1, region.end1 - region.start1)));
            }
            if (region.start2 < region.end2) {
                result.append(Diff(Diff::Insert,
                                   text2.mid(region.start2, region.end2 - region.start2)));
            }
            continue;
        }

        // Bound the number of candidate matches per symbol. Highly repetitive
        // regions without a rare common symbol are left to Myers.
        constexpr int maxOccurrences = 64;
        QHash<QChar, QList<int>> positions;
        for (int i = region.start1; i < region.end1; ++i) {
            QList<int> &occurrences = positions[text1.at(i)];
            if (occurrences.size() <= maxOccurrences)
                occurrences.append(i);
        }
        Region best{};
        int bestLength = 0;
        int bestOccurrences = maxOccurrences + 1;
        bool hasCommonSymbol = false;
        for (int j = region.start2; j < region.end2;) {
            if (m_future && m_future->isCanceled())
                return {};
            int nextPosition = j + 1;
            const auto it = positions.constFind(text2.at(j));
            if (it != positions.cend()) {
                hasCommonSymbol = true;
                if (it->size() <= bestOccurrences && it->size() <= maxOccurrences) {
                    int nextCandidate = region.start1;
                    for (int i : *it) {
                        if (i < nextCandidate)
                            continue;
                        Region match{i, i + 1, j, j + 1};
                        int occurrences = it->size();
                        while (match.start1 > region.start1 && match.start2 > region.start2
                               && text1.at(match.start1 - 1) == text2.at(match.start2 - 1)) {
                            --match.start1;
                            --match.start2;
                            occurrences = qMin(occurrences,
                                               int(positions.constFind(text1.at(match.start1))->size()));
                        }
                        while (match.end1 < region.end1 && match.end2 < region.end2
                               && text1.at(match.end1) == text2.at(match.end2)) {
                            occurrences = qMin(occurrences,
                                               int(positions.constFind(text1.at(match.end1))->size()));
                            ++match.end1;
                            ++match.end2;
                        }
                        nextCandidate = match.end1;
                        nextPosition = qMax(nextPosition, match.end2);
                        const int length = match.end1 - match.start1;
                        if (occurrences < bestOccurrences
                            || (occurrences == bestOccurrences && length > bestLength)) {
                            best = match;
                            bestLength = length;
                            bestOccurrences = occurrences;
                        }
                    }
                }
            }
            j = nextPosition;
        }
        if (!bestLength) {
            const QString left = text1.mid(region.start1, region.end1 - region.start1);
            const QString right = text2.mid(region.start2, region.end2 - region.start2);
            if (hasCommonSymbol)
                result += preprocess2AndDiff(left, right);
            else
                result += QList<Diff>{Diff(Diff::Delete, left), Diff(Diff::Insert, right)};
            continue;
        }
        pending.append({best.end1, region.end1, best.end2, region.end2});
        pending.append({best.start1, best.end1, best.start2, best.end2, true});
        pending.append({region.start1, best.start1, region.start2, best.start2});
    }
    return result;
}

QList<Diff> Differ::diffNonCharMode(const QString &text1, const QString &text2)
{
    QString encodedText1;
    QString encodedText2;
    QStringList subtexts = encode(text1, text2, &encodedText1, &encodedText2);

    DiffMode diffMode = m_currentDiffMode;
    m_currentDiffMode = CharMode;

    // Each different subtext is a separate symbol
    // process these symbols as text with bigger alphabet
    QList<Diff> diffList = diffEncoded(encodedText1, encodedText2);

    diffList = decode(diffList, subtexts);

    QString lastDelete;
    QString lastInsert;
    QList<Diff> newDiffList;
    for (int i = 0; i <= diffList.size(); i++) {
        if (m_future && m_future->isCanceled()) {
            m_currentDiffMode = diffMode;
            return {};
        }
        const Diff diffItem = i < diffList.size()
                  ? diffList.at(i)
                  : Diff(Diff::Equal); // dummy, ensure we process to the end
                                       // even when diffList doesn't end with equality
        if (diffItem.command == Diff::Delete) {
            lastDelete += diffItem.text;
        } else if (diffItem.command == Diff::Insert) {
            lastInsert += diffItem.text;
        } else { // Diff::Equal
            if (!(lastDelete.isEmpty() && lastInsert.isEmpty())) {
                // Rediff here on char basis
                newDiffList += preprocess1AndDiff(lastDelete, lastInsert);

                lastDelete.clear();
                lastInsert.clear();
            }
            newDiffList.append(diffItem);
        }
    }

    m_currentDiffMode = diffMode;
    return newDiffList;
}

QStringList Differ::encode(const QString &text1,
                                  const QString &text2,
                                  QString *encodedText1,
                                  QString *encodedText2)
{
    QStringList lines{{}}; // don't use code: 0
    QMap<QString, int> lineToCode;

    constexpr int maxCode = std::numeric_limits<ushort>::max();
    bool overflow = false;
    *encodedText1 = encode(text1, &lines, &lineToCode, maxCode + 1, &overflow);
    if (!overflow)
        *encodedText2 = encode(text2, &lines, &lineToCode, maxCode + 1, &overflow);
    if (!overflow || isCanceled(m_future))
        return lines;

    // Reserve identifiers for a fallback token from each input.
    lines = QStringList{{}};
    lineToCode.clear();
    *encodedText1 = encode(text1, &lines, &lineToCode, maxCode / 2);
    *encodedText2 = encode(text2, &lines, &lineToCode, maxCode);

    return lines;
}

int Differ::findSubtextEnd(const QString &text,
                                  int subtextStart)
{
    if (m_currentDiffMode == Differ::LineMode) {
        int subtextEnd = text.indexOf('\n', subtextStart);
        if (subtextEnd == -1)
            subtextEnd = text.size() - 1;
        return ++subtextEnd;
    } else if (m_currentDiffMode == Differ::WordMode) {
        if (!text.at(subtextStart).isLetter())
            return subtextStart + 1;
        int i = subtextStart + 1;

        const int count = text.size();
        while (i < count && text.at(i).isLetter())
            i++;
        return i;
    }
    return subtextStart + 1; // CharMode
}

QString Differ::encode(const QString &text,
                       QStringList *lines,
                       QMap<QString, int> *lineToCode,
                       int maxCode,
                       bool *overflow)
{
    int subtextStart = 0;
    QString codes;
    while (subtextStart < text.size()) {
        if (isCanceled(m_future))
            return {};
        int subtextEnd = findSubtextEnd(text, subtextStart);
        QString line = text.mid(subtextStart, subtextEnd - subtextStart);
        auto it = lineToCode->constFind(line);
        if (it == lineToCode->cend() && lines->size() >= maxCode) {
            if (overflow) {
                *overflow = true;
                return {};
            }
            // Keep the remaining input in one symbol rather than wrapping the code.
            subtextEnd = text.size();
            line = text.mid(subtextStart);
            it = lineToCode->constFind(line);
        }
        subtextStart = subtextEnd;

        if (it != lineToCode->cend()) {
            codes += QChar(static_cast<ushort>(it.value()));
        } else {
            lines->append(line);
            lineToCode->insert(line, lines->size() - 1);
            codes += QChar(static_cast<ushort>(lines->size() - 1));
        }
    }
    return codes;
}

QList<Diff> Differ::merge(const QList<Diff> &diffList)
{
    QString lastDelete;
    QString lastInsert;
    QList<Diff> newDiffList;
    for (int i = 0; i <= diffList.size(); i++) {
        Diff diff = i < diffList.size()
                  ? diffList.at(i)
                  : Diff(Diff::Equal); // dummy, ensure we process to the end
                                       // even when diffList doesn't end with equality
        if (diff.command == Diff::Delete) {
            lastDelete += diff.text;
        } else if (diff.command == Diff::Insert) {
            lastInsert += diff.text;
        } else { // Diff::Equal
            if (!(lastDelete.isEmpty() && lastInsert.isEmpty())) {

                // common prefix
                const int prefixCount = commonPrefix(lastDelete, lastInsert);
                if (prefixCount) {
                    const QString prefix = lastDelete.left(prefixCount);
                    lastDelete = lastDelete.mid(prefixCount);
                    lastInsert = lastInsert.mid(prefixCount);

                    if (!newDiffList.isEmpty()
                            && newDiffList.last().command == Diff::Equal) {
                        newDiffList.last().text += prefix;
                    } else {
                        newDiffList.append(Diff(Diff::Equal, prefix));
                    }
                }

                // common suffix
                const int suffixCount = commonSuffix(lastDelete, lastInsert);
                if (suffixCount) {
                    const QString suffix = lastDelete.right(suffixCount);
                    lastDelete = lastDelete.left(lastDelete.size() - suffixCount);
                    lastInsert = lastInsert.left(lastInsert.size() - suffixCount);

                    diff.text.prepend(suffix);
                }

                // append delete / insert / equal
                if (!lastDelete.isEmpty())
                    newDiffList.append(Diff(Diff::Delete, lastDelete));
                if (!lastInsert.isEmpty())
                    newDiffList.append(Diff(Diff::Insert, lastInsert));
                if (!diff.text.isEmpty())
                    newDiffList.append(diff);
                lastDelete.clear();
                lastInsert.clear();
            } else { // join with last equal diff
                if (!newDiffList.isEmpty()
                        && newDiffList.last().command == Diff::Equal) {
                    newDiffList.last().text += diff.text;
                } else {
                    if (!diff.text.isEmpty())
                        newDiffList.append(diff);
                }
            }
        }
    }

    QList<Diff> squashedDiffList = squashEqualities(newDiffList);
    if (squashedDiffList.size() != newDiffList.size())
        return merge(squashedDiffList);

    return squashedDiffList;
}

static bool containsDeleteAndInsert(const QList<Diff> &diffList)
{
    bool hasDelete = false;
    bool hasInsert = false;
    for (const Diff &diff : diffList) {
        hasDelete |= diff.command == Diff::Delete;
        hasInsert |= diff.command == Diff::Insert;
        if (hasDelete && hasInsert)
            return true;
    }
    return false;
}

// An edit between two equalities can slide along the text as long as the character it
// gives up on one side is the one it takes up on the other. Unless it already consists
// of whole lines, slide it to the nearest position at which it does, if there is one.
static void slideToLineBoundaries(QString &before, QString &edit, QString &after,
                                  bool beforeStartsLine)
{
    const int start = before.size();
    const int length = edit.size();
    const int size = start + length + after.size();
    const auto at = [&](int position) {
        if (position < start)
            return before.at(position);
        if (position < start + length)
            return edit.at(position - start);
        return after.at(position - start - length);
    };
    const auto slice = [&](int from, int to) {
        QString result;
        result.reserve(to - from);
        for (int position = from; position < to; ++position)
            result.append(at(position));
        return result;
    };
    const auto isAligned = [&](int position) {
        const bool startsLine = position == 0 ? beforeStartsLine : at(position - 1) == '\n';
        return startsLine && at(position + length - 1) == '\n';
    };

    if (isAligned(start))
        return;
    int left = start;
    int right = start;
    bool canSlideLeft = true;
    bool canSlideRight = true;
    while (canSlideLeft || canSlideRight) {
        canSlideLeft = canSlideLeft && left > 0 && at(left - 1) == at(left + length - 1);
        if (canSlideLeft && isAligned(--left)) {
            after.prepend(slice(left + length, start + length));
            edit = slice(left, left + length);
            before.truncate(left);
            return;
        }
        canSlideRight = canSlideRight && right + length < size
                        && at(right) == at(right + length);
        if (canSlideRight && isAligned(++right)) {
            before.append(slice(start, right));
            edit = slice(right, right + length);
            after.remove(0, right - start);
            return;
        }
    }
}

static QList<Diff> cleanupLineBoundaries(const QList<Diff> &diffList)
{
    // All edits are of one kind. An edit that slides to the start of the equality in front
    // of it joins the edits before that, so it starts a line if the equalities so far end
    // with one.
    QList<Diff> result = diffList;
    bool equalitiesEndLine = true;
    for (int i = 1; i + 1 < result.size(); ++i) {
        if (i >= 2) {
            const Diff &previous = result.at(i - 2);
            if (previous.command == Diff::Equal && !previous.text.isEmpty())
                equalitiesEndLine = previous.text.endsWith('\n');
        }

        Diff &edit = result[i];
        if (edit.command == Diff::Equal || !edit.text.contains('\n'))
            continue;

        Diff &before = result[i - 1];
        Diff &after = result[i + 1];
        if (before.command != Diff::Equal || after.command != Diff::Equal)
            continue;

        slideToLineBoundaries(before.text, edit.text, after.text, equalitiesEndLine);
    }

    QList<Diff> joined;
    for (const Diff &diff : std::as_const(result)) {
        if (diff.text.isEmpty())
            continue;
        if (!joined.isEmpty() && joined.last().command == diff.command)
            joined.last().text += diff.text;
        else
            joined.append(diff);
    }
    return joined;
}

// Semantic cleanup turns every equality that is not longer than the edits around it into
// an edit, which suits character diffs but not whole lines: an unchanged block of
// lines between two large insertions would be shown as removed and added again. Equal
// whole lines therefore stay as they are, and only the text between them is cleaned up.
static QList<Diff> cleanupBetweenEqualLines(const QList<Diff> &diffList)
{
    QList<Diff> result;
    QList<Diff> segment;
    const auto flush = [&] {
        result += Differ::cleanupSemantics(segment);
        segment.clear();
    };
    bool oldAtLineStart = true;
    bool newAtLineStart = true;
    for (const Diff &diff : diffList) {
        const bool atLineStart = oldAtLineStart && newAtLineStart;
        if (diff.command != Diff::Insert && !diff.text.isEmpty())
            oldAtLineStart = diff.text.endsWith('\n');
        if (diff.command != Diff::Delete && !diff.text.isEmpty())
            newAtLineStart = diff.text.endsWith('\n');

        const int lastNewline = diff.text.lastIndexOf('\n');
        const int start = atLineStart ? 0 : diff.text.indexOf('\n') + 1;
        const int end = lastNewline + 1;
        if (diff.command != Diff::Equal || lastNewline < 0 || start >= end) {
            segment.append(diff);
            continue;
        }
        segment.append(Diff(Diff::Equal, diff.text.left(start)));
        flush();
        result.append(Diff(Diff::Equal, diff.text.mid(start, end - start)));
        segment.append(Diff(Diff::Equal, diff.text.mid(end)));
    }
    flush();
    return Differ::merge(result);
}

QList<Diff> Differ::cleanupLineDiffSemantics(const QList<Diff> &diffList)
{
    if (containsDeleteAndInsert(diffList))
        return cleanupBetweenEqualLines(diffList);
    return cleanupLineBoundaries(diffList);
}

QList<Diff> Differ::cleanupSemantics(const QList<Diff> &diffList)
{
    struct EqualityData
    {
        int equalityIndex = 0;
        int textCount = 0;
        int deletesBefore = 0;
        int insertsBefore = 0;
        int deletesAfter = 0;
        int insertsAfter = 0;
    };
    int deletes = 0;
    int inserts = 0;
    // equality index, equality data
    QList<EqualityData> equalities;
    for (int i = 0; i <= diffList.size(); i++) {
        const Diff diff = i < diffList.size()
                  ? diffList.at(i)
                  : Diff(Diff::Equal); // dummy, ensure we process to the end
                                       // even when diffList doesn't end with equality
        if (diff.command == Diff::Equal) {
            if (!equalities.isEmpty()) {
                EqualityData &previousData = equalities.last();
                previousData.deletesAfter = deletes;
                previousData.insertsAfter = inserts;
            }
            if (i < diffList.size()) { // don't insert dummy
                EqualityData data;
                data.equalityIndex = i;
                data.textCount = diff.text.size();
                data.deletesBefore = deletes;
                data.insertsBefore = inserts;
                equalities.append(data);
                deletes = 0;
                inserts = 0;
            }
        } else {
            if (diff.command == Diff::Delete)
                deletes += diff.text.size();
            else if (diff.command == Diff::Insert)
                inserts += diff.text.size();
        }
    }

    QMap<int, bool> equalitiesToBeSplit;
    int i = 0;
    while (i < equalities.size()) {
        const EqualityData &data = equalities.at(i);
        if (data.textCount <= qMax(data.deletesBefore, data.insertsBefore)
                && data.textCount <= qMax(data.deletesAfter, data.insertsAfter)) {
            if (i > 0) {
                EqualityData &previousData = equalities[i - 1];
                previousData.deletesAfter += data.textCount + data.deletesAfter;
                previousData.insertsAfter += data.textCount + data.insertsAfter;
            }
            if (i < equalities.size() - 1) {
                EqualityData &nextData = equalities[i + 1];
                nextData.deletesBefore += data.textCount + data.deletesBefore;
                nextData.insertsBefore += data.textCount + data.insertsBefore;
            }
            equalitiesToBeSplit.insert(data.equalityIndex, true);
            equalities.removeAt(i);
            if (i > 0)
                i--; // reexamine previous equality
        } else {
            i++;
        }
    }

    QList<Diff> newDiffList;
    for (int i = 0; i < diffList.size(); i++) {
        const Diff &diff = diffList.at(i);
        if (equalitiesToBeSplit.contains(i)) {
            newDiffList.append(Diff(Diff::Delete, diff.text));
            newDiffList.append(Diff(Diff::Insert, diff.text));
        } else {
            newDiffList.append(diff);
        }
    }

    return cleanupOverlaps(merge(cleanupSemanticsLossless(merge(newDiffList))));
}

QList<Diff> Differ::cleanupSemanticsLossless(const QList<Diff> &diffList)
{
    if (diffList.size() < 3) // we need at least 3 items
        return diffList;

    QList<Diff> newDiffList;
    Diff prevDiff = diffList.at(0);
    Diff thisDiff = diffList.at(1);
    Diff nextDiff = diffList.at(2);
    int i = 2;
    while (i < diffList.size()) {
        if (prevDiff.command == Diff::Equal
                && nextDiff.command == Diff::Equal) {

            // Single edit surrounded by equalities
            QString equality1 = prevDiff.text;
            QString edit = thisDiff.text;
            QString equality2 = nextDiff.text;

            // Shift the edit as far left as possible
            const int suffixCount = commonSuffix(equality1, edit);
            if (suffixCount) {
                const QString commonString = edit.mid(edit.size() - suffixCount);
                equality1 = equality1.left(equality1.size() - suffixCount);
                edit = commonString + edit.left(edit.size() - suffixCount);
                equality2 = commonString + equality2;
            }

            // Step char by char right, looking for the best score
            QString bestEquality1 = equality1;
            QString bestEdit = edit;
            QString bestEquality2 = equality2;
            int bestScore = cleanupSemanticsScore(equality1, edit)
                    + cleanupSemanticsScore(edit, equality2);

            while (!edit.isEmpty() && !equality2.isEmpty()
                   && edit.at(0) == equality2.at(0)) {
                equality1 += edit.at(0);
                edit = edit.mid(1) + equality2.at(0);
                equality2 = equality2.mid(1);
                const int score = cleanupSemanticsScore(equality1, edit)
                        + cleanupSemanticsScore(edit, equality2);
                if (score >= bestScore) {
                    bestEquality1 = equality1;
                    bestEdit = edit;
                    bestEquality2 = equality2;
                    bestScore = score;
                }
            }
            prevDiff.text = bestEquality1;
            thisDiff.text = bestEdit;
            nextDiff.text = bestEquality2;

            if (!bestEquality1.isEmpty())
                newDiffList.append(prevDiff); // append modified equality1
            if (bestEquality2.isEmpty()) {
                i++;
                if (i < diffList.size())
                    nextDiff = diffList.at(i); // omit equality2
            }
        } else {
            newDiffList.append(prevDiff); // append prevDiff
        }
        prevDiff = thisDiff;
        thisDiff = nextDiff;
        i++;
        if (i < diffList.size())
            nextDiff = diffList.at(i);
    }
    newDiffList.append(prevDiff);
    if (i == diffList.size())
        newDiffList.append(thisDiff);
    return newDiffList;
}

} // namespace Utils
