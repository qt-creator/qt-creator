// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "inlinediff.h"
#include "textdiffmodel.h"

#include "inlinediff_p.h"

#include "diffalgorithm.h"
#include "diffeditorconstants.h"
#include "diffeditoricons.h"
#include "diffeditortr.h"
#include "diffutils.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/documentmanager.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/icore.h>
#include <coreplugin/vcsmanager.h>

#include <cpaster/codepasterservice.h>

#include <extensionsystem/pluginmanager.h>

#include <texteditor/displaysettings.h>
#include <texteditor/fontsettings.h>
#include <texteditor/indenter.h>
#include <texteditor/marginsettings.h>
#include <texteditor/syntaxhighlighter.h>
#include <texteditor/textdocument.h>
#include <texteditor/textdocumentlayout.h>
#include <texteditor/texteditor.h>
#include <texteditor/texteditorconstants.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/differ.h>
#include <utils/infobar.h>
#include <utils/mimeconstants.h>
#include <utils/mimeutils.h>
#include <utils/plaintextedit/texteditorlayout.h>
#include <utils/qtcassert.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stringutils.h>
#include <utils/theme/theme.h>
#include <utils/widgets.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <utils/utilsicons.h>

#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QComboBox>
#include <QDataStream>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QTextLayout>
#include <QVBoxLayout>

#include <optional>
#include <tuple>
#include <QPointer>
#include <QScrollBar>
#include <QSplitter>
#include <QTextBlock>
#include <QTextDocument>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>

using namespace Core;
using namespace TextEditor;
using namespace Utils;

namespace DiffEditor {

namespace {
class InlineDiffEditor;
}

static QHash<TextDocument *, InlineDiffEditor *> &editorRegistry()
{
    static QHash<TextDocument *, InlineDiffEditor *> registry;
    return registry;
}

// changedPositions: <start position, end position>, -1 meaning a continuation
// from the previous or into the next line, see TextLineData
static InlineDiffDecorator::CharRanges toCharRanges(
    const QMap<int, int> &changedPositions, int lineLength)
{
    InlineDiffDecorator::CharRanges result;
    for (auto it = changedPositions.cbegin(); it != changedPositions.cend(); ++it) {
        const int start = qMax(0, it.key());
        const int end = it.value() < 0 ? lineLength : it.value();
        if (end > start)
            result.append({start, end - start});
    }
    return result;
}

InlineDiffRenderModel mapChunkToRenderModel(const ChunkData &chunk,
                                            bool baselineEndsWithNewline,
                                            bool editorEndsWithNewline)
{
    InlineDiffRenderModel model;
    model.computed = true;
    model.baselineEndsWithNewline = baselineEndsWithNewline;
    model.editorEndsWithNewline = editorEndsWithNewline;

    // The "line" after a trailing newline is not a real line. It is the last
    // line of its side, so skip it when it ends up in a non-equal row, paired
    // with real additions or deletions at the end of the file.
    int phantomLeftRow = -1;
    int phantomRightRow = -1;
    for (int i = 0; i < chunk.rows.size(); ++i) {
        if (baselineEndsWithNewline
            && chunk.rows.at(i).line[LeftSide].textLineType == TextLineData::TextLine) {
            phantomLeftRow = i;
        }
        if (editorEndsWithNewline
            && chunk.rows.at(i).line[RightSide].textLineType == TextLineData::TextLine) {
            phantomRightRow = i;
        }
    }

    int leftLine = chunk.startingLineNumber[LeftSide] + 1;   // 1-based baseline line
    int rightLine = chunk.startingLineNumber[RightSide] + 1; // 1-based editor line
    int runStartLeftLine = -1;
    int runStartRightLine = -1;
    int runLeftCount = 0;  // real baseline lines in the run, without the phantom
    int runRightCount = 0; // real editor lines in the run, without the phantom
    InlineDiffDecorator::GhostBlock pendingGhost;
    InlineDiffDecorator::ChangedRange pendingChange;
    QHash<int, QChar> pendingBaselineSigns;
    bool hasPendingChange = false;

    const auto flushRun = [&] {
        if (runStartRightLine < 0)
            return;
        if (runLeftCount == 0 && runRightCount == 0) {
            // the run consisted of phantom rows only: there is nothing to
            // show, and a hunk for it would offer unactionable buttons
            pendingGhost = {};
            pendingChange = {};
            pendingBaselineSigns.clear();
            hasPendingChange = false;
            runStartLeftLine = -1;
            runStartRightLine = -1;
            return;
        }
        if (!pendingGhost.lines.isEmpty()) {
            pendingGhost.anchorLine = runStartRightLine;
            pendingGhost.baselineStartLine = runStartLeftLine;
            model.ghosts.append(pendingGhost);
        }
        if (hasPendingChange)
            model.changes.append(pendingChange);
        if (runLeftCount > 0) {
            InlineDiffDecorator::ChangedRange baselineRange;
            baselineRange.startLine = runStartLeftLine;
            baselineRange.endLine = runStartLeftLine + runLeftCount - 1;
            baselineRange.diffSigns = pendingBaselineSigns;
            for (int i = 0; i < runLeftCount && i < pendingGhost.charHighlights.size(); ++i) {
                if (!pendingGhost.charHighlights.at(i).isEmpty())
                    baselineRange.charHighlights.insert(runStartLeftLine + i,
                                                        pendingGhost.charHighlights.at(i));
            }
            model.baselineChanges.append(baselineRange);
        }
        InlineDiffChunk hunk;
        hunk.editorStartLine = runStartRightLine;
        hunk.editorLineCount = runRightCount;
        hunk.baselineStartLine = runStartLeftLine;
        hunk.baselineLines = pendingGhost.lines;
        model.hunks.append(hunk);
        pendingGhost = {};
        pendingChange = {};
        pendingBaselineSigns.clear();
        hasPendingChange = false;
        runStartLeftLine = -1;
        runStartRightLine = -1;
        runLeftCount = 0;
        runRightCount = 0;
    };

    for (int i = 0; i < chunk.rows.size(); ++i) {
        const RowData &row = chunk.rows.at(i);
        if (row.equal) {
            flushRun();
            ++leftLine;
            ++rightLine;
            continue;
        }
        if (runStartRightLine < 0) {
            runStartLeftLine = leftLine;
            runStartRightLine = rightLine;
        }
        const TextLineData &left = row.line[LeftSide];
        const TextLineData &right = row.line[RightSide];
        if (left.textLineType == TextLineData::TextLine) {
            if (i != phantomLeftRow) {
                ++runLeftCount;
                pendingGhost.lines.append(left.text);
                pendingGhost.charHighlights.append(
                    toCharRanges(left.changedPositions, int(left.text.size())));
                const QChar sign = DiffUtils::changeSign(row, LeftSide);
                pendingGhost.diffSigns.append(sign);
                pendingBaselineSigns.insert(leftLine, sign);
            }
            ++leftLine;
        }
        if (right.textLineType == TextLineData::TextLine) {
            if (i != phantomRightRow) {
                ++runRightCount;
                if (!hasPendingChange) {
                    pendingChange.startLine = rightLine;
                    hasPendingChange = true;
                }
                pendingChange.endLine = rightLine;
                pendingChange.diffSigns.insert(rightLine, DiffUtils::changeSign(row, RightSide));
                const InlineDiffDecorator::CharRanges ranges
                    = toCharRanges(right.changedPositions, int(right.text.size()));
                if (!ranges.isEmpty())
                    pendingChange.charHighlights.insert(rightLine, ranges);
            }
            ++rightLine;
        }
    }
    flushRun();
    return model;
}

// Drops the character level highlights of a still changed line that cover
// whitespace only, and trims the whitespace off the ends of the remaining
// ones. Without it a line that was re-indented and changed would still have
// its re-indentation highlighted as a change.
static void trimWhitespaceHighlights(TextLineData &line)
{
    const int lineLength = int(line.text.size());
    QMap<int, int> result;
    for (auto it = line.changedPositions.cbegin(); it != line.changedPositions.cend(); ++it) {
        // a negative position continues the highlight from the previous line
        // or into the next one, see TextLineData
        int start = qMax(0, it.key());
        int end = it.value() < 0 ? lineLength : qMin(it.value(), lineLength);
        while (start < end && DiffUtils::isWhitespace(line.text.at(start)))
            ++start;
        while (end > start && DiffUtils::isWhitespace(line.text.at(end - 1)))
            --end;
        if (end > start)
            result.insert(start, end);
    }
    line.changedPositions = result;
}

// Removes the differences that are whitespace only, like "git diff -w": a row
// whose two sides are the same apart from whitespace becomes an equal row, so
// it produces no hunk, no ghost row and no highlight, and a row that really
// changed loses the character highlights of its whitespace. A line that was
// added or removed as a whole keeps its row and its highlights - only one side
// has a line there, so there is nothing to compare it to.
static void ignoreWhitespaceChanges(ChunkData &chunk)
{
    for (RowData &row : chunk.rows) {
        if (row.equal)
            continue;
        TextLineData &left = row.line[LeftSide];
        TextLineData &right = row.line[RightSide];
        if (left.textLineType != TextLineData::TextLine
            || right.textLineType != TextLineData::TextLine
            // leave the rows the differ paired without any textual difference
            // alone, e.g. the phantom rows of a trailing newline change
            || left.text == right.text) {
            continue;
        }
        if (DiffUtils::isWhitespaceOnlyChange(row)) {
            row.equal = true;
            left.changedPositions.clear();
            right.changedPositions.clear();
            continue;
        }
        trimWhitespaceHighlights(left);
        trimWhitespaceHighlights(right);
    }
}

static InlineDiffRenderModel createRenderModel(
    const QString &baselineText, const QString &editorText, bool ignoreWhitespace, Differ::DiffAlgorithm algorithm,
    const std::optional<QFuture<void>> &cancellation = {})
{
    if (baselineText == editorText) {
        InlineDiffRenderModel model;
        model.computed = true; // no differences, as opposed to no diff at all
        model.baselineEndsWithNewline = model.editorEndsWithNewline
            = editorText.endsWith('\n');
        return model;
    }

    const TextDiff textDiff = computeTextDiff(baselineText, editorText, algorithm, cancellation);
    ChunkData displayChunk = textDiff.chunk;
    if (ignoreWhitespace)
        ignoreWhitespaceChanges(displayChunk);
    InlineDiffRenderModel model = mapChunkToRenderModel(displayChunk,
                                                        textDiff.leftEndsWithNewline,
                                                        textDiff.rightEndsWithNewline);
    model.chunk = textDiff.chunk;
    return model;
}

InlineDiffRenderModel computeInlineDiffRenderModel(const QString &baselineText,
                                                   const QString &editorText,
                                                   bool ignoreWhitespace,
                                                   Differ::DiffAlgorithm algorithm)
{
    return createRenderModel(baselineText, editorText, ignoreWhitespace, algorithm);
}

static void computeRenderModel(QPromise<InlineDiffRenderModel> &promise,
                               const QString &baselineText, const QString &editorText,
                               bool ignoreWhitespace, Differ::DiffAlgorithm algorithm)
{
    const InlineDiffRenderModel model = createRenderModel(
        baselineText, editorText, ignoreWhitespace, algorithm, QFuture<void>(promise.future()));
    if (promise.isCanceled())
        return;
    promise.addResult(model);
}

namespace {

// Replaces the blocks firstLine..lastLine (1-based, inclusive) with the given
// lines, as a single undo step.
static void replaceLines(QTextDocument *doc, int firstLine, int lastLine,
                         const QStringList &lines)
{
    const QTextBlock first = doc->findBlockByNumber(firstLine - 1);
    const QTextBlock last = doc->findBlockByNumber(lastLine - 1);
    QTC_ASSERT(first.isValid() && last.isValid(), return);
    QString replacement = lines.join('\n');
    QTextCursor cursor(doc);
    cursor.beginEditBlock();
    cursor.setPosition(first.position());
    if (last.next().isValid()) {
        // include the trailing newline of the replaced lines. An empty list
        // removes the block; a single empty line ({""}, empty replacement but
        // not empty list) still needs its own trailing newline to remain a line
        cursor.setPosition(last.next().position(), QTextCursor::KeepAnchor);
        if (!lines.isEmpty())
            replacement += '\n';
    } else if (lines.isEmpty() && first.previous().isValid()) {
        // removing the last lines removes the preceding newline, too
        const QTextBlock previous = first.previous();
        cursor.setPosition(previous.position() + previous.length() - 1);
        cursor.setPosition(last.position() + qMax(0, last.length() - 1),
                           QTextCursor::KeepAnchor);
    } else {
        cursor.setPosition(last.position() + qMax(0, last.length() - 1),
                           QTextCursor::KeepAnchor);
    }
    cursor.insertText(replacement);
    cursor.endEditBlock();
}

// A slim vertical bracket next to the text, marking the lines that a hunk's
// stage/revert buttons apply to. The horizontal end markers are only drawn
// while the respective end of the range is visible.
class HunkRangeBar final : public QWidget
{
public:
    explicit HunkRangeBar(QWidget *parent)
        : QWidget(parent)
    {}

    void setEndMarkers(bool top, bool bottom)
    {
        if (m_topMarker == top && m_bottomMarker == bottom)
            return;
        m_topMarker = top;
        m_bottomMarker = bottom;
        update();
    }

private:
    void paintEvent(QPaintEvent *) override
    {
        constexpr int thickness = Utils::StyleHelper::SpacingTokens::PrimitiveXxs;
        QPainter painter(this);
        const QColor color = Utils::creatorColor(Utils::Theme::Token_Stroke_Muted);
        painter.fillRect(width() - thickness, 0, thickness, height(), color);
        if (m_topMarker)
            painter.fillRect(0, 0, width(), thickness, color);
        if (m_bottomMarker)
            painter.fillRect(0, height() - thickness, width(), thickness, color);
    }

    bool m_topMarker = true;
    bool m_bottomMarker = true;
};

// Floating stage/revert button rows in a reserved band directly left of the
// editable pane's viewport, one per hunk: that is next to the changes in the
// inline view, and in the middle between the panes in the side by side view.
class HunkControls final : public QObject
{
public:
    using HunkAction = std::function<void(const InlineDiffChunk &)>;

    explicit HunkControls(TextEditorWidget *widget)
        : QObject(widget)
        , m_widget(widget)
    {
        // updateRequest also fires on scrolling
        connect(m_widget, &PlainTextEdit::updateRequest, this, [this] { scheduleReposition(); });
        connect(m_widget->textDocument(), &TextDocument::fontSettingsChanged,
                this, [this] { rebuild(); });
        m_widget->viewport()->installEventFilter(this);
    }

    ~HunkControls() override
    {
        // Deliberately no clear() here: the destructor may run during the
        // teardown of the widget, whose internals are already destructed
        // then. The rows and the reserved margin die with the widget.
    }

    void setHunks(const QList<InlineDiffChunk> &hunks, const HunkAction &stage,
                  const HunkAction &revert)
    {
        m_hunks = hunks;
        m_stage = stage;
        m_revert = revert;
        rebuild();
    }

    void clear()
    {
        invalidate();
        if (m_widget)
            m_widget->setEditorTextMargin(kMarginId, Qt::LeftEdge, 0);
    }

    // Drops the rows but keeps the reserved band, e.g. while the hunks' line
    // numbers are stale during an edit. The next setHunks() rebuilds.
    void invalidate()
    {
        m_hunks.clear();
        m_stage = {};
        m_revert = {};
        clearRows();
    }

private:
    static constexpr char kMarginId[] = "DiffEditor.InlineDiff.HunkControls";

    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (m_widget && object == m_widget->viewport() && event->type() == QEvent::Resize)
            reposition();
        return QObject::eventFilter(object, event);
    }

    void clearRows()
    {
        for (const Row &row : std::as_const(m_rows)) {
            if (row.widget) {
                row.widget->hide();
                row.widget->deleteLater(); // an action button may be the caller
            }
            if (row.bar) {
                row.bar->hide();
                row.bar->deleteLater();
            }
        }
        m_rows.clear();
    }

    // (re-)creates the button rows for the current hunks, sized to the
    // current editor font: each button is one text line high, so the
    // controls follow font rescaling
    void rebuild()
    {
        clearRows();
        const int lineHeight = m_widget->fontMetrics().lineSpacing();
        int bandWidth = 0;
        for (const InlineDiffChunk &hunk : std::as_const(m_hunks)) {
            auto row = new QWidget(m_widget);
            auto layout = new QVBoxLayout(row);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(0);
            const auto addButton = [&](const QIcon &icon, const QString &toolTip,
                                       const HunkAction &action) {
                auto button = new Utils::QtcIconButton(row);
                button->setIcon(icon);
                button->setFixedSize(lineHeight, lineHeight);
                button->setToolTip(toolTip);
                connect(button, &QAbstractButton::clicked, this, [this, hunk, action] {
                    // the other rows' hunks are stale after this action until
                    // the diff is recomputed
                    clear();
                    action(hunk);
                });
                layout->addWidget(button);
            };
            if (m_stage)
                addButton(Utils::Icons::PLUS.icon(), Tr::tr("Stage Change"), m_stage);
            if (m_revert)
                addButton(Utils::Icons::RESET.icon(), Tr::tr("Revert Change"), m_revert);
            row->adjustSize();
            bandWidth = qMax(bandWidth, row->width() + kRangeBarGap + kRangeBarWidth);
            m_rows.append({row, new HunkRangeBar(m_widget), hunk});
        }
        m_widget->setEditorTextMargin(kMarginId, Qt::LeftEdge, bandWidth);
        reposition();
    }

    void reposition()
    {
        if (!m_widget)
            return;
        // the rows live in the reserved band between the extra area and the
        // viewport
        const QRect viewportGeometry = m_widget->viewport()->geometry();
        QTextDocument *doc = m_widget->document();
        for (const Row &row : std::as_const(m_rows)) {
            if (!row.widget)
                continue;
            const QTextBlock firstBlock = doc->findBlockByNumber(
                qMin(row.hunk.editorStartLine, doc->blockCount()) - 1);
            if (!firstBlock.isValid()) {
                row.widget->hide();
                continue;
            }
            // the hunk's visual extent, including ghost or spacer rows shown
            // above its first line
            int top = m_widget->cursorRect(QTextCursor(firstBlock)).top()
                      - m_widget->editorLayout()->mainLayoutOffset(firstBlock);
            int bottom = 0;
            if (row.hunk.editorLineCount > 0) {
                const QTextBlock lastBlock = doc->findBlockByNumber(
                    qMin(row.hunk.editorStartLine + row.hunk.editorLineCount - 1,
                         doc->blockCount()) - 1);
                // a cursor at the end of the block, so a word wrapped last line
                // extends the range to its final visual line
                QTextCursor endCursor(lastBlock.isValid() ? lastBlock : firstBlock);
                endCursor.movePosition(QTextCursor::EndOfBlock);
                bottom = m_widget->cursorRect(endCursor).bottom();
            } else {
                // pure removal: the ghost or spacer rows above the anchor line
                bottom = m_widget->cursorRect(QTextCursor(firstBlock)).top();
            }
            const int height = row.widget->height();
            const int visibleTop = qMax(top, 0);
            const int visibleBottom = qMin(bottom, viewportGeometry.height());
            const int centered = (top + bottom - height) / 2;
            int y = 0;
            if (height >= bottom - top) {
                // the row is taller than the hunk (e.g. a single changed
                // line): center it on the hunk, overhanging on both sides,
                // and just keep it inside the viewport
                y = qBound(0, centered, qMax(0, viewportGeometry.height() - height));
            } else {
                // centered on the hunk, but kept within its visible part
                y = qBound(visibleTop, centered, qMax(visibleTop, visibleBottom - height));
            }
            const bool visible = visibleBottom > visibleTop;
            row.widget->move(viewportGeometry.left() - kRangeBarWidth - kRangeBarGap
                                 - row.widget->width(),
                             viewportGeometry.top() + y);
            row.widget->setVisible(visible);
            if (row.bar) {
                // for hunks taller than the button column, mark the lines
                // the buttons apply to
                if (visible && bottom - top > height) {
                    row.bar->setGeometry(viewportGeometry.left() - kRangeBarWidth,
                                         viewportGeometry.top() + visibleTop,
                                         kRangeBarWidth, visibleBottom - visibleTop);
                    // no end markers on ends that are scrolled out
                    static_cast<HunkRangeBar *>(row.bar.data())
                        ->setEndMarkers(top >= 0, bottom <= viewportGeometry.height());
                    row.bar->setVisible(true);
                } else {
                    row.bar->setVisible(false);
                }
            }
        }
    }

    // updateRequest fires on every repaint, scroll, and incremental
    // rehighlight; coalesce the repositions into one per event loop pass so
    // editing does not spend O(edits x hunks x layout) in cursorRect().
    void scheduleReposition()
    {
        if (m_repositionScheduled)
            return;
        m_repositionScheduled = true;
        QMetaObject::invokeMethod(this, [this] {
            m_repositionScheduled = false;
            reposition();
        }, Qt::QueuedConnection);
    }

    class Row
    {
    public:
        QPointer<QWidget> widget;
        QPointer<QWidget> bar;
        InlineDiffChunk hunk;
    };

    // width of the range bracket including its horizontal end markers, and
    // the gap between the buttons and the bracket
    static constexpr int kRangeBarWidth = Utils::StyleHelper::SpacingTokens::PrimitiveS;
    static constexpr int kRangeBarGap = Utils::StyleHelper::SpacingTokens::PrimitiveXxs;

    QPointer<TextEditorWidget> m_widget;
    QList<Row> m_rows;
    QList<InlineDiffChunk> m_hunks;
    HunkAction m_stage;
    HunkAction m_revert;
    bool m_repositionScheduled = false;
};

// unchanged context lines kept visible on each side of a change; runs of
// unchanged lines longer than a placeholder replaces are collapsed. The same
// default as the classic diff view's "Context lines", whose setting the inline
// view shares.
constexpr int kDefaultContextLines = 3;
// do not collapse runs this short: a placeholder would not save any rows
constexpr int kMinCollapsedLines = 2;

// layout items reserving the placeholder rows in a view's own layout
const Utils::Id INLINE_DIFF_COLLAPSE_CATEGORY("DiffEditor.InlineDiff.Collapse");

// One side's changed regions as <1-based start line, line count>; a count of 0
// is a pure insertion/removal that sits above startLine on this side.
using ChangeIntervals = QList<QPair<int, int>>;

// The lines naming what each change is in, as found by findLines.
static QList<int> declarationLines(const ChangeIntervals &changes,
                                   const std::function<QList<int>(int)> &findLines)
{
    QList<int> lines;
    for (const QPair<int, int> &change : changes) {
        // a change that starts with a declaration, like an added function, is in
        // that one, not in the one above
        lines.append(findLines(change.second > 0 ? change.first : change.first - 1));
    }
    return lines;
}

// The 1-based line runs (inclusive) that can be collapsed on one side: the
// unchanged lines outside the context around any change, with the last line
// always kept visible so every run has a visible anchor line below it. The
// kept lines stay visible as well, so a change never loses the name of its
// function to a placeholder.
static QList<QPair<int, int>> collapsibleRuns(const ChangeIntervals &changes,
                                              const QTextDocument *document,
                                              int context,
                                              const QList<int> &keptLines)
{
    const int blockCount = document->blockCount();
    if (blockCount <= 0)
        return {};
    QList<bool> keep(blockCount + 2, false); // 1-based, guarded ends
    const auto keepRange = [&](int from, int to) {
        from = qMax(1, from - context);
        to = qMin(blockCount, to + context);
        for (int line = from; line <= to; ++line)
            keep[line] = true;
    };
    for (const QPair<int, int> &change : changes) {
        if (change.second > 0)
            keepRange(change.first, change.first + change.second - 1);
        else // a pure insertion/removal sits between startLine - 1 and startLine
            keepRange(change.first - 1, change.first);
    }
    for (const int declaration : keptLines) {
        if (declaration > 0 && declaration <= blockCount)
            keep[declaration] = true;
    }

    QList<QPair<int, int>> runs;
    int line = 1;
    while (line <= blockCount) {
        if (keep[line]) {
            ++line;
            continue;
        }
        const int first = line;
        while (line <= blockCount && !keep[line])
            ++line;
        int last = line - 1;
        if (last == blockCount) // keep the last line as the anchor below the run
            --last;
        if (last >= first && (last - first + 1) >= kMinCollapsedLines)
            runs.append({first, last});
    }
    return runs;
}

// the changed regions of one side of the diff, feeding collapsibleRuns
static ChangeIntervals editorChanges(const InlineDiffRenderModel &model)
{
    ChangeIntervals result;
    for (const InlineDiffChunk &hunk : model.hunks)
        result.append({hunk.editorStartLine, hunk.editorLineCount});
    return result;
}

// Maps an unchanged editor line to the corresponding baseline line. Outside the
// hunks the two sides differ only by a constant offset that steps by each
// passed hunk's (baseline - editor) line delta, so a run collapsed on the editor
// side maps to the exact baseline lines to collapse alongside it. Feeding the
// run's own (unchanged) lines keeps the two sides aligned even for pure
// insertions or deletions, where the sides have different numbers of runs.
static int editorLineToBaseline(const InlineDiffRenderModel &model, int editorLine)
{
    int baselineLine = editorLine;
    for (const InlineDiffChunk &hunk : model.hunks) {
        const int editorAnchor = hunk.editorStartLine + qMax(hunk.editorLineCount, 0);
        if (editorAnchor > editorLine) // hunk is not entirely above the line
            break;
        const int baselineAnchor = hunk.baselineStartLine + int(hunk.baselineLines.size());
        baselineLine = editorLine + (baselineAnchor - editorAnchor);
    }
    return baselineLine;
}

// The inverse of editorLineToBaseline(), for the lines a fold in the baseline
// view hides.
static int baselineLineToEditor(const InlineDiffRenderModel &model, int baselineLine)
{
    int editorLine = baselineLine;
    for (const InlineDiffChunk &hunk : model.hunks) {
        const int baselineAnchor = hunk.baselineStartLine + int(hunk.baselineLines.size());
        if (baselineAnchor > baselineLine) // hunk is not entirely above the line
            break;
        const int editorAnchor = hunk.editorStartLine + qMax(hunk.editorLineCount, 0);
        editorLine = baselineLine + (editorAnchor - baselineAnchor);
    }
    return editorLine;
}

// The editor line to go to for a baseline line. Outside the hunks the two sides
// pair up line by line, which is what baselineLineToEditor() gives. A line
// inside a hunk has no counterpart - the editor side replaced or dropped it -
// so the first editor line of its change stands in, which for a pure removal is
// the line it is shown above.
static int baselineLineToEditorPosition(const InlineDiffRenderModel &model, int baselineLine)
{
    for (const InlineDiffChunk &hunk : model.hunks) {
        if (hunk.baselineStartLine > baselineLine)
            break;
        if (baselineLine < hunk.baselineStartLine + int(hunk.baselineLines.size()))
            return hunk.editorStartLine;
    }
    return baselineLineToEditor(model, baselineLine);
}

} // anonymous namespace

int inlineDiffDeclarationLine(const QTextDocument *document, int lastLine)
{
    QTC_ASSERT(document, return 0);
    for (int line = qMin(lastLine, document->blockCount()); line >= 1; --line) {
        const QString text = document->findBlockByNumber(line - 1).text();
        if (text.isEmpty())
            continue;
        // git's default hunk header pattern: a declaration starts in column 0
        // with a letter, an underscore or a dollar sign, which skips comments,
        // preprocessor lines, closing braces and anything indented
        const QChar first = text.at(0);
        if (first.isLetter() || first == '_' || first == '$')
            return line;
    }
    return 0;
}

QList<int> inlineDiffEnclosingFoldLines(const QTextDocument *document, int line)
{
    QTC_ASSERT(document, return {});
    QTextBlock block = document->findBlockByNumber(qMin(line, document->blockCount()) - 1);
    if (!block.isValid())
        return {};
    QList<int> lines;
    if (TextBlockUserData::canFold(block))
        lines.append(block.blockNumber() + 1);
    // a fold starting at a line above contains every following line that is
    // nested deeper than that line
    int minIndent = TextBlockUserData::foldingIndent(block);
    for (block = block.previous(); block.isValid() && minIndent > 0; block = block.previous()) {
        if (const int indent = TextBlockUserData::foldingIndent(block); indent < minIndent) {
            lines.append(block.blockNumber() + 1);
            minIndent = indent;
        }
    }
    return lines;
}

namespace {

// A clickable, full width placeholder row shown in place of a collapsed run of
// unchanged lines. Clicking it reveals the hidden lines.
class CollapsedRow final : public QWidget
{
public:
    CollapsedRow(QWidget *parent, int hiddenCount, const std::function<void()> &onClick)
        : QWidget(parent)
        , m_hiddenCount(hiddenCount)
        , m_onClick(onClick)
    {
        setObjectName("InlineDiffCollapsedRow"); // found by the autotest
        setCursor(Qt::PointingHandCursor);
        setToolTip(Tr::tr("Shows the hidden unchanged lines."));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Utils::creatorColor(m_hovered ? Utils::Theme::Token_Background_Subtle
                                                               : Utils::Theme::Token_Background_Muted));
        painter.setPen(Utils::creatorColor(Utils::Theme::Token_Text_Muted));
        painter.setFont(Utils::StyleHelper::uiFont(Utils::StyleHelper::UiElementCaption));
        const int padding = Utils::StyleHelper::SpacingTokens::PaddingHM;
        const QString countText = Tr::tr("Show %n hidden lines", nullptr, m_hiddenCount);
        painter.drawText(rect().adjusted(padding, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
                         countText);
    }

    void enterEvent(QEnterEvent *) override { m_hovered = true; update(); }
    void leaveEvent(QEvent *) override { m_hovered = false; update(); }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && m_onClick)
            m_onClick();
    }

private:
    const int m_hiddenCount;
    const std::function<void()> m_onClick;
    bool m_hovered = false;
};

// Collapses runs of unchanged lines in the inline diff editor, hiding them in
// each view's own layout only - the shared document and any regular editors
// keep showing the full file - and floats a clickable placeholder row over
// each collapsed run that reveals it again. In the side by side view both
// sides are collapsed at their corresponding lines so the aligner keeps the
// two views lined up row by row.
class CollapseController final : public QObject
{
public:
    explicit CollapseController(TextEditorWidget *editor)
        : QObject(editor)
        , m_editor(editor)
    {
        connectView(m_editor);
        connectHighlighter();
        connect(m_editor->textDocument(), &TextDocument::syntaxHighlighterChanged,
                this, &CollapseController::connectHighlighter);
        m_lastBlockCount = m_editor->document()->blockCount();
        // Like the decorator, drop the hidden state on edits that recycle the
        // anchor blocks' fragment indexes, and wait for the next refresh().
        // Only the anchors are checked: a same-block-count rewrite can recycle
        // a hidden block's fragment index past this heuristic, leaving stale
        // hidden lines until the diff update calls refresh() - a deliberately
        // accepted, self-healing window.
        connect(m_editor->document(), &QTextDocument::contentsChange, this,
                [this](int, int charsRemoved, int) {
            if (!m_editor)
                return;
            const int blockCount = m_editor->document()->blockCount();
            if (charsRemoved > 0 && (blockCount < m_lastBlockCount || anchorsRecycled()))
                clearState();
            m_lastBlockCount = blockCount;
        });
    }

    ~CollapseController() override
    {
        // Deliberately no cleanup: the destructor may run during the teardown
        // of the widget, whose layout is already gone. The rows and the hidden
        // state die with the widget.
    }

    // A new diff result or view mode: recompute the collapsed runs. baseline is
    // the read only view to collapse alongside the editor in the side by side
    // view, or nullptr in the inline view.
    void update(const InlineDiffRenderModel &model, TextEditorWidget *baseline)
    {
        m_model = model;
        if (baseline && baseline != m_baseline) {
            m_baseline = baseline;
            connectView(baseline);
        }
        m_baselineActive = baseline != nullptr;
        refresh();
    }

    // the toolbar toggle
    void setEnabled(bool enabled)
    {
        if (m_enabled == enabled)
            return;
        m_enabled = enabled;
        refresh();
    }

    // the toolbar spin box: unchanged lines kept visible around each change
    void setContextLines(int lines)
    {
        lines = qMax(0, lines);
        if (m_contextLines == lines)
            return;
        m_contextLines = lines;
        refresh();
    }

    // Expands the collapsed run that hides the block in the view, like a click
    // on its placeholder. Returns whether there was one.
    bool reveal(TextEditorWidget *view, const QTextBlock &block)
    {
        TextEditorLayout *layout = view ? view->editorLayout() : nullptr;
        if (!layout || !block.isValid() || layout->isBlockVisibleInEditor(block))
            return false;
        const int blockNumber = block.blockNumber();
        for (const Unit &unit : std::as_const(m_units)) {
            const Placeholder &placeholder = unit.editor.view == view ? unit.editor
                                                                      : unit.baseline;
            if (placeholder.view != view)
                continue;
            const QTextBlock anchor = placeholder.anchor.block();
            const int anchorNumber = anchor.isValid() ? anchor.blockNumber()
                                                      : view->document()->blockCount();
            if (blockNumber >= anchorNumber - placeholder.hiddenCount
                && blockNumber < anchorNumber) {
                expandUnit(unit.id);
                return true;
            }
        }
        return false;
    }

    // recompute and apply the collapsed runs for the current model and state
    void refresh()
    {
        clearState();
        if (m_editor && m_enabled)
            collapse();
        mirrorFoldedRows();
        relayout();
    }

private:
    // one collapsed run's placeholder within a single view
    class Placeholder
    {
    public:
        QPointer<TextEditorWidget> view;
        int hiddenCount = 0;
        QTextCursor anchor;    // the visible line the placeholder is shown above
        int anchorFragment = -1;
        QPointer<QWidget> row;
    };

    // a collapsed run, paired across both views so revealing it expands both
    class Unit
    {
    public:
        int id = 0;
        Placeholder editor;
        Placeholder baseline; // its view is null in the inline view
    };

    void connectView(TextEditorWidget *view)
    {
        // updateRequest also fires on scrolling
        connect(view, &PlainTextEdit::updateRequest, this, [this] { scheduleReposition(); });
        connect(view->textDocument(), &TextDocument::fontSettingsChanged,
                this, [this] { refresh(); });
        // folding hides lines on one side only, see mirrorFoldedRows()
        if (auto layout = qobject_cast<TextDocumentLayout *>(view->document()->documentLayout())) {
            connect(layout, &TextDocumentLayout::foldChanged,
                    this, [this] { scheduleRefresh(); });
        }
        view->viewport()->installEventFilter(this);
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Resize
            && ((m_editor && object == m_editor->viewport())
                || (m_baseline && object == m_baseline->viewport()))) {
            reposition();
        }
        return QObject::eventFilter(object, event);
    }

    bool anchorsRecycled() const
    {
        for (const Unit &unit : m_units) {
            if (unit.editor.anchor.block().fragmentIndex() != unit.editor.anchorFragment)
                return true;
            if (unit.baseline.view
                && unit.baseline.anchor.block().fragmentIndex() != unit.baseline.anchorFragment) {
                return true;
            }
        }
        return false;
    }

    void collapse()
    {
        // without a diff there is nothing to collapse against, e.g. before the
        // first result arrives or for a document too large to diff live. With
        // a computed diff and no hunks at all, everything is unchanged and
        // collapses into a single placeholder above the anchor line.
        if (!m_model.computed)
            return;
        const ChangeIntervals changes = editorChanges(m_model);
        m_keptLines = declarationLines(changes, declarationLineFunction());
        m_collapsedRevision = m_editor->document()->revision();
        const QList<QPair<int, int>> editorRuns
            = collapsibleRuns(changes, m_editor->document(), m_contextLines, m_keptLines);

        const bool collapseBaseline = m_baselineActive && m_baseline;
        const int baselineBlockCount = collapseBaseline ? m_baseline->document()->blockCount() : 0;

        for (const QPair<int, int> &run : editorRuns) {
            Unit unit;
            unit.id = ++m_nextUnitId;
            if (collapseBaseline) {
                // a collapsible run is unchanged text, so it maps line for line
                // to the baseline; collapse those same lines there to keep the
                // two sides aligned regardless of how the sides' run counts differ
                const int first = editorLineToBaseline(m_model, run.first);
                const int last = editorLineToBaseline(m_model, run.second);
                // the placeholder anchors on the line after the run, so the run
                // must end before the baseline's last line
                if (first < 1 || last < first || last >= baselineBlockCount)
                    continue; // out of range: leave this run expanded on both sides
                unit.baseline = makePlaceholder(m_baseline, {first, last}, unit.id);
                // collapsing only the editor side would break the row alignment
                if (!unit.baseline.view)
                    continue; // failed before hiding anything: leave both sides expanded
            }
            unit.editor = makePlaceholder(m_editor, run, unit.id);
            m_units.append(unit);
        }
        reposition();
    }

    // How to find the lines naming what a change is in, which are kept visible
    // with the change. The highlighter's folds give the sections, blocks or
    // objects around it for any language it knows, from the innermost one out
    // to the function, class or top level heading. For C and C++ git's rule is
    // better: the C++ highlighter starts the fold of a function on the last line
    // of its signature, git's rule finds the line with its name. Git's rule also
    // stands in where no fold encloses the change, as in languages whose
    // definitions fold little or nothing, or before the highlighter is through.
    // The folds it finds are used once it is through, see connectHighlighter().
    std::function<QList<int>(int)> declarationLineFunction() const
    {
        const QTextDocument *document = m_editor->document();
        const Utils::MimeType mimeType = Utils::mimeTypeForName(
            m_editor->textDocument()->mimeType());
        using namespace Utils::Constants;
        for (const char *cFamily : {C_SOURCE_MIMETYPE, C_HEADER_MIMETYPE, CPP_SOURCE_MIMETYPE,
                                    CPP_HEADER_MIMETYPE, OBJECTIVE_C_SOURCE_MIMETYPE,
                                    OBJECTIVE_CPP_SOURCE_MIMETYPE, CUDA_SOURCE_MIMETYPE}) {
            if (mimeType.inherits(QLatin1String(cFamily))) {
                return [document](int line) {
                    return QList<int>{inlineDiffDeclarationLine(document, line)};
                };
            }
        }
        return [document](int line) {
            if (const QList<int> folds = inlineDiffEnclosingFoldLines(document, line);
                !folds.isEmpty()) {
                return folds;
            }
            return QList<int>{inlineDiffDeclarationLine(document, line)};
        };
    }

    // The folds come with the highlighting, which may be through only after the
    // collapse, or start over with another highlighter. Collapse again if that
    // changes the lines to keep, but not on every pass, which would hide the
    // runs the user revealed. After an edit the diff update collapses again.
    void connectHighlighter()
    {
        disconnect(m_highlighterConnection);
        SyntaxHighlighter *highlighter = m_editor ? m_editor->textDocument()->syntaxHighlighter()
                                                  : nullptr;
        if (!highlighter)
            return;
        m_highlighterConnection = connect(highlighter, &SyntaxHighlighter::finished, this, [this] {
            if (!m_editor || m_units.isEmpty()
                || m_editor->document()->revision() != m_collapsedRevision) {
                return;
            }
            if (declarationLines(editorChanges(m_model), declarationLineFunction())
                != m_keptLines) {
                scheduleRefresh();
            }
        });
    }

    // Code folding is a document level flag, so the editor side of the side by
    // side view inherits the folds of the file's regular editors while the
    // baseline document has its own. A folded line takes no space on its side,
    // which would shift the two views against each other, so hide the rows the
    // other side pairs with it there as well - in that view's layout only,
    // like the collapsed runs.
    void mirrorFoldedRows()
    {
        if (!m_baselineActive || !m_editor || !m_baseline || !m_model.computed)
            return;
        hideFoldedCounterparts(m_editor, m_baseline,
                               [this](int line) { return editorLineToBaseline(m_model, line); });
        hideFoldedCounterparts(m_baseline, m_editor,
                               [this](int line) { return baselineLineToEditor(m_model, line); });
    }

    // Hides the rows of 'target' that belong to a folded region of 'source'.
    // mapLine maps a source line to the target line it pairs with, so mapping
    // the line below the folded region gives the end of the target range and
    // takes the lines only the target has (e.g. removed ones) along with it.
    static void hideFoldedCounterparts(TextEditorWidget *source, TextEditorWidget *target,
                                       const std::function<int(int)> &mapLine)
    {
        TextEditorLayout *targetLayout = target->editorLayout();
        QTC_ASSERT(targetLayout, return);
        QTextDocument *sourceDoc = source->document();
        QTextDocument *targetDoc = target->document();
        QTextBlock block = sourceDoc->firstBlock();
        while (block.isValid()) {
            if (block.isVisible()) {
                block = block.next();
                continue;
            }
            const int firstSourceLine = block.blockNumber() + 1;
            while (block.isValid() && !block.isVisible())
                block = block.next();
            const int lineBelow = block.isValid() ? block.blockNumber() + 1
                                                  : sourceDoc->blockCount() + 1;
            const int first = qMax(1, mapLine(firstSourceLine));
            const int last = qMin(mapLine(lineBelow) - 1, targetDoc->blockCount());
            for (int line = first; line <= last; ++line) {
                const QTextBlock targetBlock = targetDoc->findBlockByNumber(line - 1);
                if (targetBlock.isValid())
                    targetLayout->setBlockVisibleInEditor(targetBlock, false);
            }
        }
    }

    Placeholder makePlaceholder(TextEditorWidget *view, const QPair<int, int> &range, int unitId)
    {
        Placeholder placeholder;
        TextEditorLayout *layout = view->editorLayout();
        QTC_ASSERT(layout, return placeholder);
        QTextDocument *doc = view->document();
        const QTextBlock anchor = doc->findBlockByNumber(range.second); // range.second + 1, 0-based
        QTC_ASSERT(anchor.isValid(), return placeholder);
        for (int line = range.first; line <= range.second; ++line) {
            const QTextBlock block = doc->findBlockByNumber(line - 1);
            if (block.isValid())
                layout->setBlockVisibleInEditor(block, false);
        }
        auto item = std::make_unique<Utils::EmptyLayoutItem>(layout->lineSpacing(),
                                                            INLINE_DIFF_COLLAPSE_CATEGORY);
        item->setBackground(
            view->textDocument()->fontSettings().toTextCharFormat(C_LINE_NUMBER).background());
        layout->ensureBlockLayout(anchor);
        layout->prependLayoutItem(anchor, std::move(item));

        placeholder.view = view;
        placeholder.hiddenCount = range.second - range.first + 1;
        placeholder.anchor = QTextCursor(anchor);
        placeholder.anchorFragment = anchor.fragmentIndex();
        placeholder.row = new CollapsedRow(view->viewport(), placeholder.hiddenCount,
                                           [this, unitId] { expandUnit(unitId); });
        return placeholder;
    }

    void expandUnit(int unitId)
    {
        for (int i = 0; i < m_units.size(); ++i) {
            if (m_units.at(i).id != unitId)
                continue;
            expandPlaceholder(m_units.at(i).editor);
            expandPlaceholder(m_units.at(i).baseline);
            m_units.removeAt(i);
            break;
        }
        relayout();
    }

    static void expandPlaceholder(const Placeholder &placeholder)
    {
        TextEditorWidget *view = placeholder.view;
        if (!view)
            return;
        TextEditorLayout *layout = view->editorLayout();
        QTC_ASSERT(layout, return);
        QTextDocument *doc = view->document();
        const QTextBlock anchor = placeholder.anchor.block();
        // the hidden lines are the block above the anchor and its predecessors,
        // as many as were hidden
        const int anchorNumber = anchor.isValid() ? anchor.blockNumber() : doc->blockCount();
        for (int i = 1; i <= placeholder.hiddenCount; ++i) {
            const QTextBlock block = doc->findBlockByNumber(anchorNumber - i);
            if (block.isValid())
                layout->setBlockVisibleInEditor(block, true);
        }
        if (anchor.isValid())
            layout->removeLayoutItems(anchor, INLINE_DIFF_COLLAPSE_CATEGORY);
        if (placeholder.row) {
            placeholder.row->hide();
            placeholder.row->deleteLater(); // the placeholder may be the caller
        }
    }

    void clearState()
    {
        for (const Unit &unit : std::as_const(m_units)) {
            if (unit.editor.row) {
                unit.editor.row->hide();
                unit.editor.row->deleteLater();
            }
            if (unit.baseline.row) {
                unit.baseline.row->hide();
                unit.baseline.row->deleteLater();
            }
        }
        m_units.clear();
        for (TextEditorWidget *view : {m_editor.data(), m_baseline.data()}) {
            if (!view)
                continue;
            if (TextEditorLayout *layout = view->editorLayout()) {
                layout->clearEditorHiddenBlocks();
                layout->removeAllLayoutItems(INLINE_DIFF_COLLAPSE_CATEGORY);
            }
        }
    }

    void relayout()
    {
        for (TextEditorWidget *view : {m_editor.data(), m_baseline.data()}) {
            if (!view)
                continue;
            if (TextEditorLayout *layout = view->editorLayout()) {
                layout->emitDocumentSizeChanged();
                layout->requestUpdate();
            }
        }
    }

    // unfolding a nested region changes several folds in a row; coalesce the
    // refreshes into one per event loop pass
    void scheduleRefresh()
    {
        if (m_refreshScheduled)
            return;
        m_refreshScheduled = true;
        QMetaObject::invokeMethod(this, [this] {
            m_refreshScheduled = false;
            refresh();
        }, Qt::QueuedConnection);
    }

    // updateRequest fires on every repaint, scroll, and incremental
    // rehighlight; coalesce the repositions into one per event loop pass.
    void scheduleReposition()
    {
        if (m_repositionScheduled)
            return;
        m_repositionScheduled = true;
        QMetaObject::invokeMethod(this, [this] {
            m_repositionScheduled = false;
            reposition();
        }, Qt::QueuedConnection);
    }

    void reposition()
    {
        for (const Unit &unit : std::as_const(m_units)) {
            repositionPlaceholder(unit.editor);
            repositionPlaceholder(unit.baseline);
        }
    }

    static void repositionPlaceholder(const Placeholder &placeholder)
    {
        TextEditorWidget *view = placeholder.view;
        if (!view || !placeholder.row)
            return;
        TextEditorLayout *layout = view->editorLayout();
        if (!layout)
            return;
        const QTextBlock anchor = placeholder.anchor.block();
        if (!anchor.isValid() || !anchor.isVisible()) {
            placeholder.row->hide();
            return;
        }
        // the placeholder is the topmost item prepended above the anchor
        const int top = view->cursorRect(QTextCursor(anchor)).top()
                        - layout->mainLayoutOffset(anchor);
        const int height = layout->lineSpacing();
        if (top + height < 0 || top > view->viewport()->height()) {
            placeholder.row->hide();
            return;
        }
        const int margin = int(view->document()->documentMargin());
        placeholder.row->setGeometry(margin, top,
                                     qMax(0, view->viewport()->width() - 2 * margin), height);
        placeholder.row->show();
    }

    QPointer<TextEditorWidget> m_editor;
    QPointer<TextEditorWidget> m_baseline;
    QList<Unit> m_units;
    InlineDiffRenderModel m_model;
    bool m_enabled = true;
    bool m_baselineActive = false; // side by side view: collapse the baseline too
    int m_contextLines = kDefaultContextLines;
    int m_lastBlockCount = 0;
    int m_nextUnitId = 0;
    bool m_repositionScheduled = false;
    bool m_refreshScheduled = false;
    QList<int> m_keptLines; // the declaration lines of the last collapse
    int m_collapsedRevision = -1; // the document revision of the last collapse
    QMetaObject::Connection m_highlighterConnection;
};

// A thin document for the inline diff editor: it carries the diff title and
// forwards the modified state and saving to the source document, whose text
// buffer the inline diff editor shares.
class InlineDiffDocument final : public Core::IDocument
{
public:
    InlineDiffDocument(const TextDocumentPtr &source, const QString &title)
        : m_source(source)
    {
        setId("DiffEditor.InlineDiffDocument");
        setTemporary(true);
        setTitle(title);
        setMimeType(source->mimeType());
        connect(source.data(), &IDocument::changed, this, &IDocument::changed);
    }

    // the name in the document list says that this is a diff, not the file
    void setTitle(const QString &title)
    {
        m_title = title;
        setPreferredDisplayName(Tr::tr("Diff %1").arg(title));
    }
    QString title() const { return m_title; }

    bool isModified() const override { return m_source->isModified(); }
    bool isSaveAsAllowed() const override { return false; }
    // saving delegates to the source document, no "Save As" needed even
    // though this document has no file path of its own
    bool isSaveAsNeeded() const override { return false; }
    ReloadBehavior reloadBehavior(ChangeTrigger, ChangeType) const override
    {
        return BehaviorSilent;
    }
    Utils::Result<> reload(ReloadFlag, ChangeType) override { return Utils::ResultOk; }

protected:
    Utils::Result<> saveImpl(const Utils::FilePath &filePath, SaveOption option) override
    {
        // DocumentManager::saveDocument makes the file watcher expect the
        // resulting change to the source document's file
        if (DocumentManager::saveDocument(m_source.data(),
                                          filePath.isEmpty() ? m_source->filePath() : filePath,
                                          option)) {
            return Utils::ResultOk;
        }
        return Utils::ResultError(
            Tr::tr("Failed to save \"%1\".").arg(m_source->displayName()));
    }

private:
    const TextDocumentPtr m_source;
    QString m_title;
};

// live diffing on every edit does not scale to arbitrarily large documents
constexpr qsizetype maxInlineDiffTextSize = 8 * 1000 * 1000;

// layout items the side by side aligner installs on both views
const Utils::Id INLINE_DIFF_ALIGN_CATEGORY("DiffEditor.InlineDiff.Align");

// An empty layout item whose height is computed on demand. Used to pad rows so
// that the baseline and the editor view keep the same pixel height per row even
// when lines word wrap differently on the two sides.
class DynamicSpacerItem final : public Utils::LayoutItem
{
public:
    DynamicSpacerItem(std::function<qreal()> heightFn, const Utils::Id &category,
                      const QBrush &background = {})
        : Utils::LayoutItem(category)
        , m_heightFn(std::move(heightFn))
        , m_background(background)
    {}

    qreal height() override { return m_heightFn ? qMax(0.0, m_heightFn()) : 0.0; }

    void paintBackground(QPainter *p, const QPointF &pos, const QRectF &clip) override
    {
        const qreal h = height();
        if (m_background.style() == Qt::NoBrush || h <= 0)
            return;
        QRectF rect(pos, QSizeF(0, h));
        rect.setRight(clip.right());
        p->fillRect(rect, m_background);
    }

private:
    std::function<qreal()> m_heightFn;
    QBrush m_background;
};

// A block of one of the two views, kept by a pad so that measuring it does not
// have to look it up again. A QTextBlock names a node in the document's block
// map, and an edit frees that node - setPlainText() reallocates the map to its
// initial size, so the index can even end up past its end. An unchanged
// revision is what proves the node is still the block it was; once the document
// has changed the pad resolves the line number again, as it did before, until
// the next diff installs fresh pads.
class CapturedBlock
{
public:
    CapturedBlock(const QTextDocument *document, int line)
        : m_block(document->findBlockByNumber(line - 1))
        , m_line(line)
        , m_revision(document->revision())
    {}

    QTextBlock resolve(const QTextDocument *document) const
    {
        if (document->revision() == m_revision)
            return m_block;
        return document->findBlockByNumber(m_line - 1);
    }

private:
    QTextBlock m_block;
    int m_line = 0;
    int m_revision = -1;
};

// The wrapped pixel height of a block's own text, excluding any additional
// layout items (so measuring one view's rows from the other view's spacers
// does not recurse). Blocks that are not laid out yet report a one line
// estimate, matching how the editor sizes not-yet-laid-out blocks.
static qreal naturalBlockHeight(const QPointer<TextEditorWidget> &widget,
                                const CapturedBlock &captured)
{
    if (!widget)
        return 0.0;
    const QTextBlock block = captured.resolve(widget->document());
    if (!block.isValid() || !block.isVisible())
        return 0.0;
    TextEditorLayout *layout = widget->editorLayout();
    if (!layout)
        return 0.0;
    // a line collapsed by the inline diff has no height on its side, so the
    // aligner must not pad the other side for it
    if (!layout->isBlockVisibleInEditor(block))
        return 0.0;
    if (!layout->blockLayoutValid(block.fragmentIndex()))
        return layout->lineSpacing();
    const QTextLayout *tl = layout->existingBlockLayout(block);
    if (!tl || tl->lineCount() == 0)
        return layout->lineSpacing();
    return tl->boundingRect().height();
}

// Keeps the read only baseline view and the editor view of the side by side
// inline diff aligned row by row. Corresponding rows are padded to the taller
// of the two so that both sides have the same pixel height, which lets the
// mirrored pixel based scroll bars line the two views up regardless of word
// wrapping or differing column widths. The pads measure the other side on
// demand, so they follow resizes, splitter drags and font changes without
// recomputation.
class SideBySideAligner final : public QObject
{
public:
    SideBySideAligner(TextEditorWidget *baseline, TextEditorWidget *editor, QObject *parent)
        : QObject(parent)
        , m_baseline(baseline)
        , m_editor(editor)
    {
        const auto watch = [this](TextEditorWidget *changed, TextEditorWidget *other) {
            if (TextEditorLayout *l = changed->editorLayout()) {
                const QPointer<TextEditorWidget> otherPtr(other);
                connect(l, &PlainTextDocumentLayout::documentSizeChanged, this,
                        [this, otherPtr] { invalidate(otherPtr); });
            }
        };
        watch(m_baseline, m_editor);
        watch(m_editor, m_baseline);
    }

    // Deliberately do not clear the layout items here: the aligner is destroyed
    // together with the views during editor teardown, when their layouts are
    // already gone. The items are owned by the layouts and die with them; a
    // recreated aligner clears any leftovers on its next install().
    ~SideBySideAligner() override = default;

    void update(const QList<InlineDiffChunk> &hunks)
    {
        m_matches.clear();
        m_baselineInsertions.clear();
        m_editorInsertions.clear();
        if (!m_baseline || !m_editor)
            return;

        QList<InlineDiffChunk> sorted = hunks;
        // Ties are real: a pure deletion contributes no editor lines, so two
        // hunks can share an editor start line. Ordering by both keeps the walk
        // below from pairing the baseline sides in an arbitrary order.
        Utils::sort(sorted, [](const InlineDiffChunk &a, const InlineDiffChunk &b) {
            return std::tie(a.editorStartLine, a.baselineStartLine)
                   < std::tie(b.editorStartLine, b.baselineStartLine);
        });

        const int baselineLines = m_baseline->document()->blockCount();
        const int editorLines = m_editor->document()->blockCount();
        int bLine = 1;
        int eLine = 1;
        for (const InlineDiffChunk &hunk : std::as_const(sorted)) {
            // 1:1 equal region up to the hunk. The two sides of that region are
            // the same length by construction; if they ever are not, the loop
            // below stops early and the rest of the region silently loses its
            // pads, which shows up as the two views drifting apart.
            QTC_CHECK(hunk.editorStartLine - eLine == hunk.baselineStartLine - bLine);
            while (eLine < hunk.editorStartLine && bLine < hunk.baselineStartLine) {
                m_matches.append({bLine, eLine});
                ++bLine;
                ++eLine;
            }
            bLine = hunk.baselineStartLine;
            eLine = hunk.editorStartLine;

            const int baseCount = int(hunk.baselineLines.size());
            const int editCount = hunk.editorLineCount;
            const int paired = qMin(baseCount, editCount);
            for (int k = 0; k < paired; ++k)
                m_matches.append({hunk.baselineStartLine + k, hunk.editorStartLine + k});
            if (editCount > baseCount) {
                const int anchor = hunk.baselineStartLine + baseCount;
                for (int k = paired; k < editCount; ++k)
                    m_baselineInsertions.append({anchor, hunk.editorStartLine + k});
            } else if (baseCount > editCount) {
                const int anchor = hunk.editorStartLine + editCount;
                for (int k = paired; k < baseCount; ++k)
                    m_editorInsertions.append({anchor, hunk.baselineStartLine + k});
            }
            bLine = hunk.baselineStartLine + baseCount;
            eLine = hunk.editorStartLine + editCount;
        }
        // trailing 1:1 equal region
        while (eLine <= editorLines && bLine <= baselineLines) {
            m_matches.append({bLine, eLine});
            ++bLine;
            ++eLine;
        }
        install();
    }

    void clear()
    {
        m_matches.clear();
        m_baselineInsertions.clear();
        m_editorInsertions.clear();
        clearItems(m_baseline);
        clearItems(m_editor);
        refresh(m_baseline);
        refresh(m_editor);
    }

private:
    void install()
    {
        clearItems(m_baseline);
        clearItems(m_editor);
        if (!m_baseline || !m_editor || !m_baseline->editorLayout() || !m_editor->editorLayout())
            return;

        const QBrush spacerBackground = m_editor->textDocument()->fontSettings()
                                            .toTextCharFormat(C_LINE_NUMBER).background();

        for (const QPair<int, int> &m : std::as_const(m_matches)) {
            addMatchPad(m_baseline, m.first, m_editor, m.second);
            addMatchPad(m_editor, m.second, m_baseline, m.first);
        }
        for (const QPair<int, int> &s : std::as_const(m_baselineInsertions))
            addInsertion(m_baseline, s.first, m_editor, s.second, spacerBackground);
        for (const QPair<int, int> &s : std::as_const(m_editorInsertions))
            addInsertion(m_editor, s.first, m_baseline, s.second, spacerBackground);

        refresh(m_baseline);
        refresh(m_editor);
    }

    // pad the row of 'ownLine' so it matches the taller of the two paired rows
    void addMatchPad(TextEditorWidget *own, int ownLine, TextEditorWidget *other, int otherLine)
    {
        const QTextBlock block = own->document()->findBlockByNumber(ownLine - 1);
        if (!block.isValid())
            return;
        const CapturedBlock ownBlock(own->document(), ownLine);
        const CapturedBlock otherBlock(other->document(), otherLine);
        const QPointer<TextEditorWidget> ownPtr(own);
        const QPointer<TextEditorWidget> otherPtr(other);
        auto heightFn = [ownPtr, ownBlock, otherPtr, otherBlock] {
            return naturalBlockHeight(otherPtr, otherBlock) - naturalBlockHeight(ownPtr, ownBlock);
        };
        own->editorLayout()->appendLayoutItem(
            block, std::make_unique<DynamicSpacerItem>(heightFn, INLINE_DIFF_ALIGN_CATEGORY));
    }

    // reserve a spacer standing in for a line the other side has but this one
    // does not, as tall as that line wraps on the other side
    void addInsertion(TextEditorWidget *own, int anchorLine, TextEditorWidget *other,
                      int otherLine, const QBrush &background)
    {
        QTextDocument *doc = own->document();
        const bool afterLast = anchorLine > doc->blockCount();
        const QTextBlock block = afterLast ? doc->lastBlock()
                                           : doc->findBlockByNumber(anchorLine - 1);
        if (!block.isValid())
            return;
        const CapturedBlock otherBlock(other->document(), otherLine);
        const QPointer<TextEditorWidget> otherPtr(other);
        auto heightFn = [otherPtr, otherBlock] { return naturalBlockHeight(otherPtr, otherBlock); };
        auto item = std::make_unique<DynamicSpacerItem>(heightFn, INLINE_DIFF_ALIGN_CATEGORY,
                                                        background);
        if (afterLast)
            own->editorLayout()->appendLayoutItem(block, std::move(item));
        else
            own->editorLayout()->prependLayoutItem(block, std::move(item));
    }

    static void clearItems(TextEditorWidget *widget)
    {
        if (widget) {
            if (TextEditorLayout *l = widget->editorLayout())
                l->removeAllLayoutItems(INLINE_DIFF_ALIGN_CATEGORY);
        }
    }

    void refresh(TextEditorWidget *widget)
    {
        if (!widget)
            return;
        if (TextEditorLayout *l = widget->editorLayout()) {
            l->emitDocumentSizeChanged();
            l->requestUpdate();
        }
    }

    // one side's rows just changed height (resize, font change, edit); the
    // other side's pads measure it, so drop its cached offsets and repaint
    void invalidate(const QPointer<TextEditorWidget> &widget)
    {
        if (m_syncing || !widget)
            return;
        TextEditorLayout *l = widget->editorLayout();
        if (!l)
            return;
        m_syncing = true;
        l->resetBlockSize(widget->document()->firstBlock());
        l->emitDocumentSizeChanged();
        l->requestUpdate();
        m_syncing = false;
    }

    QPointer<TextEditorWidget> m_baseline;
    QPointer<TextEditorWidget> m_editor;
    QList<QPair<int, int>> m_matches;            // (baselineLine, editorLine)
    QList<QPair<int, int>> m_baselineInsertions; // (anchorBaselineLine, editorLine)
    QList<QPair<int, int>> m_editorInsertions;   // (anchorEditorLine, baselineLine)
    bool m_syncing = false;
};

// The views of the inline diff editor: text editor widgets with extra entries
// at the top of their context menu. The editor fills them in, as it knows the
// diff they act on; the cursor is the clicked position, for the entries that
// act on a line rather than on the selection.
//
// The removed lines shown as ghost rows are no document text, so the text
// cursor cannot select them. They get a mouse selection of their own, which
// is limited to one ghost row block and is copied instead of the document
// selection while it exists. Like in the document, a double or triple click
// selects a word or line, and dragging on from there extends the selection by
// whole words or lines.
class InlineDiffTextEditorWidget final : public TextEditorWidget
{
public:
    using MenuProvider = std::function<void(QMenu *, const QTextCursor &)>;
    using CursorHandler = std::function<void(const QTextCursor &)>;

    InlineDiffTextEditorWidget()
    {
        connect(this, &PlainTextEdit::selectionChanged, this, [this] {
            if (multiTextCursor().hasSelection())
                clearGhostSelection();
        });
        connect(this, &PlainTextEdit::cursorPositionChanged,
                this, &InlineDiffTextEditorWidget::clearGhostSelection);
    }

    void clearGhostSelection()
    {
        m_ghostDragging = false;
        if (!m_ghostItem)
            return;
        if (ghostSelectionValid())
            m_ghostItem->setSelections({});
        m_ghostItem = nullptr;
        m_ghostText.clear();
        m_ghostAnchor = m_ghostPosition = 0;
        m_ghostGranularity = GhostGranularity::Character;
        viewport()->update();
        emit copyAvailable(multiTextCursor().hasSelection());
    }

    QString ghostSelectedText() const
    {
        if (!ghostSelectionValid())
            return {};
        const int start = qMin(m_ghostAnchor, m_ghostPosition);
        const int end = qMax(m_ghostAnchor, m_ghostPosition);
        QString text = m_ghostText.mid(start, end - start);
        text.replace(QChar::LineSeparator, u'\n');
        // the last line has no separator, but whole lines come with a line break
        if (m_ghostGranularity == GhostGranularity::Line && end == m_ghostText.size())
            text.append(u'\n');
        return text;
    }

    void copy() override
    {
        const QString text = ghostSelectedText();
        if (!text.isEmpty())
            Utils::setClipboardAndSelection(text);
        // without a document selection this only adds the clipboard to its history
        TextEditorWidget::copy();
    }

    void cut() override
    {
        // the ghost rows cannot be removed, so they are only copied
        if (ghostSelectedText().isEmpty())
            TextEditorWidget::cut();
        else
            copy();
    }

    void setContextMenuProvider(const MenuProvider &filler) { m_menuProvider = filler; }
    void setFocusInHandler(const std::function<void()> &handler) { m_focusInHandler = handler; }
    void setDoubleClickHandler(const CursorHandler &handler) { m_doubleClickHandler = handler; }
    void setMarginSettingsHandler(const std::function<void()> &handler)
    {
        m_marginSettingsHandler = handler;
    }

    // Shows the margin of the source view instead of its own
    void setMarginSource(TextEditorWidget *source)
    {
        m_marginSource = source;
        syncMarginSettings();
    }

    // Takes over the current margin of the source view
    void syncMarginSettings()
    {
        QTC_ASSERT(m_marginSource, return);
        MarginSettingsData sourceSettings = m_marginSource->marginSettings();
        if (sourceSettings.m_useIndenter) {
            const Indenter *indenter = m_marginSource->textDocument()->indenter();
            if (const std::optional<int> margin = indenter->margin())
                sourceSettings.m_marginColumn = *margin;
            sourceSettings.m_useIndenter = false;
        }
        TextEditorWidget::setMarginSettings(sourceSettings);
    }

    void setMarginSettings(const MarginSettingsData &settings) override
    {
        if (m_marginSource) {
            syncMarginSettings();
            return;
        }
        TextEditorWidget::setMarginSettings(settings);
        if (m_marginSettingsHandler)
            m_marginSettingsHandler();
    }

    // the diff specific entries for the given position
    void fillContextMenu(QMenu *menu, const QTextCursor &cursor)
    {
        if (m_menuProvider)
            m_menuProvider(menu, cursor);
    }

protected:
    void contextMenuEvent(QContextMenuEvent *event) override
    {
        QMenu menu;
        fillContextMenu(&menu, cursorForPosition(event->pos()));
        if (!menu.isEmpty())
            menu.addSeparator();
        appendStandardContextMenuActions(&menu);
        if (ghostAt(event->pos()).item)
            disablePasteActions(&menu);
        menu.exec(event->globalPos());
    }

    void focusInEvent(QFocusEvent *event) override
    {
        TextEditorWidget::focusInEvent(event);
        if (m_focusInHandler)
            m_focusInHandler();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            // moving the cursor would clear the ghost selection before the context menu
            // could copy it
            if (event->button() == Qt::RightButton && ghostAt(event->pos()).item) {
                event->accept();
                return;
            }
            TextEditorWidget::mousePressEvent(event);
            return;
        }
        const GhostHit hit = ghostAt(event->pos());
        if (!hit.item) {
            clearGhostSelection();
            TextEditorWidget::mousePressEvent(event);
            return;
        }
        setFocus(Qt::MouseFocusReason);
        const bool sameItem = hit.item == m_ghostItem && ghostSelectionValid();
        const bool tripleClick = sameItem && m_doubleClickTimer.isValid()
                                 && !m_doubleClickTimer.hasExpired(
                                     QApplication::doubleClickInterval())
                                 && (event->pos() - m_doubleClickPoint).manhattanLength()
                                        < QApplication::startDragDistance();
        m_doubleClickTimer.invalidate();
        if (tripleClick) {
            const QPair<int, int> line = lineAt(m_ghostText, hit.position);
            setGhostSelection(hit, line.first, line.second, GhostGranularity::Line);
        } else if (event->modifiers() & Qt::ShiftModifier && sameItem) {
            extendGhostSelection(hit.position);
        } else {
            setGhostSelection(hit, hit.position, hit.position, GhostGranularity::Character);
        }
        m_ghostDragging = true;
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_ghostDragging || !(event->buttons() & Qt::LeftButton)) {
            TextEditorWidget::mouseMoveEvent(event);
            return;
        }
        if (!ghostSelectionValid()) {
            clearGhostSelection();
            return;
        }
        const std::optional<QPointF> origin = ghostItemOrigin(m_ghostBlock.block(), m_ghostItem);
        if (!origin)
            return;
        extendGhostSelection(ghostPositionAt(m_ghostItem, event->position() - *origin));
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (!m_ghostDragging || event->button() != Qt::LeftButton) {
            TextEditorWidget::mouseReleaseEvent(event);
            return;
        }
        m_ghostDragging = false;
        setGhostClipboardSelection();
        event->accept();
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        const GhostHit hit = ghostAt(event->pos(), QTextLine::CursorOnCharacter);
        if (!hit.item || event->button() != Qt::LeftButton) {
            TextEditorWidget::mouseDoubleClickEvent(event);
            if (!hit.item && event->button() == Qt::LeftButton && m_doubleClickHandler)
                m_doubleClickHandler(cursorForPosition(event->pos()));
            return;
        }
        const QPair<int, int> word = wordAt(hit.item->layout()->text(), hit.position);
        setGhostSelection(hit, word.first, word.second, GhostGranularity::Word);
        // the button is still down, dragging on extends by whole words
        m_ghostDragging = true;
        m_doubleClickTimer.start();
        m_doubleClickPoint = event->pos();
        event->accept();
    }

private:
    enum class GhostGranularity { Character, Word, Line };

    // Pasting would insert at the text cursor, not at the clicked ghost row.
    // The actions are shared by all editors, so the menu gets disabled
    // copies of them instead.
    static void disablePasteActions(QMenu *menu)
    {
        for (const Id id : {Id(Core::Constants::PASTE), Id(TextEditor::Constants::CIRCULAR_PASTE)}) {
            Core::Command *command = Core::ActionManager::command(id);
            if (!command || !menu->actions().contains(command->action()))
                continue;
            QAction *action = command->action();
            auto disabled = new QAction(action->icon(), action->text(), menu);
            disabled->setShortcuts(action->shortcuts());
            disabled->setEnabled(false);
            menu->insertAction(action, disabled);
            menu->removeAction(action);
        }
    }

    class GhostHit
    {
    public:
        QTextBlock block;
        TextLayoutItem *item = nullptr;
        int position = 0;
    };

    // The viewport position of the item's top left corner, if it still is one
    // of the block's items.
    std::optional<QPointF> ghostItemOrigin(const QTextBlock &block, LayoutItem *item) const
    {
        const QRectF rect = blockBoundingGeometry(block).translated(contentOffset());
        qreal top = rect.top();
        for (LayoutItem *blockItem : editorLayout()->layoutItems(block)) {
            if (blockItem == item)
                return QPointF(rect.left(), top);
            top += blockItem->height();
        }
        return {};
    }

    // The character position in the ghost text at the item relative point,
    // clamped to the text.
    static int ghostPositionAt(TextLayoutItem *item, const QPointF &point,
                               QTextLine::CursorPosition cursorPosition
                               = QTextLine::CursorBetweenCharacters)
    {
        QTextLayout *layout = item->layout();
        if (point.y() < 0)
            return 0;
        for (int i = 0; i < layout->lineCount(); ++i) {
            const QTextLine line = layout->lineAt(i);
            if (point.y() < line.y() + line.height())
                return line.xToCursor(point.x(), cursorPosition);
        }
        return int(layout->text().size());
    }

    GhostHit ghostAt(const QPoint &pos, QTextLine::CursorPosition cursorPosition
                                        = QTextLine::CursorBetweenCharacters) const
    {
        TextEditorLayout *layout = editorLayout();
        if (!layout)
            return {};
        // blockBoundingGeometry() walks from the top block, which is costly per block
        // when many blocks below the top are hidden
        QTextBlock block = firstVisibleBlock();
        qreal blockTop = blockBoundingGeometry(block).translated(contentOffset()).top();
        for (; block.isValid(); block = block.next()) {
            if (!block.isVisible() || !layout->isBlockVisibleInEditor(block))
                continue;
            const QRectF rect = blockBoundingRect(block).translated(contentOffset().x(), blockTop);
            blockTop = rect.bottom();
            if (pos.y() < rect.top())
                return {};
            if (pos.y() >= rect.bottom())
                continue;
            qreal top = rect.top();
            for (LayoutItem *item : layout->layoutItems(block)) {
                const qreal height = item->height();
                if (pos.y() < top + height) {
                    if (item->category() != inlineDiffGhostCategory())
                        return {};
                    // the spacers of the side by side view share the category
                    auto textItem = dynamic_cast<TextLayoutItem *>(item);
                    if (!textItem || !textItem->layout())
                        return {};
                    const QPointF point = QPointF(pos) - QPointF(rect.left(), top);
                    return {block, textItem, ghostPositionAt(textItem, point, cursorPosition)};
                }
                top += height;
            }
            return {};
        }
        return {};
    }

    // The ghost rows are recreated whenever the decorations are applied again,
    // which leaves the selection with an item that is gone, or with a new item
    // at the same address that does not show the selection.
    bool ghostSelectionValid() const
    {
        if (!m_ghostItem || !editorLayout())
            return false;
        if (!editorLayout()->layoutItems(m_ghostBlock.block()).contains(m_ghostItem))
            return false;
        if (!m_ghostItem->layout() || m_ghostItem->layout()->text() != m_ghostText)
            return false;
        const FormatRanges selections = m_ghostItem->selections();
        const int start = qMin(m_ghostAnchor, m_ghostPosition);
        const int end = qMax(m_ghostAnchor, m_ghostPosition);
        if (end == start)
            return selections.isEmpty();
        return selections.size() == 1 && selections.first().start == start
               && selections.first().length == end - start;
    }

    // Selects from anchor to position, which in word or line granularity is
    // also the unit any extension of the selection keeps covering.
    void setGhostSelection(const GhostHit &hit, int anchor, int position,
                           GhostGranularity granularity)
    {
        if (hit.item != m_ghostItem)
            clearGhostSelection();
        MultiTextCursor cursor = multiTextCursor();
        if (cursor.hasSelection()) {
            // setting the cursor scrolls to it, but the mouse is on the ghost rows
            const int vertical = verticalScrollBar()->value();
            const int horizontal = horizontalScrollBar()->value();
            cursor.clearSelection();
            setMultiTextCursor(cursor);
            verticalScrollBar()->setValue(vertical);
            horizontalScrollBar()->setValue(horizontal);
        }
        m_ghostBlock = QTextCursor(hit.block);
        m_ghostItem = hit.item;
        m_ghostText = hit.item->layout()->text();
        m_ghostAnchor = m_ghostUnitStart = anchor;
        m_ghostPosition = m_ghostUnitEnd = position;
        m_ghostGranularity = granularity;
        updateGhostSelection();
    }

    // Moves the selection's end to the position, rounded to whole words or
    // lines when those were selected first.
    void extendGhostSelection(int position)
    {
        if (m_ghostGranularity == GhostGranularity::Character) {
            m_ghostPosition = position;
        } else {
            const auto unitAt = [this](int pos) {
                return m_ghostGranularity == GhostGranularity::Word ? wordAt(m_ghostText, pos)
                                                                    : lineAt(m_ghostText, pos);
            };
            if (position < m_ghostUnitStart) {
                m_ghostAnchor = m_ghostUnitEnd;
                m_ghostPosition = unitAt(position).first;
            } else if (position > m_ghostUnitEnd) {
                // the unit the character before the position belongs to, so
                // reaching the start of the next one does not select it yet
                m_ghostAnchor = m_ghostUnitStart;
                m_ghostPosition = qMax(unitAt(position - 1).second, m_ghostUnitEnd);
            } else {
                m_ghostAnchor = m_ghostUnitStart;
                m_ghostPosition = m_ghostUnitEnd;
            }
        }
        updateGhostSelection();
    }

    void updateGhostSelection()
    {
        const int start = qMin(m_ghostAnchor, m_ghostPosition);
        const int end = qMax(m_ghostAnchor, m_ghostPosition);
        FormatRanges selections;
        if (end > start) {
            const QTextCharFormat selectionFormat
                = textDocument()->fontSettings().toTextCharFormat(C_SELECTION);
            QTextLayout::FormatRange range;
            range.start = start;
            range.length = end - start;
            range.format.setBackground(selectionFormat.background().style() != Qt::NoBrush
                                           ? selectionFormat.background()
                                           : palette().brush(QPalette::Highlight));
            range.format.setForeground(selectionFormat.foreground().style() != Qt::NoBrush
                                           ? selectionFormat.foreground()
                                           : palette().brush(QPalette::HighlightedText));
            selections << range;
        }
        m_ghostItem->setSelections(selections);
        viewport()->update();
        emit copyAvailable(end > start || multiTextCursor().hasSelection());
    }

    void setGhostClipboardSelection()
    {
        QClipboard *clipboard = QGuiApplication::clipboard();
        const QString text = ghostSelectedText();
        if (!text.isEmpty() && clipboard->supportsSelection())
            clipboard->setText(text, QClipboard::Selection);
    }

    // The word, whitespace run or single other character at the position,
    // within its line.
    static QPair<int, int> wordAt(const QString &text, int position)
    {
        if (position >= text.size() || text.at(position) == QChar::LineSeparator) {
            if (position == 0 || text.at(position - 1) == QChar::LineSeparator)
                return {position, position};
            --position;
        }
        const auto kind = [](QChar c) {
            if (c.isLetterOrNumber() || c == u'_')
                return 0;
            if (c.isSpace() && c != QChar::LineSeparator)
                return 1;
            return 2;
        };
        const int clickedKind = kind(text.at(position));
        if (clickedKind == 2)
            return {position, position + 1};
        int start = position;
        while (start > 0 && kind(text.at(start - 1)) == clickedKind)
            --start;
        int end = position + 1;
        while (end < text.size() && kind(text.at(end)) == clickedKind)
            ++end;
        return {start, end};
    }

    // The line at the position, including its line separator.
    static QPair<int, int> lineAt(const QString &text, int position)
    {
        const int start = position > 0 ? text.lastIndexOf(QChar::LineSeparator, position - 1) + 1
                                       : 0;
        const int separator = text.indexOf(QChar::LineSeparator, position);
        return {start, separator < 0 ? int(text.size()) : separator + 1};
    }

    MenuProvider m_menuProvider;
    std::function<void()> m_focusInHandler;
    CursorHandler m_doubleClickHandler;
    std::function<void()> m_marginSettingsHandler;
    QPointer<TextEditorWidget> m_marginSource;
    // the ghost row selection: the item is only dereferenced once it is
    // found among the items of the tracked block again
    QTextCursor m_ghostBlock;
    TextLayoutItem *m_ghostItem = nullptr;
    QString m_ghostText;
    int m_ghostAnchor = 0;
    int m_ghostPosition = 0;
    int m_ghostUnitStart = 0;
    int m_ghostUnitEnd = 0;
    GhostGranularity m_ghostGranularity = GhostGranularity::Character;
    bool m_ghostDragging = false;
    QElapsedTimer m_doubleClickTimer; // for detecting a triple click
    QPoint m_doubleClickPoint;
};

const char PREVIOUS_CHANGE_ID[] = "PreviousChange";
const char NEXT_CHANGE_ID[] = "NextChange";
const char STRETCH_ID[] = "Stretch";
const char COLLAPSE_ID[] = "Collapse";
const char CONTEXT_LINES_ID[] = "ContextLines";
const char IGNORE_WHITESPACE_ID[] = "IgnoreWhitespace";
const char DIFF_ALGORITHM_ID[] = "DiffAlgorithm";
const char CHANGE_SIGNS_ID[] = "ChangeSigns";
const char RELOAD_ID[] = "Reload";
const char VIEW_SWITCHER_ID[] = "ViewSwitcher";
const char EDITOR_TOOLS_ID[] = "EditorTools";

class InlineDiffEditor final : public Core::IEditor
{
public:
    InlineDiffEditor(
        const TextDocumentPtr &source,
        const InlineDiffBaseline &baseline,
        const QString &title,
        bool readOnlySource)
        : m_source(source)
        , m_document(new InlineDiffDocument(source, title))
        , m_splitter(new QSplitter)
        , m_diffWidget(new InlineDiffTextEditorWidget)
    {
        editorRegistry().insert(source.data(), this);
        m_document->setParent(this);

        setContext(Core::Context("DiffEditor.InlineDiffEditor"));
        // merge conflicts are resolved in the normal text editor, not here: a
        // conflicted file opens there, and the line this view would reserve
        // above each marker for the resolution links would throw off its row
        // alignment with the baseline. Disable them before the document is set,
        // which is what would create them.
        m_diffWidget->setMergeConflictResolutionEnabled(false);
        m_diffWidget->setTextDocument(source);
        if (readOnlySource) {
            m_diffWidget->setReadOnly(true);
            m_diffWidget->setupGenericHighlighter();
            if (!source->syntaxHighlighter())
                source->resetSyntaxHighlighter([] { return new SyntaxHighlighter; });
        } else {
            m_hunkControls = new HunkControls(m_diffWidget);
        }
        m_splitter->setChildrenCollapsible(false);
        m_splitter->addWidget(m_diffWidget);
        auto mainWidget = new QWidget;
        auto layout = new QVBoxLayout;
        layout->setContentsMargins(0, 0, 0, 0);
        mainWidget->setLayout(layout);
        layout->addWidget(m_splitter);
        setWidget(mainWidget);
        widget()->installEventFilter(this);
        m_decorator = new InlineDiffDecorator(m_diffWidget);
        m_collapseController = new CollapseController(m_diffWidget);
        setupContextMenu(m_diffWidget);
        connectNavigationHistory(m_diffWidget);

        // the diff actions, followed by the tool bar of the focused view, with
        // its cursor position and tab settings
        m_toolBar = new Utils::StyledBar;
        const auto addAction = [this](const Utils::Key &id, const QIcon &icon,
                                      const QString &text) {
            auto action = new QAction(icon, text, m_toolBar);
            auto button = new QToolButton(m_toolBar);
            button->setDefaultAction(action);
            m_toolBar->addItem(id, text, button);
            return action;
        };
        m_viewToolBars = new QStackedWidget;
        // the views' tool bars stretch themselves, which would make them share
        // the free space with the diff actions
        m_viewToolBars->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
        m_viewToolBars->addWidget(m_diffWidget->toolBarWidget());
        m_diffWidget->setFocusInHandler([this] { viewFocused(m_diffWidget); });
        m_previousChangeAction = addAction(
            PREVIOUS_CHANGE_ID,
            Utils::Icons::ARROW_UP_TOOLBAR.icon(),
            Tr::tr("Go to Previous Change"));
        m_previousChangeAction->setObjectName("InlineDiffPreviousChangeAction"); // autotest
        m_previousChangeAction->setToolTip(Tr::tr("Goes to the closest change above the "
                                                  "cursor."));
        connect(m_previousChangeAction, &QAction::triggered,
                this, [this] { goToChange(/*forward=*/false); });
        m_nextChangeAction = addAction(NEXT_CHANGE_ID,
                                       Utils::Icons::ARROW_DOWN_TOOLBAR.icon(),
                                       Tr::tr("Go to Next Change"));
        m_nextChangeAction->setObjectName("InlineDiffNextChangeAction"); // autotest
        m_nextChangeAction->setToolTip(Tr::tr("Goes to the closest change below the cursor."));
        connect(m_nextChangeAction, &QAction::triggered,
                this, [this] { goToChange(/*forward=*/true); });
        connect(m_diffWidget, &PlainTextEdit::cursorPositionChanged, this, [this] {
            updateChangeNavigationActions();
        });
        updateChangeNavigationActions();

        const bool collapse = Core::ICore::settings()
                                  ->value(Constants::INLINE_DIFF_COLLAPSE_KEY, true).toBool();
        m_collapseAction = addAction(COLLAPSE_ID,
                                     Utils::Icons::COLLAPSE_TOOLBAR.icon(),
                                     Tr::tr("Hide Unchanged Lines"));
        m_collapseAction->setObjectName("InlineDiffCollapseAction"); // found by the autotest
        m_collapseAction->setCheckable(true);
        m_collapseAction->setChecked(collapse);
        m_collapseAction->setToolTip(Tr::tr("Hides unchanged lines, keeping some context "
                                            "around each change."));
        m_collapseController->setEnabled(collapse);

        // how many unchanged lines are kept around each change, the counterpart
        // of the classic diff view's spin box and stored under the same key, so
        // that the two views show the same amount of context
        auto contextWidget = new QWidget;
        auto contextLayout = new QHBoxLayout(contextWidget);
        contextLayout->setContentsMargins(0, 0, 0, 0);
        contextLayout->setSpacing(0);
        auto contextLabel = new QLabel(Tr::tr("Context lines:"));
        const int horizontalPadding = Utils::StyleHelper::SpacingTokens::PaddingHS;
        contextLabel->setContentsMargins(horizontalPadding, 0, horizontalPadding, 0);
        contextLayout->addWidget(contextLabel);
        auto contextSpinBox = new QSpinBox;
        contextSpinBox->setObjectName("InlineDiffContextLinesSpinBox"); // autotest
        contextSpinBox->setRange(1, 100);
        contextSpinBox->setFrame(false);
        contextSpinBox->setToolTip(Tr::tr("The number of unchanged lines shown around "
                                          "each change."));
        contextSpinBox->setValue(Core::ICore::settings()
                                     ->value(Constants::CONTEXT_LINES_KEY, kDefaultContextLines)
                                     .toInt());
        contextLayout->addWidget(contextSpinBox);
        m_toolBar->addItem(CONTEXT_LINES_ID, Tr::tr("Context Lines"), contextWidget);
        m_collapseController->setContextLines(contextSpinBox->value());
        connect(contextSpinBox, &QSpinBox::valueChanged, this, [this](int lines) {
            Core::ICore::settings()->setValue(Constants::CONTEXT_LINES_KEY, lines);
            if (m_collapseController)
                m_collapseController->setContextLines(lines);
        });

        // the context only applies while unchanged lines are hidden
        const auto updateContextEnabled = [this](bool collapsing) {
            m_toolBar->setItemVisible(CONTEXT_LINES_ID, collapsing);
        };
        updateContextEnabled(collapse);
        connect(m_collapseAction, &QAction::toggled, this,
                [this, updateContextEnabled](bool on) {
            Core::ICore::settings()->setValue(Constants::INLINE_DIFF_COLLAPSE_KEY, on);
            if (m_collapseController)
                m_collapseController->setEnabled(on);
            updateContextEnabled(on);
        });

        // like the diff editor, the settings are flushed to the right
        m_toolBar->addStretch(STRETCH_ID);

        m_ignoreWhitespace = Core::ICore::settings()
                                 ->value(Constants::INLINE_DIFF_IGNORE_WHITESPACE_KEY, false)
                                 .toBool();
        m_whitespaceAction = addAction(IGNORE_WHITESPACE_ID, QIcon(), Tr::tr("Ignore Whitespace"));
        m_whitespaceAction->setObjectName("InlineDiffIgnoreWhitespaceAction"); // autotest
        m_whitespaceAction->setCheckable(true);
        m_whitespaceAction->setChecked(m_ignoreWhitespace);
        m_whitespaceAction->setToolTip(Tr::tr("Hides differences that consist of "
                                              "whitespace changes only."));
        connect(m_whitespaceAction, &QAction::toggled, this, [this](bool on) {
            Core::ICore::settings()->setValue(Constants::INLINE_DIFF_IGNORE_WHITESPACE_KEY, on);
            m_ignoreWhitespace = on;
            startUpdate(); // the diff itself changes, recompute it
        });

        m_diffAlgorithm = Internal::readDiffAlgorithm();
        m_diffAlgorithmComboBox = new QComboBox(m_toolBar);
        m_diffAlgorithmComboBox->setObjectName("InlineDiffAlgorithmComboBox"); // autotest
        Internal::populateDiffAlgorithms(m_diffAlgorithmComboBox);
        m_diffAlgorithmComboBox->setCurrentIndex(
            m_diffAlgorithmComboBox->findData(m_diffAlgorithm));
        m_toolBar->addItem(DIFF_ALGORITHM_ID, Tr::tr("Diff Algorithm"), m_diffAlgorithmComboBox);
        connect(m_diffAlgorithmComboBox, &QComboBox::currentIndexChanged, this, [this] {
            m_diffAlgorithm = static_cast<Differ::DiffAlgorithm>(
                m_diffAlgorithmComboBox->currentData().toInt());
            Internal::saveDiffAlgorithm(m_diffAlgorithm);
            startUpdate();
        });

        // a global display setting, but the toggle belongs where the diff is
        // shown: a reader who cannot tell the colors apart will not go looking
        // for it in the preferences
        m_signsAction = addAction(CHANGE_SIGNS_ID, QIcon(), Tr::tr("Change Signs"));
        m_signsAction->setObjectName("InlineDiffChangeSignsAction"); // autotest
        m_signsAction->setCheckable(true);
        m_signsAction->setChecked(TextEditor::displaySettings().markDiffChangeSigns());
        m_signsAction->setToolTip(Tr::tr("Mark added, removed, and whitespace-only lines with "
                                         "plus, minus, and dot signs, so changes can be told apart "
                                         "without relying on color."));
        connect(m_signsAction, &QAction::triggered, this, [](bool on) {
            TextEditor::displaySettings().markDiffChangeSigns.setValue(on);
            TextEditor::displaySettings().writeSettings();
        });
        connect(&TextEditor::displaySettings(), &DisplaySettings::changed,
                m_signsAction, [this] {
            m_signsAction->setChecked(TextEditor::displaySettings().markDiffChangeSigns());
        });

        m_reloadAction = addAction(RELOAD_ID,
                                   Utils::Icons::RELOAD_TOOLBAR.icon(),
                                   Tr::tr("Reload Diff"));
        m_reloadAction->setObjectName("InlineDiffReloadAction"); // autotest
        m_reloadAction->setToolTip(Tr::tr("Reloads the baseline and recomputes the diff."));
        connect(m_reloadAction, &QAction::triggered, this, [this] { fetchBaseline(); });

        // like the diff editor's view switcher, the icon shows the view that
        // a click switches to
        m_viewSwitcherAction = addAction(VIEW_SWITCHER_ID, QIcon(), Tr::tr("Switch View"));
        connect(m_viewSwitcherAction, &QAction::triggered, this, [this] {
            setViewMode(m_viewMode == InlineDiffViewMode::Inline
                            ? InlineDiffViewMode::SideBySide
                            : InlineDiffViewMode::Inline);
        });

        m_toolBar->addItem(EDITOR_TOOLS_ID, Tr::tr("Editor Tools"), m_viewToolBars);
        m_toolBar->setPermanentItems({VIEW_SWITCHER_ID, EDITOR_TOOLS_ID});
        m_toolBar->setSettingsKey("DiffEditor/InlineDiffToolBar");

        m_updateTimer.setSingleShot(true);
        m_updateTimer.setInterval(500);
        connect(&m_updateTimer, &QTimer::timeout, this, &InlineDiffEditor::startUpdate);
        connect(source->document(), &QTextDocument::contentsChanged, this, [this] {
            invalidateHunkActions();
            m_updateTimer.start();
        });

        // saving may change what the baseline refers to (e.g. a "diff against
        // the saved file" baseline), so refresh it
        connect(source.data(), &Core::IDocument::saved, this, [this] { fetchBaseline(); });

        // the inline diff editor is a companion of the source document; close
        // it once the document is closed
        connect(EditorManager::instance(), &EditorManager::documentClosed,
                this, [this](Core::IDocument *document) {
            if (document != m_source.data())
                return;
            QMetaObject::invokeMethod(this, [this] {
                EditorManager::closeEditors({this}, false);
            }, Qt::QueuedConnection);
        });

        const auto isBaselineAffected = [this](const Utils::FilePath &repository) {
            const Utils::FilePath &contextDirectory = m_baseline.contextDirectory;
            return !contextDirectory.isEmpty()
                   && (contextDirectory == repository || contextDirectory.isChildOf(repository));
        };
        connect(VcsManager::instance(), &VcsManager::repositoryChanged,
                this, [this, isBaselineAffected](const Utils::FilePath &repository) {
            if (isBaselineAffected(repository))
                fetchBaseline();
        });
        connect(VcsManager::instance(), &VcsManager::updateFileState, this,
                [this, isBaselineAffected](const Utils::FilePath &repository, const QStringList &) {
            if (isBaselineAffected(repository))
                fetchBaseline();
        });

        setBaseline(baseline, title);
        const int storedViewMode = Core::ICore::settings()
                                       ->value(Constants::INLINE_DIFF_VIEW_MODE_KEY,
                                               int(InlineDiffViewMode::Inline))
                                       .toInt();
        setViewMode(storedViewMode == int(InlineDiffViewMode::SideBySide)
                        ? InlineDiffViewMode::SideBySide
                        : InlineDiffViewMode::Inline);
    }

    ~InlineDiffEditor() override
    {
        editorRegistry().remove(m_source.data());
        setSideSwitchClickInProgress(false);
        delete widget(); // deletes the splitter and the decorators, which must not clear()
        delete m_toolBar.data();
    }

    bool eventFilter(QObject *obj, QEvent *e) override
    {
        if (m_sideSwitchClickInProgress && e->type() == QEvent::MouseButtonRelease) {
            // the release itself may still move the cursor, e.g. a click into
            // a selection, so end the click once it has been delivered
            QMetaObject::invokeMethod(
                this, [this] { setSideSwitchClickInProgress(false); }, Qt::QueuedConnection);
        }
        if (obj == widget() && e->type() == QEvent::FocusIn) {
            QWidget *focusWidget = m_splitter->focusWidget();
            if (focusWidget && focusWidget->isVisibleTo(m_splitter))
                focusWidget->setFocus();
            else
                m_diffWidget->setFocus();
        }
        return false;
    }

    void setBaseline(const InlineDiffBaseline &baseline, const QString &title)
    {
        QTC_ASSERT(baseline.isValid(), return);
        m_baseline = baseline;
        m_baselineText.reset();
        m_jumpToFirstChange = true;
        m_document->setTitle(title);
        if (m_baselineWidget) {
            const bool hadFocus = m_baselineWidget->isAncestorOf(QApplication::focusWidget());
            // recreate the baseline view, it may carry baseline specific
            // attachments like revision annotations
            delete m_baselineWidget.data();
            m_baselineDocument.reset();
            if (m_viewMode == InlineDiffViewMode::SideBySide) {
                ensureBaselineView();
                if (hadFocus)
                    m_baselineWidget->setFocus();
                m_baselineWidget->show();
            }
        }
        fetchBaseline();
    }

    InlineDiffViewMode viewMode() const { return m_viewMode; }
    TextEditorWidget *editorWidget() const { return m_diffWidget; }

    void setViewMode(InlineDiffViewMode mode)
    {
        m_viewMode = mode;
        if (mode == InlineDiffViewMode::SideBySide) {
            ensureBaselineView();
            m_baselineWidget->show();
        } else if (m_baselineWidget) {
            if (m_baselineWidget->isAncestorOf(QApplication::focusWidget()))
                m_diffWidget->setFocus();
            m_baselineWidget->hide();
            m_viewToolBars->setCurrentWidget(m_diffWidget->toolBarWidget());
        }
        const bool isInline = mode == InlineDiffViewMode::Inline;
        m_viewSwitcherAction->setIcon(
            (isInline ? Icons::SIDEBYSIDE_DIFF : Icons::UNIFIED_DIFF).icon());
        const QString switchText = isInline ? Tr::tr("Switch to Side by Side Diff View")
                                            : Tr::tr("Switch to Inline Diff View");
        m_viewSwitcherAction->setToolTip(switchText);
        m_viewSwitcherAction->setText(switchText);
        Core::ICore::settings()->setValue(Constants::INLINE_DIFF_VIEW_MODE_KEY, int(mode));
        applyDecorations();
        if (mode == InlineDiffViewMode::SideBySide && m_baselineWidget) {
            // catch up on scrolling that happened while the mirror was off
            m_baselineWidget->verticalScrollBar()->setValue(
                m_diffWidget->verticalScrollBar()->value());
        }
    }

    Core::IDocument *document() const override { return m_document; }
    QWidget *toolBar() override { return m_toolBar; }

    void fillContextMenu(TextEditorWidget *view, QMenu *menu, const QTextCursor &cursor)
    {
        QTC_ASSERT(view && (view == m_diffWidget || view == m_baselineWidget), return);
        static_cast<InlineDiffTextEditorWidget *>(view)->fillContextMenu(menu, cursor);
    }

    int currentLine() const override { return m_diffWidget->textCursor().blockNumber() + 1; }
    int currentColumn() const override { return m_diffWidget->textCursor().positionInBlock(); }
    void gotoLine(int line, int column, bool centerLine) override
    {
        m_diffWidget->gotoLine(line, column, centerLine);
        m_jumpToFirstChange = false; // the caller picked the line
        // decorations arriving later insert rows above the line and push it
        // away, so re-center once when the next diff result is applied
        m_centerOnNextModel = centerLine;
    }

    QByteArray saveState() const override { return stateFor(currentView()); }

    void restoreState(const QByteArray &state) override
    {
        if (state.isEmpty())
            return;
        int version = 0;
        bool baselineIsCurrent = false;
        QByteArray viewState;
        int editorLine = 0;
        QDataStream stream(state);
        stream >> version >> baselineIsCurrent >> viewState >> editorLine;
        if (version != 1)
            return;
        const bool toBaseline = baselineIsCurrent && m_viewMode == InlineDiffViewMode::SideBySide
                                && m_baselineWidget;
        TextEditorWidget *current = toBaseline ? m_baselineWidget.data() : m_diffWidget.data();
        // going to a recorded position is not a switch that is recorded
        m_viewToolBars->setCurrentWidget(current->toolBarWidget());
        clearSavedNavigationStates();
        if (baselineIsCurrent && !toBaseline) {
            // the baseline view is not shown, the editor line it corresponds to
            // stands in for the baseline position
            m_diffWidget->gotoLine(qMin(editorLine, m_source->document()->blockCount()));
        } else {
            current->restoreState(viewState);
        }
        // the position may be on unchanged lines that are hidden by now, and
        // revealing them moves the lines below
        const bool revealed = m_collapseController
                              && m_collapseController->reveal(current,
                                                              current->textCursor().block());
        // side by side, the views scroll together, so a side may have been
        // left with its cursor scrolled out of view from the other side
        if (current->isVisible()
            && (revealed || !current->viewport()->rect().intersects(current->cursorRect()))) {
            current->centerCursor();
        }
        if (widget()->isAncestorOf(QApplication::focusWidget()))
            current->setFocus();
    }

private:
    // the view that last had the focus
    TextEditorWidget *currentView() const
    {
        if (m_viewMode == InlineDiffViewMode::SideBySide && m_baselineWidget
            && m_viewToolBars->currentWidget() == m_baselineWidget->toolBarWidget()) {
            return m_baselineWidget;
        }
        return m_diffWidget;
    }

    QByteArray stateFor(TextEditorWidget *current) const
    {
        QByteArray state;
        QDataStream stream(&state, QIODevice::WriteOnly);
        const bool baselineIsCurrent = current && current == m_baselineWidget;
        const int editorLine = baselineIsCurrent
                                   ? baselineLineToEditorPosition(
                                         m_model, current->textCursor().blockNumber() + 1)
                                   : 0;
        stream << 1 // version number
               << baselineIsCurrent
               << (baselineIsCurrent ? current : m_diffWidget.data())->saveState()
               << editorLine;
        return state;
    }

    QByteArray &savedNavigationState(TextEditorWidget *view)
    {
        return view == m_baselineWidget ? m_savedBaselineNavigationState
                                        : m_savedEditorNavigationState;
    }

    // Switching to the other side of the side by side view leaves a position
    // that "Go Back" returns to, like a jump. Like the target of a jump, the
    // position on the side switched to is recorded once the cursor leaves it.
    void viewFocused(TextEditorWidget *view)
    {
        TextEditorWidget *previous = currentView();
        m_viewToolBars->setCurrentWidget(view->toolBarWidget());
        if (previous == view)
            return;
        clearSavedNavigationStates();
        if (m_viewMode == InlineDiffViewMode::SideBySide) {
            if (EditorManager::currentEditor() == this)
                EditorManager::addCurrentPositionToNavigationHistory(stateFor(previous));
            m_enteredSideState = stateFor(view);
            // a click that switched sides moves the cursor only after the focus
            // arrived, and may go on selecting until it is released
            if (QApplication::mouseButtons() != Qt::NoButton)
                setSideSwitchClickInProgress(true);
        }
    }

    // The release may go to any widget, e.g. the scroll bar the click went to,
    // so watch the whole application while the click lasts.
    void setSideSwitchClickInProgress(bool inProgress)
    {
        if (m_sideSwitchClickInProgress == inProgress)
            return;
        m_sideSwitchClickInProgress = inProgress;
        if (inProgress)
            qApp->installEventFilter(this);
        else
            qApp->removeEventFilter(this);
    }

    // A position a side saved for leaving it is recorded once the side is left
    // for the other one, or replaced by going to a recorded one.
    void clearSavedNavigationStates()
    {
        m_savedEditorNavigationState.clear();
        m_savedBaselineNavigationState.clear();
        m_enteredSideState.clear();
    }

    void connectNavigationHistory(TextEditorWidget *view)
    {
        connect(view, &TextEditorWidget::saveCurrentStateForNavigationHistory, this, [this, view] {
            // only the side the user is on leaves a position
            savedNavigationState(view) = view != currentView() || m_updatingBaselineDocument
                                             ? QByteArray()
                                             : stateFor(view);
        });
        connect(view, &TextEditorWidget::addSavedStateToNavigationHistory, this, [this, view] {
            const QByteArray &state = savedNavigationState(view);
            if (!state.isEmpty() && EditorManager::currentEditor() == this)
                EditorManager::addCurrentPositionToNavigationHistory(state);
        });
        connect(view, &TextEditorWidget::addCurrentStateToNavigationHistory, this, [this] {
            if (EditorManager::currentEditor() == this)
                EditorManager::addCurrentPositionToNavigationHistory();
        });
        connect(view, &PlainTextEdit::cursorPositionChanged, this, [this, view] {
            if (m_enteredSideState.isEmpty() || view != currentView())
                return;
            if (m_sideSwitchClickInProgress) {
                m_enteredSideState = stateFor(view);
                return;
            }
            const QByteArray state = std::exchange(m_enteredSideState, {});
            if (EditorManager::currentEditor() == this)
                EditorManager::addCurrentPositionToNavigationHistory(state);
        });
    }

    void setupContextMenu(InlineDiffTextEditorWidget *view)
    {
        view->setDoubleClickHandler([this, view](const QTextCursor &cursor) {
            // an editable view keeps the double click for selecting a word
            if (view->isReadOnly() && isInChange(view, cursor))
                openSource(view, cursor);
        });
        view->setContextMenuProvider([this, view](QMenu *menu, const QTextCursor &cursor) {
            auto goToSource = new QAction(Tr::tr("Go to Source"), menu);
            goToSource->setObjectName("InlineDiffGoToSourceAction"); // autotest
            goToSource->setToolTip(Tr::tr("Opens the source file at this location."));
            goToSource->setEnabled(!sourceFilePath().isEmpty());
            connect(goToSource, &QAction::triggered, this, [this, view, cursor] {
                openSource(view, cursor);
            });
            menu->addAction(goToSource);

            const std::optional<InlineDiffChunk> optionalHunk = actionableHunkAt(view, cursor);
            const bool onHunk = optionalHunk.has_value();
            const InlineDiffChunk hunk = optionalHunk.value_or(InlineDiffChunk());
            if (m_hunkControls && m_baseline.stageHunk) {
                auto stageAction = new QAction(Tr::tr("Stage Chunk"), menu);
                stageAction->setObjectName("InlineDiffStageChunkAction"); // autotest
                stageAction->setEnabled(onHunk);
                connect(stageAction, &QAction::triggered, this, [this, hunk] {
                    stageChunk(hunk);
                });
                menu->addAction(stageAction);
            }
            if (m_hunkControls) {
                auto revertAction = new QAction(Tr::tr("Revert Chunk"), menu);
                revertAction->setObjectName("InlineDiffRevertChunkAction"); // autotest
                revertAction->setEnabled(onHunk);
                connect(revertAction, &QAction::triggered, this, [this, hunk] {
                    revertChunk(hunk);
                });
                menu->addAction(revertAction);
            }
            if (ExtensionSystem::PluginManager::getObject<CodePaster::Service>()) {
                auto pasteAction = new QAction(Tr::tr("Send Chunk to CodePaster..."), menu);
                pasteAction->setObjectName("InlineDiffSendChunkToCodePasterAction"); // autotest
                pasteAction->setEnabled(hasChangeInLines(changeLines(view, cursor)));
                connect(pasteAction, &QAction::triggered, this, [this, view, cursor] {
                    sendChunkToCodePaster(changeLines(view, cursor));
                });
                menu->addAction(pasteAction);
            }

            auto copyAsPatchAction = new QAction(Tr::tr("Copy as Patch"), menu);
            copyAsPatchAction->setObjectName("InlineDiffCopyAsPatchAction"); // autotest
            copyAsPatchAction->setToolTip(Tr::tr("Copies the selected changes, or all of them, as "
                                                 "a unified diff."));
            copyAsPatchAction->setEnabled(hasChangeInLines(selectedEditorLines(view)));
            connect(copyAsPatchAction, &QAction::triggered, this, [this, view] {
                copyAsPatch(view);
            });
            menu->addAction(copyAsPatchAction);
        });
    }

    Utils::FilePath sourceFilePath() const { return m_source->filePath(); }

    void openSource(TextEditorWidget *view, const QTextCursor &cursor)
    {
        const Utils::FilePath filePath = sourceFilePath();
        if (filePath.isEmpty())
            return;
        const int line = cursor.blockNumber() + 1;
        if (view == m_baselineWidget) {
            const int editorLine = qMin(baselineLineToEditorPosition(m_model, line),
                                        m_source->document()->blockCount());
            EditorManager::openEditorAt({filePath, editorLine, 0});
            return;
        }
        EditorManager::openEditorAt({filePath, line, cursor.positionInBlock()});
    }

    // The line of the closest change above or below the cursor, 0 when there
    // is none in that direction. A change the cursor sits in counts as the one
    // above, so that going up lands on its first line first.
    int adjacentChangeLine(bool forward) const
    {
        if (!m_diffWidget)
            return 0;
        const int line = m_diffWidget->textCursor().blockNumber() + 1;
        int previous = 0;
        for (const InlineDiffChunk &hunk : m_model.hunks) { // ordered by line
            if (hunk.editorStartLine > line)
                return forward ? hunk.editorStartLine : previous;
            if (hunk.editorStartLine < line)
                previous = hunk.editorStartLine;
        }
        return forward ? 0 : previous;
    }

    void goToChange(bool forward)
    {
        const int line = adjacentChangeLine(forward);
        if (line > 0)
            gotoLine(line, 0, /*centerLine=*/true);
    }

    void updateChangeNavigationActions()
    {
        if (m_previousChangeAction)
            m_previousChangeAction->setEnabled(adjacentChangeLine(/*forward=*/false) > 0);
        if (m_nextChangeAction)
            m_nextChangeAction->setEnabled(adjacentChangeLine(/*forward=*/true) > 0);
    }

    // The editor side lines the view's selection covers, <-1, -1> when nothing
    // is selected, which stands for the whole file.
    QPair<int, int> selectedEditorLines(TextEditorWidget *view) const
    {
        const QTextCursor cursor = view->textCursor();
        if (!cursor.hasSelection())
            return {-1, -1};
        QTextDocument *document = view->document();
        int first = document->findBlock(cursor.selectionStart()).blockNumber() + 1;
        int last = document->findBlock(cursor.selectionEnd()).blockNumber() + 1;
        if (view == m_baselineWidget) { // the selection counts baseline lines
            first = baselineLineToEditor(m_model, first);
            last = baselineLineToEditor(m_model, last);
        }
        return {first, last};
    }

    // The editor side line of the cursor. For the baseline view that is the
    // line it pairs with, or for a line inside a hunk the hunk's first line.
    QPair<int, int> changeLines(TextEditorWidget *view, const QTextCursor &cursor) const
    {
        int line = cursor.blockNumber() + 1;
        if (view == m_baselineWidget)
            line = baselineLineToEditorPosition(m_model, line);
        return {line, line};
    }

    // The hunk with a stage and revert control that the cursor is in.
    std::optional<InlineDiffChunk> actionableHunkAt(TextEditorWidget *view,
                                                    const QTextCursor &cursor) const
    {
        const int line = changeLines(view, cursor).first;
        for (const InlineDiffChunk &hunk : m_actionableHunks) {
            if (hunk.editorStartLine <= line
                && line < hunk.editorStartLine + qMax(hunk.editorLineCount, 1)) {
                return hunk;
            }
        }
        return std::nullopt;
    }

    void sendChunkToCodePaster(const QPair<int, int> &lines)
    {
        auto pasteService = ExtensionSystem::PluginManager::getObject<CodePaster::Service>();
        QTC_ASSERT(pasteService, return);
        const QString patch = patchForLines(lines.first, lines.second);
        if (!patch.isEmpty())
            pasteService->postText(patch, Constants::DIFF_EDITOR_MIMETYPE);
    }

    // Whether the cursor is on a line that a change touches, as opposed to
    // unchanged context.
    bool isInChange(TextEditorWidget *view, const QTextCursor &cursor) const
    {
        if (!m_model.computed)
            return false;
        const int line = cursor.blockNumber() + 1;
        // a pure removal has no editor line of its own: the line its ghost
        // rows are shown above is unchanged context
        const bool isBaseline = view == m_baselineWidget;
        for (const InlineDiffChunk &hunk : m_model.hunks) {
            const int first = isBaseline ? hunk.baselineStartLine : hunk.editorStartLine;
            const int count = isBaseline ? int(hunk.baselineLines.size())
                                         : hunk.editorLineCount;
            if (line >= first && line < first + count)
                return true;
        }
        return false;
    }

    bool hasChangeInLines(const QPair<int, int> &lines) const
    {
        if (!m_model.computed || m_model.hunks.isEmpty())
            return false;
        if (lines.first < 0)
            return true; // no selection: the whole file
        for (const InlineDiffChunk &hunk : m_model.hunks) {
            const int first = hunk.editorStartLine;
            const int last = first + qMax(hunk.editorLineCount, 1) - 1;
            if (first <= lines.second && lines.first <= last)
                return true;
        }
        return false;
    }

    // Puts a unified diff of the changes on the clipboard: those of the selected
    // lines, or all of them when nothing is selected.
    void copyAsPatch(TextEditorWidget *view)
    {
        QTC_ASSERT(view, return);
        const QPair<int, int> lines = selectedEditorLines(view);
        const QString patch = patchForLines(lines.first, lines.second);
        // the enabled state is decided on the hunks, the patch is built from
        // the context data, so the two can disagree
        if (patch.isEmpty())
            return;
        Utils::setClipboardAndSelection(patch);
    }

    // The name to put into the patch header: relative to the repository, so that
    // the patch applies from there.
    QString patchFileName() const
    {
        const Utils::FilePath filePath = m_source->filePath();
        if (!filePath.isEmpty()) {
            const Utils::FilePath &directory = m_baseline.contextDirectory;
            if (!directory.isEmpty() && filePath.isChildOf(directory))
                return filePath.relativeChildPath(directory).path();
            return filePath.fileName();
        }
        // a read only snapshot has no file of its own, so the baseline names it
        if (!m_baseline.sourceFileName.isEmpty())
            return m_baseline.sourceFileName;
        // failing that, the title: the file name plus a qualifier in brackets,
        // e.g. "main.cpp (Staged)"
        QString title = m_document->title();
        if (title.endsWith(')')) {
            const int bracket = title.lastIndexOf(" (");
            if (bracket > 0)
                title.truncate(bracket);
        }
        return title;
    }

    // A unified diff of the hunks overlapping the given editor lines, with the
    // toolbar's amount of context around them. A line of -1 means all hunks.
    QString patchForLines(int firstLine, int lastLine) const
    {
        if (!m_model.computed || m_model.chunk.rows.isEmpty())
            return {};
        const int contextLines = Core::ICore::settings()
                                     ->value(Constants::CONTEXT_LINES_KEY, kDefaultContextLines)
                                     .toInt();
        const FileData fileData = DiffUtils::calculateContextData(m_model.chunk, contextLines);
        // the editor side line range each chunk covers, to match it against the
        // selection; a chunk of context only lines produces no patch text
        QList<ChunkData> chunks;
        bool lastChunkIncluded = false;
        for (const ChunkData &chunk : fileData.chunks) {
            if (chunk.contextChunk)
                continue;
            if (firstLine > 0) {
                int lineCount = 0;
                for (const RowData &row : chunk.rows) {
                    if (row.line[RightSide].textLineType == TextLineData::TextLine)
                        ++lineCount;
                }
                const int start = chunk.startingLineNumber[RightSide] + 1;
                const int end = start + qMax(lineCount - 1, 0);
                if (end < firstLine || start > lastLine)
                    continue;
            }
            chunks.append(chunk);
            lastChunkIncluded = &chunk == &fileData.chunks.back();
        }
        if (chunks.isEmpty())
            return {};

        QString hunks;
        for (int i = 0; i < chunks.size(); ++i) {
            const bool lastChunk = i == chunks.size() - 1 && lastChunkIncluded
                                   && fileData.lastChunkAtTheEndOfFile;
            hunks += DiffUtils::makePatch(chunks.at(i), lastChunk);
        }
        if (hunks.isEmpty())
            return {};
        const QString fileName = patchFileName();
        return "--- a/" + fileName + "\n+++ b/" + fileName + "\n" + hunks;
    }

    void fetchBaseline()
    {
        const int requestId = ++m_baselineRequestId;
        m_baseline.fetchText([guard = QPointer<InlineDiffEditor>(this),
                              requestId](const Result<QString> &result) {
            if (!guard || guard->m_baselineRequestId != requestId)
                return;
            const Utils::Id infoId("DiffEditor.InlineDiff.BaselineError");
            guard->m_document->infoBar()->removeInfo(infoId);
            if (result) {
                QString text = *result;
                text.replace("\r\n", "\n");
                guard->m_baselineText = text;
                guard->updateBaselineDocument();
                guard->startUpdate();
            } else {
                // an empty diff would wrongly suggest that there are no
                // differences, so say why there is nothing to show
                guard->m_document->infoBar()->addInfo(Utils::InfoBarEntry(
                    infoId,
                    Tr::tr("The diff baseline is not available: %1")
                        .arg(result.error().trimmed())));
                guard->m_baselineText.reset();
                guard->updateBaselineDocument();
                guard->applyModel({});
            }
        });
    }

    void ensureBaselineView()
    {
        if (m_baselineWidget)
            return;
        m_savedBaselineNavigationState.clear();
        m_baselineDocument = TextDocumentPtr(new TextEditor::TextDocument);
        m_baselineDocument->setMimeType(m_source->mimeType());
        m_baselineWidget = new InlineDiffTextEditorWidget;
        m_baselineWidget->setMergeConflictResolutionEnabled(false);
        m_baselineWidget->setTextDocument(m_baselineDocument);
        m_baselineWidget->setReadOnly(true);
        m_baselineWidget->setupGenericHighlighter();
        m_baselineDocument->resetSyntaxHighlighter([] { return new SyntaxHighlighter; });
        m_baselineWidget->setMarginSource(m_diffWidget);
        m_diffWidget->setMarginSettingsHandler([this] {
            if (m_baselineWidget)
                m_baselineWidget->syncMarginSettings();
        });
        m_baselineDecorator = new InlineDiffDecorator(m_baselineWidget,
                                                      InlineDiffDecorator::DiffSide::Baseline);
        setupContextMenu(m_baselineWidget);
        connectNavigationHistory(m_baselineWidget);
        m_splitter->insertWidget(0, m_baselineWidget);
        m_viewToolBars->addWidget(m_baselineWidget->toolBarWidget());
        m_baselineWidget->setFocusInHandler([this] { viewFocused(m_baselineWidget); });
        updateBaselineDocument();
        if (m_baseline.setupBaselineView)
            m_baseline.setupBaselineView(m_baselineWidget);

        // The aligner keeps both sides at the same pixel height per row, and
        // the vertical scroll bars work on pixel offsets, so mirroring the
        // values keeps the views aligned. Only mirror while side by side: the
        // hidden baseline view of the inline mode has a smaller range and
        // would bounce back a clamped value.
        m_aligner = new SideBySideAligner(m_baselineWidget, m_diffWidget, m_baselineWidget);
        const auto syncScrollBars = [this](TextEditorWidget *from, TextEditorWidget *to) {
            connect(from->verticalScrollBar(), &QAbstractSlider::valueChanged,
                    to->verticalScrollBar(), [this, to](int value) {
                if (m_viewMode == InlineDiffViewMode::SideBySide)
                    to->verticalScrollBar()->setValue(value);
            });
        };
        syncScrollBars(m_baselineWidget, m_diffWidget);
        syncScrollBars(m_diffWidget, m_baselineWidget);
    }

    void updateBaselineDocument()
    {
        if (!m_baselineWidget)
            return;
        const QString text = m_baselineText.value_or(QString());
        if (m_baselineDocument->plainText() != text) {
            m_updatingBaselineDocument = true;
            m_baselineDocument->document()->setPlainText(text);
            m_updatingBaselineDocument = false;
        }
    }

    void startUpdate()
    {
        if (!m_baselineText)
            return; // still fetching, an update is started once the baseline arrived
        m_updateTimer.stop();

        const QString editorText = m_source->plainText();
        if (m_baselineText->size() > maxInlineDiffTextSize
            || editorText.size() > maxInlineDiffTextSize) {
            applyModel({});
            return;
        }

        using namespace QtTaskTree;
        const auto onSetup = [baselineText = *m_baselineText, editorText,
                              ignoreWhitespace = m_ignoreWhitespace, algorithm = m_diffAlgorithm]
            (Async<InlineDiffRenderModel> &async) {
            async.setConcurrentCallData(computeRenderModel, baselineText, editorText,
                                        ignoreWhitespace, algorithm);
        };
        const auto onDone = [this](const Async<InlineDiffRenderModel> &async) {
            applyModel(async.isResultAvailable() ? async.result() : InlineDiffRenderModel());
        };
        m_taskTreeRunner.start(
            {AsyncTask<InlineDiffRenderModel>(onSetup, onDone, CallDoneFlag::OnSuccess)});
    }

    void applyModel(const InlineDiffRenderModel &model)
    {
        m_model = model;
        applyDecorations();
        if (m_jumpToFirstChange && model.computed) {
            // only the first result of a target counts, later ones come from
            // editing the file and must leave the cursor where it is
            m_jumpToFirstChange = false;
            if (!model.hunks.isEmpty()) {
                m_diffWidget->gotoLine(
                    model.hunks.first().editorStartLine,
                    0,
                    /*centerLine=*/true);
            }
        }
        if (m_centerOnNextModel) {
            m_centerOnNextModel = false;
            m_diffWidget->centerCursor();
        }
    }

    void applyDecorations()
    {
        if (!m_decorator)
            return;
        if (m_viewMode == InlineDiffViewMode::Inline) {
            m_decorator->apply(m_model.ghosts, m_model.changes);
            if (m_baselineDecorator)
                m_baselineDecorator->clear();
            if (m_aligner)
                m_aligner->clear();
        } else {
            // the per-row height alignment of the two views is handled by the
            // aligner; the decorators only add the change highlights
            m_decorator->apply({}, m_model.changes);
            if (m_baselineDecorator)
                m_baselineDecorator->apply({}, m_model.baselineChanges);
            if (m_aligner)
                m_aligner->update(m_model.hunks);
        }
        updateHunkControls();
        updateChangeNavigationActions();
        // the collapser runs last so its placeholder rows sit above any ghost
        // rows the decorator prepended on the same anchor line; in the side by
        // side view it also collapses the baseline so the aligner stays in sync
        if (m_collapseController) {
            TextEditorWidget *baseline = m_viewMode == InlineDiffViewMode::SideBySide
                                             ? m_baselineWidget.data()
                                             : nullptr;
            m_collapseController->update(m_model, baseline);
        }
    }

    static bool hunkIsActionable(const InlineDiffChunk &hunk, const InlineDiffLineRanges &ranges)
    {
        const int first = hunk.editorStartLine;
        const int last = first + qMax(hunk.editorLineCount, 1) - 1;
        for (const auto &range : ranges) {
            if (range.first <= last && first <= range.second)
                return true;
        }
        return false;
    }

    void updateHunkControls()
    {
        if (!m_hunkControls)
            return;
        // bump the id first so an actionable-lines callback still in flight from
        // an earlier recompute is discarded
        const int requestId = ++m_actionableRequestId;
        if (m_baseline.fetchActionableLines && !m_model.hunks.isEmpty()) {
            m_actionableHunks.clear();
            m_hunkControls->setHunks({}, {}, {});
            m_baseline.fetchActionableLines(
                m_source->plainText(),
                [guard = QPointer<InlineDiffEditor>(this),
                 requestId](const InlineDiffLineRanges &ranges) {
                    if (!guard || guard->m_actionableRequestId != requestId)
                        return;
                    QList<InlineDiffChunk> actionable;
                    for (const InlineDiffChunk &hunk : std::as_const(guard->m_model.hunks)) {
                        if (hunkIsActionable(hunk, ranges))
                            actionable.append(hunk);
                    }
                    guard->applyHunkControls(actionable);
                });
        } else {
            applyHunkControls(m_model.hunks);
        }
    }

    void applyHunkControls(const QList<InlineDiffChunk> &hunks)
    {
        if (!m_hunkControls)
            return;
        m_actionableHunks = hunks;
        // both actions force a recompute, which rebuilds the controls even
        // when the action itself did not change anything
        HunkControls::HunkAction stage;
        if (m_baseline.stageHunk)
            stage = [this](const InlineDiffChunk &hunk) { stageChunk(hunk); };
        const auto revert = [this](const InlineDiffChunk &hunk) { revertChunk(hunk); };
        m_hunkControls->setHunks(hunks, stage, revert);
    }

    // The chunk actions of the controls and of the context menu.
    void stageChunk(const InlineDiffChunk &hunk)
    {
        invalidateHunkActions();
        m_baseline.stageHunk(hunk, m_source->plainText());
        m_updateTimer.start();
    }

    void revertChunk(const InlineDiffChunk &hunk)
    {
        invalidateHunkActions();
        revertHunk(hunk);
        m_updateTimer.start();
    }

    // The hunks' line numbers are stale from an edit or a chunk action on
    // until the diff is recomputed, so nothing may act on them meanwhile.
    void invalidateHunkActions()
    {
        m_actionableHunks.clear();
        // an actionable-lines callback still in flight carries the old hunks
        ++m_actionableRequestId;
        if (m_hunkControls)
            m_hunkControls->invalidate();
    }

    void revertHunk(const InlineDiffChunk &hunk)
    {
        QTextDocument *doc = m_source->document();
        // hunks at the end of the file implicitly cover the trailing newline
        // state, which has no visible line of its own
        const bool touchesEnd = hunk.editorStartLine + qMax(hunk.editorLineCount, 1) - 1
                                >= doc->blockCount();
        QTextCursor cursor(doc);
        cursor.beginEditBlock();
        if (hunk.editorLineCount > 0) {
            replaceLines(doc, hunk.editorStartLine,
                         hunk.editorStartLine + hunk.editorLineCount - 1,
                         hunk.baselineLines);
        } else if (!hunk.baselineLines.isEmpty()) {
            // pure removal: re-insert the baseline lines above the anchor
            const QString replacement = hunk.baselineLines.join('\n');
            if (hunk.editorStartLine > doc->blockCount()) {
                cursor.movePosition(QTextCursor::End);
                cursor.insertText('\n' + replacement);
            } else {
                const QTextBlock block = doc->findBlockByNumber(hunk.editorStartLine - 1);
                QTC_ASSERT(block.isValid(), cursor.endEditBlock(); return);
                cursor.setPosition(block.position());
                cursor.insertText(replacement + '\n');
            }
        }
        if (touchesEnd)
            alignTrailingNewline(doc);
        cursor.endEditBlock();
    }

    // makes reverts of hunks at the end of the file converge on the
    // baseline's trailing newline state
    void alignTrailingNewline(QTextDocument *doc)
    {
        const bool docEndsWithNewline = doc->blockCount() > 1
                                        && doc->lastBlock().text().isEmpty();
        if (docEndsWithNewline == m_model.baselineEndsWithNewline)
            return;
        QTextCursor cursor(doc);
        cursor.movePosition(QTextCursor::End);
        if (m_model.baselineEndsWithNewline) {
            cursor.insertText("\n");
        } else if (cursor.position() > 0) {
            cursor.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        }
    }

    const TextDocumentPtr m_source;
    InlineDiffDocument *m_document = nullptr;
    QPointer<QSplitter> m_splitter;
    QPointer<InlineDiffTextEditorWidget> m_diffWidget;
    QPointer<InlineDiffDecorator> m_decorator;
    QPointer<CollapseController> m_collapseController;
    QPointer<HunkControls> m_hunkControls;
    QPointer<InlineDiffTextEditorWidget> m_baselineWidget;
    QPointer<InlineDiffDecorator> m_baselineDecorator;
    QPointer<SideBySideAligner> m_aligner;
    TextDocumentPtr m_baselineDocument;
    QPointer<Utils::StyledBar> m_toolBar;
    QStackedWidget *m_viewToolBars = nullptr;
    QAction *m_viewSwitcherAction = nullptr;
    QAction *m_previousChangeAction = nullptr;
    QAction *m_nextChangeAction = nullptr;
    QAction *m_collapseAction = nullptr;
    QAction *m_whitespaceAction = nullptr;
    QComboBox *m_diffAlgorithmComboBox = nullptr;
    QAction *m_reloadAction = nullptr;
    QList<InlineDiffChunk> m_actionableHunks;
    QAction *m_signsAction = nullptr;
    bool m_ignoreWhitespace = false;
    Differ::DiffAlgorithm m_diffAlgorithm = Differ::Histogram;
    InlineDiffViewMode m_viewMode = InlineDiffViewMode::Inline;
    bool m_centerOnNextModel = false;
    bool m_jumpToFirstChange = false;
    QByteArray m_savedEditorNavigationState;
    QByteArray m_savedBaselineNavigationState;
    QByteArray m_enteredSideState;
    bool m_sideSwitchClickInProgress = false;
    bool m_updatingBaselineDocument = false;
    InlineDiffBaseline m_baseline;
    std::optional<QString> m_baselineText;
    InlineDiffRenderModel m_model;
    QTimer m_updateTimer;
    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;
    int m_baselineRequestId = 0;
    int m_actionableRequestId = 0;
};

} // anonymous namespace

Core::IEditor *openInlineDiffEditor(const TextDocumentPtr &sourceDocument,
                                    const InlineDiffBaseline &baseline,
                                    const QString &title,
                                    bool readOnlySource)
{
    QTC_ASSERT(sourceDocument, return nullptr);
    QTC_ASSERT(baseline.isValid(), return nullptr);
    if (sourceDocument->document()->characterCount() > maxInlineDiffTextSize)
        return nullptr; // too large for live diffing, let the caller fall back
    if (InlineDiffEditor *editor = editorRegistry().value(sourceDocument.data())) {
        editor->setBaseline(baseline, title);
        EditorManager::activateEditor(editor);
        return editor;
    }
    auto editor = new InlineDiffEditor(sourceDocument, baseline, title, readOnlySource);
    EditorManager::addEditor(editor);
    return editor;
}

static InlineDiffEditor *inlineDiffEditor(Core::IEditor *editor)
{
    for (InlineDiffEditor *candidate : std::as_const(editorRegistry())) {
        if (candidate == editor)
            return candidate;
    }
    return nullptr;
}

TextEditorWidget *inlineDiffEditorWidget(Core::IEditor *editor)
{
    if (InlineDiffEditor *diffEditor = inlineDiffEditor(editor))
        return diffEditor->editorWidget();
    return nullptr;
}

void setInlineDiffViewMode(Core::IEditor *editor, InlineDiffViewMode mode)
{
    if (InlineDiffEditor *diffEditor = inlineDiffEditor(editor))
        diffEditor->setViewMode(mode);
}

InlineDiffViewMode inlineDiffViewMode(Core::IEditor *editor)
{
    if (InlineDiffEditor *diffEditor = inlineDiffEditor(editor))
        return diffEditor->viewMode();
    return InlineDiffViewMode::Inline;
}

void fillInlineDiffContextMenu(Core::IEditor *editor,
                               TextEditorWidget *view,
                               QMenu *menu,
                               const QTextCursor &cursor)
{
    if (InlineDiffEditor *diffEditor = inlineDiffEditor(editor))
        diffEditor->fillContextMenu(view, menu, cursor);
}

} // namespace DiffEditor
