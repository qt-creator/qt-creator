// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "plaintextedit.h"
#include "../id.h"

#pragma once

#include <functional>

namespace Utils {

inline constexpr int FULL_LINE_HIGHLIGHT_FORMAT_PROPERTY_ID = QTextFormat::UserProperty + 43;
inline constexpr int INLINE_DIFF_FORMAT_PROPERTY_ID = QTextFormat::UserProperty + 44;
inline constexpr int MERGE_CONFLICT_SECTION_PROPERTY_ID = QTextFormat::UserProperty + 45;
inline constexpr int INLINE_DIFF_SIGN_PROPERTY_ID = QTextFormat::UserProperty + 46;
// A block that has a format range carrying this property is drawn without the
// colors of its formats - its syntax highlighting - and with its text in the
// QColor that is the property's value, like code disabled by the preprocessor.
inline constexpr int SUPPRESS_COLORS_FORMAT_PROPERTY_ID = QTextFormat::UserProperty + 47;
inline constexpr int MERGE_CONFLICT_WORD_PROPERTY_ID = QTextFormat::UserProperty + 48;
// Marks the letter spacing format ranges that reserve the room for inlay hints
// in a block's layout.
inline constexpr int INLAY_HINT_FORMAT_PROPERTY_ID = QTextFormat::UserProperty + 49;

QTCREATOR_UTILS_EXPORT qreal inlayHintRoom(
    const QTextLayout &layout, const QTextLine &line, int position);
QTCREATOR_UTILS_EXPORT int xToCursor(
    const QTextLayout &layout,
    const QTextLine &line,
    qreal x,
    QTextLine::CursorPosition cursorPosition = QTextLine::CursorBetweenCharacters);

using FormatRanges = QList<QTextLayout::FormatRange>;

class QTCREATOR_UTILS_EXPORT LayoutItem
{
public:
    LayoutItem() = default;
    explicit LayoutItem(const Id &category);
    virtual ~LayoutItem() = default;

    virtual qreal height() { return 0.0; }
    virtual qreal width() const { return 0.0; }
    virtual void ensureLayouted(QTextDocument *doc, const QFontMetrics & fm, qreal availableWidth);
    virtual void paintBackground(QPainter *p,const QPointF &pos,const QRectF &clip = {});
    virtual void paintItem(
        QPainter *p,
        const QPointF &pos,
        const FormatRanges &selections = {},
        const QRectF &clip = {});
    virtual void clear() {}

    Id category() const { return m_category; }

private:
    Id m_category;
};

using LayoutItems = std::list<std::unique_ptr<LayoutItem>>;

class QTCREATOR_UTILS_EXPORT TextLayoutItem : public LayoutItem
{
public:
    TextLayoutItem() = default;
    TextLayoutItem(std::unique_ptr<QTextLayout> &&layout, const Id &category);

    qreal height() override;
    qreal width() const override;
    void ensureLayouted(QTextDocument *doc, const QFontMetrics & fm, qreal availableWidth) override;
    void paintBackground(QPainter *p,const QPointF &pos,const QRectF &clip = {}) override;
    void paintItem(
        QPainter *p,
        const QPointF &pos,
        const FormatRanges &selections = {},
        const QRectF &clip = {}) override;
    void clear() override;

    QTextLayout* layout();

    void setSelections(const FormatRanges &selections);
    FormatRanges selections() const;

private:
    std::unique_ptr<QTextLayout> m_textLayout;
    FormatRanges m_selections;
};

class QTCREATOR_UTILS_EXPORT EmptyLayoutItem : public LayoutItem
{
public:
    EmptyLayoutItem() = default;
    EmptyLayoutItem(qreal height, const Id &category = {});

    void setBackground(const QBrush &background) { m_background = background; }

    qreal height() override;
    void paintBackground(QPainter *p,const QPointF &pos,const QRectF &clip = {}) override;
    void paintItem(
        QPainter *p,
        const QPointF &pos,
        const FormatRanges &selections = {},
        const QRectF &clip = {}) override;

private:
    qreal m_height = 0.0;
    QBrush m_background;
};

class QTCREATOR_UTILS_EXPORT TextEditorLayout : public PlainTextDocumentLayout
{
public:
    TextEditorLayout(PlainTextDocumentLayout *docLayout);
    ~TextEditorLayout() override;

    void resetBlockSize(const QTextBlock &block);

    void paintBlock(
        const QTextBlock &block,
        QPainter *p,
        const QPointF &pos,
        const FormatRanges &selections = {},
        const QRectF &clipRect = {});
    void paintBackground(const QTextBlock &block, QPainter *p, const QPointF &pos,const QRectF &clip = {});

    QTextLayout *blockLayout(const QTextBlock &block) const override;
    // like blockLayout(), but does not create a layout for the block
    QTextLayout *existingBlockLayout(const QTextBlock &block) const;
    void clearBlockLayout(QTextBlock &block) const override;
    void clearBlockLayout(
        QTextBlock &start, QTextBlock &end, bool &blockVisibilityChanged) const override;
    void relayout() override;
    int additionalBlockHeight(const QTextBlock &block, bool includeEmbeddedWidgetsHeight) const override;
    QRectF replacementBlockBoundingRect(const QTextBlock &block) const override;
    int lineSpacing() const override;
    int relativeLineSpacing() const override;

    int mainLayoutOffset(const QTextBlock &block) const;

    using CursorOffset = std::function<qreal(const QTextBlock &block, int positionInBlock)>;
    void setCursorOffset(const CursorOffset &cursorOffset);
    qreal cursorOffset(const QTextBlock &block, int positionInBlock) const;

    void prependLayoutItem(const QTextBlock &block, std::unique_ptr<LayoutItem> &&layoutItem);
    void appendLayoutItem(const QTextBlock &block, std::unique_ptr<LayoutItem> &&layoutItem);

    void prependAdditionalLayouts(
        const QTextBlock &block, const QList<QTextLayout *> &layouts, const Id id = {});
    void appendAdditionalLayouts(
        const QTextBlock &block, const QList<QTextLayout *> &layouts, const Id id = {});
    int removeLayoutItems(const QTextBlock &block, const Id id = {});
    int removeAllLayoutItems(const Id id);
    // Adds format ranges shown on top of the block's document formats (e.g.
    // the inline diff line highlights). They are kept separate from the
    // document formats so a document change only re-merges them, and are
    // removed again via removeMainLayoutFormatsWithProperty().
    // Adds format ranges shown on top of the document's own. They are kept in a
    // cache whose only eviction path is removeMainLayoutFormatsWithProperty(),
    // so every range must carry a property the caller later sweeps by -
    // anything else stays for the lifetime of this layout.
    void addBlockEditorFormats(const QTextBlock &block, const FormatRanges &formats);

    // Block relative highlight ranges drawn as selections on top of the block's
    // text (e.g. the inline diff character highlights). A selection background
    // fills the range continuously, so - unlike a format range - it keeps the
    // whitespace inside the range highlighted even when an overlapping document
    // format (e.g. a comment) covers it. Cleared via clearSelectionHighlights().
    void setBlockSelectionHighlights(const QTextBlock &block, const FormatRanges &ranges);
    FormatRanges blockSelectionHighlights(const QTextBlock &block) const;
    int clearSelectionHighlights();
    // Removes format ranges whose format carries the given boolean property
    // from all main block layouts, including layout data whose fragment index
    // currently has no block (freed indexes are recycled, so per-block
    // removal via stale anchors is not reliable). Returns the number of
    // removed ranges.
    int removeMainLayoutFormatsWithProperty(int propertyId);
    bool blockHasAdditionalLayouts(const QTextBlock &block) const override;

    const QList<LayoutItem *> layoutItems(const QTextBlock &block) const;
    const QList<LayoutItem *> layoutItemsForCategory(const QTextBlock &block, const Id id) const;

    void documentChanged(int from, int charsRemoved, int charsAdded) override;

    int blockLineCount(const QTextBlock &block) const override;
    void setBlockLineCount(QTextBlock &block, int lineCount) const override;

    // Per-widget "hidden" blocks: unlike QTextBlock::setVisible(), which is a
    // document level flag shared by every view, this hides a block in this
    // widget's layout only, so a document shared with other editors keeps
    // showing it. A hidden block reports zero height and zero line count here
    // and is skipped in this widget's paint, scroll and navigation. Used by
    // the inline diff editor to collapse unchanged lines.
    void setBlockVisibleInEditor(const QTextBlock &block, bool visible);
    bool isBlockVisibleInEditor(const QTextBlock &block) const;
    bool hasEditorHiddenBlocks() const;
    void clearEditorHiddenBlocks();

    QRectF blockBoundingRect(const QTextBlock &block) const override;

    int offsetForBlock(const QTextBlock &block) const;
    void setBlockLayedOut(const QTextBlock &block) const override;
    bool blockLayoutValid(int index) const;

    int lineCount() const override;
    int firstLineNumberOf(const QTextBlock &block) const override;
    int offsetForLine(int line) const;
    int lineForOffset(int offset) const;

    int documentPixelHeight() const;

    QTextBlock findBlockByLineNumber(int lineNumber) const override;

    bool moveCursorImpl(
        QTextCursor &cursor,
        QTextCursor::MoveOperation operation,
        QTextCursor::MoveMode mode = QTextCursor::MoveAnchor) const;

    bool moveCursor(
        QTextCursor &cursor,
        QTextCursor::MoveOperation operation,
        QTextCursor::MoveMode mode = QTextCursor::MoveAnchor,
        int steps = 1) const override;

    qreal blockWidth(const QTextBlock &block) override;

private:
    class TextEditorLayoutPrivate;
    TextEditorLayoutPrivate *d;
};

} // namespace Utils
