// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "texteditorlayout.h"

#include "../algorithm.h"
#include "../qtcassert.h"

#include <QGlyphRun>
#include <QPainter>
#include <QRawFont>

namespace Utils {

const char MAIN_LAYOUT_CATEGORY[] = "TextEditorLayout.MainLayout";

/*!
    Returns the width of the room for inlay hints that widens the character at
    \a position in \a line of \a layout, or 0 if it reserves none.

    The width is measured in \a layout itself, which scales the letter spacing
    reserving the room to the DPI of its paint device.
*/
qreal inlayHintRoom(const QTextLayout &layout, const QTextLine &line, int position)
{
    const bool reservesRoom
        = Utils::anyOf(layout.formats(), [position](const QTextLayout::FormatRange &range) {
              return range.start == position
                     && range.format.boolProperty(INLAY_HINT_FORMAT_PROPERTY_ID);
          });
    if (!reservesRoom)
        return 0;
    qreal glyphAdvance = 0;
    for (const QGlyphRun &run : layout.glyphRuns(position, 1)) {
        const QList<QPointF> advances = run.rawFont().advancesForGlyphIndexes(run.glyphIndexes());
        for (const QPointF &advance : advances)
            glyphAdvance += advance.x();
    }
    return qMax(0.0, line.cursorToX(position + 1) - line.cursorToX(position) - glyphAdvance);
}

/*!
    Returns the cursor position in \a line of \a layout for the x coordinate
    \a x, like QTextLine::xToCursor() does for \a cursorPosition.

    The room for inlay hints widens the character in front of them. Where
    QTextLine::xToCursor() takes that room for part of the character, this
    function only takes the visible glyph, so that \a x on the room or behind
    the glyph yields the position after it.
*/
int xToCursor(
    const QTextLayout &layout,
    const QTextLine &line,
    qreal x,
    QTextLine::CursorPosition cursorPosition)
{
    int position = line.xToCursor(x, cursorPosition);
    if (position >= line.textStart() + line.textLength())
        return position;
    const qreal room = inlayHintRoom(layout, line, position);
    if (room <= 0)
        return position;
    const qreal glyphStart = line.cursorToX(position);
    const qreal glyphEnd = line.cursorToX(position + 1) - room;
    const qreal threshold = cursorPosition == QTextLine::CursorBetweenCharacters
                                ? (glyphStart + glyphEnd) / 2
                                : glyphEnd;
    if (x > threshold)
        ++position;
    return position;
}

struct LayoutData
{
    LayoutData() = default;

    LayoutData(const LayoutData &) = delete;
    LayoutData &operator=(const LayoutData &) = delete;

    LayoutData(LayoutData &&other) = default;
    LayoutData &operator=(LayoutData &&other) = default;

    std::unique_ptr<LayoutItems> layoutItems = std::make_unique<LayoutItems>();
    LayoutItems::iterator mainLayoutIterator = layoutItems->end();
    int lineCount = 1;
    bool layedOut = false;
    bool editorHidden = false; // hidden in this widget's layout only
    // format ranges added on top of the document's own formats (e.g. the
    // inline diff line highlights), kept separately so a document change only
    // has to re-concatenate them with the fresh document formats instead of
    // tagging and filtering every format range on every change
    FormatRanges editorFormats;
    // block relative highlight ranges drawn as selections on top of the text
    // (e.g. the inline diff character highlights). Unlike a format range, a
    // selection background fills the whole range continuously, so it is not
    // affected by an overlapping document format (e.g. a comment) that would
    // otherwise leave the whitespace between words unhighlighted
    FormatRanges selectionHighlights;

    QTextLayout *mainLayout() const
    {
        if (mainLayoutIterator == layoutItems->end())
            return nullptr;
        if (auto mainLayoutItem = dynamic_cast<TextLayoutItem *>(mainLayoutIterator->get()))
            return mainLayoutItem->layout();
        return nullptr;
    }

    void clearLayout()
    {
        for (auto &item : *layoutItems)
            item->clear();
        lineCount = 1;
        layedOut = false;
    }
};

struct OffsetData
{
    int offset = -1;
    int firstLine = -1;
};

class TextEditorLayout::TextEditorLayoutPrivate
{
public:
    LayoutData &layoutData(int index)
    {
        if (m_layoutData.size() <= std::vector<LayoutData>::size_type(index))
            m_layoutData.resize(std::vector<LayoutData>::size_type(index) + 1);
        return m_layoutData[index];
    }

    void resetOffsetCache(int blockNumber)
    {
        if (m_offsetCache.size() > std::vector<OffsetData>::size_type(blockNumber))
            m_offsetCache.resize(blockNumber);
    }

    void resizeOffsetCache(int blockNumber)
    {
        if (m_offsetCache.size() <= std::vector<OffsetData>::size_type(blockNumber))
            m_offsetCache.resize(blockNumber + 1);
    }

    int effectiveLineCount(int index)
    {
        const LayoutData &data = layoutData(index);
        return data.editorHidden ? 0 : data.lineCount;
    }

    std::vector<LayoutData> m_layoutData;
    std::vector<OffsetData> m_offsetCache;
    bool updatingFormats = false;
    int m_editorHiddenCount = 0; // number of blocks hidden in this layout only
    TextEditorLayout::CursorOffset m_cursorOffset;
};

TextEditorLayout::TextEditorLayout(PlainTextDocumentLayout *docLayout)
    : PlainTextDocumentLayout(docLayout->document())
    , d(new TextEditorLayoutPrivate)
{
    connect(
        docLayout,
        &PlainTextDocumentLayout::documentContentsChanged,
        this,
        &TextEditorLayout::documentChanged);
    connect(
        docLayout,
        &PlainTextDocumentLayout::blockSizeChanged,
        this,
        &TextEditorLayout::resetBlockSize);
    connect(
        this,
        &PlainTextDocumentLayout::blockSizeChanged,
        this,
        &TextEditorLayout::resetBlockSize);
    connect(
        docLayout,
        &PlainTextDocumentLayout::documentSizeChanged,
        this,
        &TextEditorLayout::documentSizeChanged);
    connect(docLayout, &PlainTextDocumentLayout::update, this, &TextEditorLayout::update);
}

TextEditorLayout::~TextEditorLayout()
{
    delete d;
}

void TextEditorLayout::resetBlockSize(const QTextBlock &block)
{
    const int blockNumber = block.blockNumber();

    int lineCount = 0;
    LayoutData &data = d->layoutData(block.fragmentIndex());
    if (block.isVisible()) {
        if (auto mainLayout = data.mainLayout())
            lineCount = mainLayout->lineCount();
        lineCount = std::max(lineCount, 1);
    }
    data.lineCount = lineCount;
    d->resetOffsetCache(blockNumber);
}

void TextEditorLayout::paintBackground(
    const QTextBlock &block, QPainter *p, const QPointF &offset, const QRectF &clip)
{
    QPointF pos = offset;
    for (auto &layoutItem : *d->layoutData(block.fragmentIndex()).layoutItems) {
        layoutItem->paintBackground(p, pos, clip);
        pos.ry() += layoutItem->height();
    }
}

void TextEditorLayout::paintBlock(
    const QTextBlock &block,
    QPainter *painter,
    const QPointF &offset,
    const QList<QTextLayout::FormatRange> &selections,
    const QRectF &clipRect)
{
    QPointF pos = offset;
    LayoutData &data = d->layoutData(block.fragmentIndex());
    // the editor's own highlight selections (e.g. inline diff character
    // highlights) are drawn below the caller's selections, so a real text
    // selection (and other overlays like search results) still paints on top
    const FormatRanges mainSelections
        = data.selectionHighlights.isEmpty() ? selections : data.selectionHighlights + selections;
    const LayoutItems::iterator end = data.layoutItems->end();
    for (auto it = data.layoutItems->begin(); it != end; ++it) {
        // block relative selection offsets are meaningless for additional layout items
        const bool isMainLayout = it == data.mainLayoutIterator;
        (*it)->paintItem(painter, pos, isMainLayout ? mainSelections : FormatRanges(), clipRect);
        pos.ry() += (*it)->height();
    }
}

QTextLayout *TextEditorLayout::blockLayout(const QTextBlock &block) const
{
    LayoutData &data = d->layoutData(block.fragmentIndex());
    QTextLayout *layout = data.mainLayout();
    if (!layout) {
        layout = new QTextLayout(block);
        data.mainLayoutIterator = data.layoutItems->emplace(
            data.layoutItems->begin(),
            std::make_unique<TextLayoutItem>(
                std::unique_ptr<QTextLayout>(layout), MAIN_LAYOUT_CATEGORY));
    }
    return layout;
}

QTextLayout *TextEditorLayout::existingBlockLayout(const QTextBlock &block) const
{
    return d->layoutData(block.fragmentIndex()).mainLayout();
}

void TextEditorLayout::clearBlockLayout(QTextBlock &block) const
{
    d->layoutData(block.fragmentIndex()).clearLayout();
    const int blockNumber = block.blockNumber();
    d->resetOffsetCache(blockNumber);
}

void TextEditorLayout::clearBlockLayout(QTextBlock &start, QTextBlock &end, bool &blockVisibilityChanged) const
{
    for (QTextBlock block = start; block.isValid(); block = block.next()) {
        LayoutData &data = d->layoutData(block.fragmentIndex());
        // the stored count, not the editor-hidden masked one: this tracks the
        // document level visibility, independent of per-widget hiding
        if (block.isVisible()) {
            if (data.lineCount == 0) {
                blockVisibilityChanged = true;
                setBlockLineCount(block, 1);
            }
        } else if (data.lineCount > 0) {
            blockVisibilityChanged = true;
            setBlockLineCount(block, 0);
        }
        data.clearLayout();
        if (block == end)
            break;
    }
    d->resetOffsetCache(start.blockNumber());
}

void TextEditorLayout::relayout()
{
    for (LayoutData &data : d->m_layoutData)
        data.clearLayout();
    d->m_offsetCache.clear();
}

int TextEditorLayout::additionalBlockHeight(
    const QTextBlock &block, bool includeEmbeddedWidgetsHeight) const
{
    int additionalHeight = 0;
    const QFontMetrics fm(block.charFormat().font());
    LayoutItems *layoutItems = d->layoutData(block.fragmentIndex()).layoutItems.get();
    const LayoutItems::iterator end = layoutItems->end();
    for (auto it = layoutItems->begin(); it != end; ++it) {
        if (it == d->layoutData(block.fragmentIndex()).mainLayoutIterator)
            continue; // only collect additional height from additional layoutItems
        (*it)->ensureLayouted(document(), fm, textWidth());
        additionalHeight += (*it)->height();
    }
    auto documentLayout = qobject_cast<PlainTextDocumentLayout *>(document()->documentLayout());
    if (QTC_GUARD(documentLayout))
        additionalHeight
            += documentLayout->additionalBlockHeight(block, includeEmbeddedWidgetsHeight);
    return additionalHeight;
}

QRectF TextEditorLayout::replacementBlockBoundingRect(const QTextBlock &block) const
{
    auto documentLayout = qobject_cast<PlainTextDocumentLayout *>(document()->documentLayout());
    QTC_ASSERT(documentLayout, return {});
    return documentLayout->replacementBlockBoundingRect(block);
}

int TextEditorLayout::lineSpacing() const
{
    auto documentLayout = qobject_cast<PlainTextDocumentLayout *>(document()->documentLayout());
    QTC_ASSERT(documentLayout, return PlainTextDocumentLayout::lineSpacing());
    return documentLayout->lineSpacing();
}

int TextEditorLayout::relativeLineSpacing() const
{
    auto documentLayout = qobject_cast<PlainTextDocumentLayout *>(document()->documentLayout());
    QTC_ASSERT(documentLayout, return PlainTextDocumentLayout::relativeLineSpacing());
    return documentLayout->relativeLineSpacing();
}

int TextEditorLayout::mainLayoutOffset(const QTextBlock &block) const
{
    int offset = 0;
    const LayoutItems *layouts = d->layoutData(block.fragmentIndex()).layoutItems.get();
    auto it = layouts->begin();
    auto end = d->layoutData(block.fragmentIndex()).mainLayoutIterator;
    while (it != end) {
        offset += (*it)->height();
        ++it;
    }
    return offset;
}

/*!
    Sets the function that tells how far left of its position in the layout the
    editor draws a cursor at a position in a block, like in front of the inlay
    hints that follow the text before it.
*/
void TextEditorLayout::setCursorOffset(const CursorOffset &cursorOffset)
{
    d->m_cursorOffset = cursorOffset;
}

/*!
    Returns how far left of its position in the layout a cursor at
    \a positionInBlock in \a block is drawn.
*/
qreal TextEditorLayout::cursorOffset(const QTextBlock &block, int positionInBlock) const
{
    return d->m_cursorOffset ? d->m_cursorOffset(block, positionInBlock) : 0;
}

void TextEditorLayout::prependLayoutItem(
    const QTextBlock &block, std::unique_ptr<LayoutItem> &&layoutItem)
{
    LayoutData &data = d->layoutData(block.fragmentIndex());
    data.layoutItems->emplace(data.layoutItems->begin(), std::move(layoutItem));
    d->resetOffsetCache(block.blockNumber());
}

void TextEditorLayout::appendLayoutItem(
    const QTextBlock &block, std::unique_ptr<LayoutItem> &&layoutItem)
{
    LayoutData &data = d->layoutData(block.fragmentIndex());
    data.layoutItems->emplace_back(std::move(layoutItem));
    d->resetOffsetCache(block.blockNumber());
}

void TextEditorLayout::prependAdditionalLayouts(
    const QTextBlock &block, const QList<QTextLayout *> &layouts, const Id id)
{
    if (layouts.isEmpty())
        return;
    LayoutData &data = d->layoutData(block.fragmentIndex());
    for (auto layout : layouts) {
        QTC_ASSERT(layout, continue);
        data.layoutItems->emplace(
            data.layoutItems->begin(),
            std::make_unique<TextLayoutItem>(std::unique_ptr<QTextLayout>(layout), id));
    }
    d->resetOffsetCache(block.blockNumber());
}

void TextEditorLayout::appendAdditionalLayouts(
    const QTextBlock &block, const QList<QTextLayout *> &layouts, const Id id)
{
    if (layouts.isEmpty())
        return;
    LayoutData &data = d->layoutData(block.fragmentIndex());
    for (auto layout : layouts) {
        QTC_ASSERT(layout, continue);
        data.layoutItems->emplace_back(
            std::make_unique<TextLayoutItem>(std::unique_ptr<QTextLayout>(layout), id));
    }
    d->resetOffsetCache(block.blockNumber());
}

int TextEditorLayout::removeLayoutItems(const QTextBlock &block, const Id id)
{
    LayoutItems *layoutItems = d->layoutData(block.fragmentIndex()).layoutItems.get();
    const size_t removeCount = layoutItems->remove_if(
        [&id](const std::unique_ptr<LayoutItem> &item) { return item->category() == id; });
    if (removeCount > 0)
        d->resetOffsetCache(block.blockNumber());
    return int(removeCount);
}

int TextEditorLayout::removeAllLayoutItems(const Id id)
{
    size_t removeCount = 0;
    for (LayoutData &data : d->m_layoutData) {
        removeCount += data.layoutItems->remove_if(
            [&id](const std::unique_ptr<LayoutItem> &item) { return item->category() == id; });
    }
    if (removeCount > 0)
        d->m_offsetCache.clear();
    return int(removeCount);
}

void TextEditorLayout::addBlockEditorFormats(const QTextBlock &block, const FormatRanges &formats)
{
    if (formats.isEmpty())
        return;
    LayoutData &data = d->layoutData(block.fragmentIndex());
    data.editorFormats += formats;
    // the document formats are re-merged on every document change, so rebuild
    // the main layout from the same pieces here (creating it if needed)
    blockLayout(block)->setFormats(data.editorFormats + block.layout()->formats());
}

void TextEditorLayout::setBlockSelectionHighlights(const QTextBlock &block, const FormatRanges &ranges)
{
    d->layoutData(block.fragmentIndex()).selectionHighlights = ranges;
}

FormatRanges TextEditorLayout::blockSelectionHighlights(const QTextBlock &block) const
{
    return d->layoutData(block.fragmentIndex()).selectionHighlights;
}

int TextEditorLayout::clearSelectionHighlights()
{
    int count = 0;
    for (LayoutData &data : d->m_layoutData) {
        count += int(data.selectionHighlights.size());
        data.selectionHighlights.clear();
    }
    return count;
}

int TextEditorLayout::removeMainLayoutFormatsWithProperty(int propertyId)
{
    const auto hasProperty = [propertyId](const QTextLayout::FormatRange &range) {
        return range.format.boolProperty(propertyId);
    };
    std::vector<bool> isLive(d->m_layoutData.size(), false);
    for (QTextBlock block = document()->firstBlock(); block.isValid(); block = block.next()) {
        const auto index = std::vector<bool>::size_type(block.fragmentIndex());
        if (index < isLive.size())
            isLive[index] = true;
    }
    int removeCount = 0;
    for (std::vector<LayoutData>::size_type index = 0; index < d->m_layoutData.size(); ++index) {
        LayoutData &data = d->m_layoutData[index];
        // keep the cached editor formats in sync with the main layout
        data.editorFormats.removeIf(hasProperty);
        QTextLayout *mainLayout = data.mainLayout();
        if (!mainLayout)
            continue;
        if (!isLive[index]) {
            // the layout still refers to its removed block, which setFormats()
            // would access, so drop it - a block recycling the fragment index
            // gets a fresh one
            const FormatRanges formats = mainLayout->formats();
            removeCount += int(std::count_if(formats.cbegin(), formats.cend(), hasProperty));
            data.layoutItems->erase(data.mainLayoutIterator);
            data.mainLayoutIterator = data.layoutItems->end();
            continue;
        }
        FormatRanges formats = mainLayout->formats();
        const auto removed = formats.removeIf(hasProperty);
        if (removed > 0) {
            mainLayout->setFormats(formats);
            removeCount += int(removed);
        }
    }
    return removeCount;
}

bool TextEditorLayout::blockHasAdditionalLayouts(const QTextBlock &block) const
{
    const auto index = std::vector<LayoutData>::size_type(block.fragmentIndex());
    if (index >= d->m_layoutData.size())
        return false;
    // the main layout is one of the items itself
    return d->m_layoutData[index].layoutItems->size() > 1;
}

const QList<LayoutItem *> TextEditorLayout::layoutItems(const QTextBlock &block) const
{
    return Utils::transform<QList>(
        *d->layoutData(block.fragmentIndex()).layoutItems,
        [](const std::unique_ptr<LayoutItem> &item) -> LayoutItem * { return item.get(); });
}

const QList<LayoutItem *> TextEditorLayout::layoutItemsForCategory(
    const QTextBlock &block, const Id id) const
{
    return Utils::filtered(layoutItems(block), Utils::equal(&LayoutItem::category, id));
}

void TextEditorLayout::documentChanged(int from, int charsRemoved, int charsAdded)
{
    if (d->updatingFormats)
        return;

    QTextDocument *doc = document();
    const int blockCount = doc->blockCount();
    d->m_offsetCache.reserve(blockCount);

    PlainTextDocumentLayout::documentChanged(from, charsRemoved, charsAdded);

    const int to = from + qMax(0, charsAdded);

    QTextBlock block = doc->findBlock(from);
    QTextBlock end = doc->findBlock(to);

    d->updatingFormats = true;
    while (block.isValid()) {
        // the main layout shows the editor formats (e.g. inline diff
        // highlights) on top of the document's own formats; the editor
        // formats are kept in the layout data, so refreshing the document
        // formats is just a concatenation - no per-range tagging or filtering
        const FormatRanges documentFormats = block.layout()->formats();
        LayoutData &data = d->layoutData(block.fragmentIndex());
        if (QTextLayout *mainLayout = data.mainLayout()) {
            mainLayout->setFormats(data.editorFormats + documentFormats);
        } else if (!data.editorFormats.isEmpty() || !documentFormats.isEmpty()) {
            blockLayout(block)->setFormats(data.editorFormats + documentFormats);
        }
        if (block == end)
            break;
        block = block.next();
    }
    d->updatingFormats = false;
}

int TextEditorLayout::blockLineCount(const QTextBlock &block) const
{
    return d->effectiveLineCount(block.fragmentIndex());
}

void TextEditorLayout::setBlockVisibleInEditor(const QTextBlock &block, bool visible)
{
    LayoutData &data = d->layoutData(block.fragmentIndex());
    if (data.editorHidden == !visible)
        return;
    data.editorHidden = !visible;
    d->m_editorHiddenCount += visible ? -1 : 1;
    d->resetOffsetCache(block.blockNumber());
}

bool TextEditorLayout::isBlockVisibleInEditor(const QTextBlock &block) const
{
    return !d->layoutData(block.fragmentIndex()).editorHidden;
}

bool TextEditorLayout::hasEditorHiddenBlocks() const
{
    return d->m_editorHiddenCount > 0;
}

void TextEditorLayout::clearEditorHiddenBlocks()
{
    if (d->m_editorHiddenCount == 0)
        return;
    for (LayoutData &data : d->m_layoutData)
        data.editorHidden = false;
    d->m_editorHiddenCount = 0;
    d->m_offsetCache.clear();
}

QRectF TextEditorLayout::blockBoundingRect(const QTextBlock &block) const
{
    if (!isBlockVisibleInEditor(block))
        return {};
    return PlainTextDocumentLayout::blockBoundingRect(block);
}

void TextEditorLayout::setBlockLineCount(QTextBlock &block, int lineCount) const
{
    LayoutData &data = d->layoutData(block.fragmentIndex());
    if (data.lineCount != lineCount) {
        data.lineCount = lineCount;
        const int blockNumber = block.blockNumber();
        d->m_offsetCache.resize(blockNumber);
    }
}

void TextEditorLayout::setBlockLayedOut(const QTextBlock &block) const
{
    d->layoutData(block.fragmentIndex()).layedOut = true;
}

int TextEditorLayout::lineCount() const
{
    const QTextBlock block = document()->lastBlock();
    return firstLineNumberOf(block)
           + (block.isVisible() ? d->effectiveLineCount(block.fragmentIndex()) : 0);
}

int TextEditorLayout::firstLineNumberOf(const QTextBlock &block) const
{
    QTC_ASSERT(block.isValid(), return -1);

    // FIXME: The first line cache is not reset/recalculated on width change
    const int blockNumber = block.blockNumber();
    const int oldCacheSize = int(d->m_offsetCache.size());
    d->resizeOffsetCache(blockNumber);
    int line = d->m_offsetCache[blockNumber].firstLine;
    if (line >= 0)
        return line;

    // try to find the last entry in the cache with a valid line number
    int lastValidCacheIndex = std::min(blockNumber, oldCacheSize - 1);
    for (; lastValidCacheIndex >= 0; --lastValidCacheIndex) {
        if (d->m_offsetCache[lastValidCacheIndex].firstLine >= 0) {
            line = d->m_offsetCache[lastValidCacheIndex].firstLine;
            break;
        }
    }

    QTextBlock currentBlock;
    int currentBlockNumber = 0;
    if (lastValidCacheIndex < 0) { // no valid cache entry found, start from the first block
        currentBlock = document()->firstBlock();
        line = 0;
    } else { // found a valid cache entry add the
        currentBlock = document()->findBlockByNumber(lastValidCacheIndex);
        line += d->effectiveLineCount(currentBlock.fragmentIndex());
        currentBlockNumber = lastValidCacheIndex + 1;
        currentBlock = currentBlock.next();
    }

    // fill the cache until we reached the requested block number
    while (currentBlock.isValid()) {
        d->m_offsetCache[currentBlockNumber].firstLine = line;
        if (currentBlockNumber == blockNumber)
            break;
        line += d->effectiveLineCount(currentBlock.fragmentIndex());
        currentBlock = currentBlock.next();
        ++currentBlockNumber;
    }

    return line;
}

bool TextEditorLayout::blockLayoutValid(int index) const
{
    return d->layoutData(index).layedOut;
}

int TextEditorLayout::offsetForBlock(const QTextBlock &block) const
{
    QTC_ASSERT(block.isValid(), return 0;);
    const int blockNumber = block.blockNumber();
    int currentBlockNumber = std::max(0, std::min(int(d->m_offsetCache.size()) - 1, blockNumber));
    for (;currentBlockNumber > 0; --currentBlockNumber) {
        if (d->m_offsetCache[currentBlockNumber].offset >= 0)
            break;
    }
    d->resizeOffsetCache(blockNumber);
    int offset = d->m_offsetCache[blockNumber].offset;
    if (offset >= 0)
        return offset;

    QTextDocument *doc = document();
    QTextBlock currrentBlock = doc->findBlockByNumber(currentBlockNumber);
    offset = currentBlockNumber == 0 ? 0 : d->m_offsetCache[currentBlockNumber].offset;
    while (block.isValid() && block != currrentBlock) {
        d->resizeOffsetCache(currentBlockNumber); // blockHeigt potentially resizes the cache
        d->m_offsetCache[currentBlockNumber].offset = offset;
        if (currrentBlock.isVisible() && isBlockVisibleInEditor(currrentBlock))
            offset += blockHeight(currrentBlock);

        currrentBlock = currrentBlock.next();
        ++currentBlockNumber;
    }
    d->resizeOffsetCache(blockNumber);
    d->m_offsetCache[blockNumber].offset = offset;
    return offset;
}

int TextEditorLayout::offsetForLine(int line) const
{
    QTextBlock block = findBlockByLineNumber(line);
    int value = offsetForBlock(block);
    const int blockStartLine = firstLineNumberOf(block);
    if (line > blockStartLine) {
        // lines beyond the block's first line are lines of the main layout,
        // which starts below the additional layout items
        value += mainLayoutOffset(block);
        QTextLayout *layout = blockLayout(block);
        for (int i = 0; (i < line - blockStartLine) && (i < layout->lineCount()); ++i)
            value += layout->lineAt(i).naturalTextRect().height();
    }
    return value;
}

int TextEditorLayout::lineForOffset(int offset) const
{
    QTextDocument *doc = document();
    QTextBlock block = doc->firstBlock();
    int currentBlockNumber = block.blockNumber();

    while (block.isValid()) {
        int blockOffset = -1;
        if (currentBlockNumber < int(d->m_offsetCache.size()))
            blockOffset = d->m_offsetCache[currentBlockNumber].offset;
        ++currentBlockNumber;
        if (blockOffset < 0)
            blockOffset = offsetForBlock(block);
        if (blockOffset == offset)
            return firstLineNumberOf(block);
        if (blockOffset > offset)
            break;
        block = block.next();
    }

    if (block.isValid()) {
        block = block.previous();
        if (!block.isValid())
            return 0;
    } else {
        block = doc->lastBlock();
    }

    if (blockLayoutValid(block.fragmentIndex())) {
        // the main layout's lines start below the additional layout items
        int lineOffset = offsetForBlock(block) + mainLayoutOffset(block);
        QTextLayout *layout = blockLayout(block);
        for (int line = 0, end = layout->lineCount(); line < end; ++line) {
            lineOffset += layout->lineAt(line).naturalTextRect().height();
            if (lineOffset <= offset)
                return firstLineNumberOf(block) + line;
        }
    }
    return firstLineNumberOf(block);
}

int TextEditorLayout::documentPixelHeight() const
{
    const QTextBlock block = document()->lastBlock();
    return offsetForBlock(block) + blockHeight(block);
}

QTextBlock TextEditorLayout::findBlockByLineNumber(int lineNumber) const
{
    int blockNumber = 0;
    if (!d->m_offsetCache.empty()) {
        const int cacheSize = int(d->m_offsetCache.size());
        int i = cacheSize <= lineNumber ? cacheSize - 1 : lineNumber;
        for (; i > 0; --i) {
            if (d->m_offsetCache[i].firstLine >= 0 && d->m_offsetCache[i].firstLine <= lineNumber) {
                blockNumber = i;
                break;
            }
        }
    }

    QTextBlock b = document()->findBlockByNumber(blockNumber);
    while (b.isValid()) {
        // A block hidden in this editor occupies no visual line, so it can
        // never be the one a line number refers to - and its masked count of 0
        // would otherwise match the line just before it.
        if (isBlockVisibleInEditor(b)
            && firstLineNumberOf(b) + blockLineCount(b) - 1 >= lineNumber) {
            return b;
        }
        b = b.next();
    }
    return document()->lastBlock();
}

// Whether x is the one QTextCursor gives a cursor at its position, which it keeps as
// a qreal and hands out as an int.
static bool isDocumentX(int x, const QTextCursor &cursor)
{
    const QTextLayout *layout = cursor.block().layout();
    const int positionInBlock = cursor.positionInBlock();
    const QTextLine line = layout ? layout->lineForTextPosition(positionInBlock) : QTextLine();
    return line.isValid() && qAbs(x - line.cursorToX(positionInBlock)) < 1;
}

bool TextEditorLayout::moveCursorImpl(
    QTextCursor &cursor, QTextCursor::MoveOperation operation, QTextCursor::MoveMode mode) const
{
    QTextBlock block = cursor.block();
    QTC_ASSERT(block.isValid(), return false);
    ensureBlockLayout(block);
    QTextLayout *layout = blockLayout(block);
    QTC_ASSERT(layout, return false);
    QTextLine line = layout->lineForTextPosition(cursor.positionInBlock());
    QTC_ASSERT(line.isValid(), return false);

    switch (operation) {
    case QTextCursor::MoveOperation::StartOfLine: {
        cursor.setPosition(block.position() + line.textStart(), mode);
        return true;
    }
    case QTextCursor::MoveOperation::EndOfLine: {
        const int blockPos = block.position();
        int newPosition = blockPos + line.textStart() + line.textLength();
        if (newPosition > blockPos && line.lineNumber() < layout->lineCount() - 1) {
            if (block.text().at(newPosition - blockPos - 1).isSpace())
                --newPosition;
        }
        cursor.setPosition(newPosition, mode);
        return true;
    }
    case QTextCursor::MoveOperation::Up:
    case QTextCursor::MoveOperation::Down: {
        const bool down = operation == QTextCursor::MoveOperation::Down;
        int lineNumber = down ? line.lineNumber() + 1 : line.lineNumber() - 1;

        if (lineNumber >= layout->lineCount() || lineNumber == -1) {
            do {
                block = down ? block.next() : block.previous();
            } while (block.isValid()
                     && (!block.isVisible() || !isBlockVisibleInEditor(block)));

            if (!block.isValid()) {
                if (mode == QTextCursor::KeepAnchor)
                    cursor.movePosition(down ? QTextCursor::End : QTextCursor::Start, mode);
                else if (cursor.hasSelection())
                    cursor.clearSelection();

                return true;
            }
            ensureBlockLayout(block);
            layout = blockLayout(block);
            QTC_ASSERT(layout, return false);
            lineNumber = down ? 0 : layout->lineCount() - 1;
        }

        // QTextCursor takes the x of its position from the document's layout, behind
        // the room for the inlay hints in front of it, where the editor may not draw it.
        int x = cursor.verticalMovementX();
        const int positionInBlock = cursor.positionInBlock();
        const qreal offset = cursorOffset(cursor.block(), positionInBlock);
        if (x < 0 || (offset > 0 && isDocumentX(x, cursor)))
            x = qRound(line.cursorToX(positionInBlock) - offset);
        line = layout->lineAt(lineNumber);
        QTC_ASSERT(line.isValid(), return false);
        cursor.setPosition(xToCursor(*layout, line, x) + block.position(), mode);
        cursor.setVerticalMovementX(x);
        return true;
    }
    default:
        break;
    }

    return false;
}

bool TextEditorLayout::moveCursor(
    QTextCursor &cursor,
    QTextCursor::MoveOperation operation,
    QTextCursor::MoveMode mode,
    int steps) const
{
    if (operation == QTextCursor::MoveOperation::StartOfLine
        || operation == QTextCursor::MoveOperation::EndOfLine) {
        return moveCursorImpl(cursor, operation, mode);
    }
    if (operation == QTextCursor::MoveOperation::Up
        || operation == QTextCursor::MoveOperation::Down) {
        for (; steps > 0; --steps) {
            if (!moveCursorImpl(cursor, operation, mode))
                return false;
        }
        return true;
    }
    return PlainTextDocumentLayout::moveCursor(cursor, operation, mode, steps);
}

qreal TextEditorLayout::blockWidth(const QTextBlock &block)
{
    qreal width = 0.0;
    for (auto &layoutItem : *d->layoutData(block.fragmentIndex()).layoutItems)
        width = qMax(width, layoutItem->width());
    return width;
}

LayoutItem::LayoutItem(const Id &category)
    : m_category(category)
{}

void LayoutItem::ensureLayouted(QTextDocument *, const QFontMetrics &, qreal)
{
}

void LayoutItem::paintBackground(QPainter *, const QPointF &, const QRectF &)
{
}

void LayoutItem::paintItem(QPainter *, const QPointF &, const FormatRanges &, const QRectF &)
{

}

TextLayoutItem::TextLayoutItem(std::unique_ptr<QTextLayout> &&layout, const Id &category)
    : LayoutItem(category)
    , m_textLayout(std::move(layout))
{}

qreal TextLayoutItem::height()
{
    QTC_ASSERT(m_textLayout, return 0);
    return m_textLayout->boundingRect().height();
}

qreal TextLayoutItem::width() const
{
    QTC_ASSERT(m_textLayout, return 0);
    return PlainTextDocumentLayout::layoutWidth(m_textLayout.get());
}

void TextLayoutItem::ensureLayouted(QTextDocument *doc, const QFontMetrics & fm, qreal availableWidth)
{
    QTC_ASSERT(m_textLayout, return);

    if (m_textLayout->lineCount() > 0)
        return;

    qreal margin = doc->documentMargin();
    qreal height = 0;
    QTextOption option = doc->defaultTextOption();
    m_textLayout->setTextOption(option);

    int extraMargin = 0;
    if (option.flags() & QTextOption::AddSpaceForLineAndParagraphSeparators)
        extraMargin += fm.horizontalAdvance(QChar(0x21B5));

    m_textLayout->beginLayout();
    if (availableWidth <= 0)
        availableWidth = qreal(INT_MAX); // similar to text edit with pageSize.width == 0

    availableWidth -= 2 * margin + extraMargin;
    while (1) {
        QTextLine line = m_textLayout->createLine();
        if (!line.isValid())
            break;
        line.setLeadingIncluded(true);
        line.setLineWidth(availableWidth);
        line.setPosition(QPointF(margin, height));
        height += line.height();
        if (line.leading() < 0)
            height += qCeil(line.leading());
    }
    m_textLayout->endLayout();

}

void TextLayoutItem::paintBackground(QPainter *p, const QPointF &pos, const QRectF &clip)
{
    QTC_ASSERT(m_textLayout, return);
    for (const QTextLayout::FormatRange &format : m_textLayout->formats()) {
        if (format.format.boolProperty(FULL_LINE_HIGHLIGHT_FORMAT_PROPERTY_ID)) {
            QRectF blockRect = m_textLayout->boundingRect();
            blockRect = blockRect.translated(pos);
            blockRect.setRight(clip.right());
            p->fillRect(blockRect, format.format.background());
        }
    }
}

void TextLayoutItem::paintItem(
    QPainter *p, const QPointF &pos, const FormatRanges &selections, const QRectF &clip)
{
    QTC_ASSERT(m_textLayout, return);
    m_textLayout->draw(p, pos, m_selections.isEmpty() ? selections : selections + m_selections, clip);
}

void TextLayoutItem::clear()
{
    QTC_ASSERT(m_textLayout, return);
    m_textLayout->clearLayout();
}

QTextLayout *TextLayoutItem::layout()
{
    return m_textLayout.get();
}

/*!
    Sets \a selections that are drawn in addition to the ones passed to
    paintItem(), for example a selection made in an additional layout, which
    has no document position.
*/
void TextLayoutItem::setSelections(const FormatRanges &selections)
{
    m_selections = selections;
}

/*!
    Returns the selections set with setSelections().
*/
FormatRanges TextLayoutItem::selections() const
{
    return m_selections;
}

EmptyLayoutItem::EmptyLayoutItem(qreal height, const Id &category)
    : LayoutItem(category)
    , m_height(height)
{}

qreal EmptyLayoutItem::height()
{
    return m_height;
}

void EmptyLayoutItem::paintBackground(QPainter *p, const QPointF &pos, const QRectF &clip)
{
    if (m_background.style() == Qt::NoBrush || m_height <= 0)
        return;
    QRectF rect;
    rect.setTopLeft(pos);
    rect.setRight(clip.right());
    rect.setHeight(m_height);
    p->fillRect(rect, m_background);
}

void EmptyLayoutItem::paintItem(QPainter *p, const QPointF &pos, const FormatRanges &selections, const QRectF &clip)
{
    Q_UNUSED(p);
    Q_UNUSED(pos);
    Q_UNUSED(selections);
    Q_UNUSED(clip);
}

} // namespace Utils
