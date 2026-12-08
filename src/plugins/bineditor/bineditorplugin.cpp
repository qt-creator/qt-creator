// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "bineditorservice.h"
#include "bineditortr.h"
#include "markup.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/icontext.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/editormanager/ieditorfactory.h>
#include <coreplugin/find/ifindsupport.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>

#include <extensionsystem/iplugin.h>
#include <extensionsystem/pluginmanager.h>

#include <texteditor/behaviorsettings.h>
#include <texteditor/codecchooser.h>
#include <texteditor/fontsettings.h>
#include <texteditor/texteditorconstants.h>

#include <utils/aggregate.h>
#include <utils/algorithm.h>
#include <utils/fadingindicator.h>
#include <utils/filepath.h>
#include <utils/fileutils.h>
#include <utils/layoutbuilder.h>
#include <utils/mimeconstants.h>
#include <utils/qtcassert.h>
#include <utils/searchresultitem.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>
#include <utils/temporaryfile.h>

#include <QAbstractScrollArea>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBasicTimer>
#include <QBitArray>
#include <QByteArrayMatcher>
#include <QDebug>
#include <QFile>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QRegularExpressionValidator>
#include <QScrollBar>
#include <QSet>
#include <QStack>
#include <QString>
#include <QTextDocument>
#include <QTextFormat>
#include <QToolBar>
#include <QToolTip>
#include <QVariant>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

#ifdef WITH_TESTS
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#endif

using namespace Core;
using namespace TextEditor;
using namespace Utils;

namespace BinEditor::Internal {

const int SearchStride = 1024 * 1024;
const char C_ENCODING_SETTING[] = "BinEditor/TextEncoding";
const char C_BYTES_PER_GROUP[] = "BinEditor/BytesPerGroup";
const char C_REVERSE_GROUP_BYTES[] = "BinEditor/ReverseGroupBytes";
const char C_COLOR_BYTES[] = "BinEditor/ColorBytes";
const char C_ADDRESSES_UPWARD[] = "BinEditor/AddressesIncreaseUpward";

// How the bytes are displayed is global, so a change in one editor's context
// menu has to reach the others.
class DisplaySettings final : public QObject
{
    Q_OBJECT

public:
    DisplaySettings()
    {
        // Clamp to a valid word size so a stale or hand-edited setting cannot
        // break the column geometry.
        const int saved = ICore::settings()->value(C_BYTES_PER_GROUP, 1).toInt();
        m_bytesPerGroup = (saved == 2 || saved == 4 || saved == 8) ? saved : 1;
        m_reverseGroupBytes = ICore::settings()->value(C_REVERSE_GROUP_BYTES, false).toBool();
        m_colorBytes = ICore::settings()->value(C_COLOR_BYTES, true).toBool();
        m_addressesUpward = ICore::settings()->value(C_ADDRESSES_UPWARD, false).toBool();
    }

    int bytesPerGroup() const { return m_bytesPerGroup; }
    // Kept even while single bytes leave no order to reverse, so that picking a
    // group size again brings the choice back.
    bool reverseGroupBytes() const { return m_reverseGroupBytes; }
    bool colorBytes() const { return m_colorBytes; }
    bool addressesUpward() const { return m_addressesUpward; }

    void setGrouping(int bytesPerGroup, bool reverseGroupBytes)
    {
        QTC_ASSERT(bytesPerGroup == 1 || bytesPerGroup == 2 || bytesPerGroup == 4
                   || bytesPerGroup == 8, return);
        m_bytesPerGroup = bytesPerGroup;
        m_reverseGroupBytes = reverseGroupBytes;
        ICore::settings()->setValueWithDefault(C_BYTES_PER_GROUP, m_bytesPerGroup, 1);
        ICore::settings()->setValueWithDefault(C_REVERSE_GROUP_BYTES, m_reverseGroupBytes, false);
        emit changed();
    }

    void setColorBytes(bool colorBytes)
    {
        m_colorBytes = colorBytes;
        ICore::settings()->setValueWithDefault(C_COLOR_BYTES, m_colorBytes, true);
        emit changed();
    }

    void setAddressesUpward(bool addressesUpward)
    {
        m_addressesUpward = addressesUpward;
        ICore::settings()->setValueWithDefault(C_ADDRESSES_UPWARD, m_addressesUpward, false);
        emit changed();
    }

signals:
    void changed();

private:
    int m_bytesPerGroup = 1;
    bool m_reverseGroupBytes = false;
    bool m_colorBytes = true;
    bool m_addressesUpward = false;
};

static DisplaySettings &displaySettings()
{
    static DisplaySettings theDisplaySettings;
    return theDisplaySettings;
}

class BinEditorDocument final : public IDocument
{
    Q_OBJECT

public:
    BinEditorDocument();

    ~BinEditorDocument() final
    {
        if (m_aboutToBeDestroyedHandler)
            m_aboutToBeDestroyedHandler();
    }

    void setSizes(quint64 startAddr, qint64 range, int blockSize = 4096);

    QByteArray contents() const final { return dataMid(0, m_size); }
    Utils::Result<> setContents(const QByteArray &contents) final;

    ReloadBehavior reloadBehavior(ChangeTrigger state, ChangeType type) const final
    {
        return type == TypeRemoved ? BehaviorSilent : IDocument::reloadBehavior(state, type);
    }

    Result<> open(const FilePath &filePath, const FilePath &realFilePath) final
    {
        QTC_CHECK(filePath == realFilePath); // The bineditor can do no autosaving
        return openImpl(filePath);
    }

    Result<> openImpl(const FilePath &filePath, quint64 offset = 0);

    void provideData(quint64 address);

    void provideNewRange(quint64 offset)
    {
        if (filePath().exists())
            openImpl(filePath(), offset);
    }

    bool isModified() const final;
    void setModified(bool);

    bool isSaveAsAllowed() const final { return true; }

    Utils::Result<> reload(ReloadFlag flag, ChangeType type) final;
    Utils::Result<> saveImpl(const Utils::FilePath &filePath, SaveOption option) final;

    void fetchData(quint64 address) const { if (m_fetchDataHandler) m_fetchDataHandler(address); }
    void requestNewWindow(quint64 address) { if (m_newWindowRequestHandler) m_newWindowRequestHandler(address); }
    void requestWatchPoint(quint64 address, int size) { if (m_watchPointRequestHandler) m_watchPointRequestHandler(address, size); }
    void requestNewRange(quint64 address) { if (m_newRangeRequestHandler) m_newRangeRequestHandler(address); }

    void announceChangedData(quint64 address, const QByteArray &ba)
    {
        if (m_dataChangedHandler)
            m_dataChangedHandler(address, ba);
    }

    void setFinished()
    {
        m_fetchDataHandler = {};
        m_newWindowRequestHandler = {};
        m_newRangeRequestHandler = {};
        m_dataChangedHandler = {};
        m_watchPointRequestHandler = {};
    }

    qint64 dataIndexOf(const QByteArray &pattern, qint64 from, bool caseSensitive = true) const;
    qint64 dataLastIndexOf(const QByteArray &pattern, qint64 from, bool caseSensitive = true) const;
    void changeData(qint64 position, uchar character, bool highNibble = false);

    bool requestDataAt(qint64 pos) const;
    bool requestOldDataAt(qint64 pos) const;
    char dataAt(qint64 pos, bool old = false) const;
    char oldDataAt(qint64 pos) const;
    void changeDataAt(qint64 pos, char c);
    QByteArray dataMid(qint64 from, qint64 length, bool old = false) const;
    QByteArray blockData(qint64 block, bool old = false) const;
    void addData(quint64 addr, const QByteArray &data);
    void addUnreadable(quint64 addr, quint64 length, const QString &reason);
    bool isUnreadable(qint64 pos) const;
    QString unreadableReason(qint64 pos) const;
    void updateContents();

    Result<> save(const FilePath &oldFilePath, const FilePath &newFilePath);
    void clear();

    void undo();
    void redo();

signals:
    void undoAvailable(bool);
    void redoAvailable(bool);
    void dataAdded();
    void sizesChanged();
    void cursorWanted(qint64 pos);
    void cleared();

public:
    qint64 m_size = 0;
    quint64 m_baseAddr = 0;

    using BlockMap = QMap<qint64, QByteArray>;
    BlockMap m_data;
    BlockMap m_oldData;
    int m_blockSize = 4096;
    BlockMap m_modifiedData;
    mutable QSet<qint64> m_requests;
    QByteArray m_emptyBlock;

    class UnreadableBlock
    {
    public:
        QBitArray bytes;
        QString reason;
    };
    QMap<qint64, UnreadableBlock> m_unreadable;
    QByteArray m_lowerBlock;

    std::function<void(quint64)> m_fetchDataHandler;
    std::function<void(quint64)> m_newWindowRequestHandler;
    std::function<void(quint64)> m_newRangeRequestHandler;
    std::function<void(quint64, const QByteArray &)> m_dataChangedHandler;
    std::function<void(quint64, uint)> m_watchPointRequestHandler;
    std::function<void()> m_aboutToBeDestroyedHandler;

    struct BinEditorEditCommand {
        int position;
        uchar character;
        bool highNibble;
    };

    int m_addressBytes = 4;

    int m_unmodifiedState = 0;
    QStack<BinEditorEditCommand> m_undoStack, m_redoStack;
};

class BinEditorWidget final : public QAbstractScrollArea
{
    Q_OBJECT

public:
    explicit BinEditorWidget(const std::shared_ptr<BinEditorDocument> &doc);
    ~BinEditorWidget() final { delete m_toolBar; }
    void init();

    quint64 baseAddress() const { return m_doc->m_baseAddr; }
    int addressLength() const { return m_doc->m_addressBytes; }
    qint64 documentSize() const { return m_doc->m_size; }

    bool newWindowRequestAllowed() const { return m_canRequestNewWindow; }

    void zoomF(float delta);

    qint64 cursorPosition() const { return m_cursorPosition; }
    void setCursorPosition(qint64 pos, MoveMode moveMode = MoveAnchor);
    void jumpToAddress(quint64 address);
    void selectAddresses(quint64 begin, quint64 end);

    void setReadOnly(bool readOnly) { m_readOnly = readOnly; }
    bool isReadOnly() const { return m_readOnly; }

    qint64 find(const QByteArray &pattern, qint64 from = 0, QTextDocument::FindFlags findFlags = {});

    void selectAll();
    void clear();

    qint64 selectionStart() const { return qMin(m_anchorPosition, m_cursorPosition); }
    qint64 selectionEnd() const { return qMax(m_anchorPosition, m_cursorPosition); }

    bool event(QEvent*) final;

    bool isUndoAvailable() const { return !m_doc->m_undoStack.isEmpty(); }
    bool isRedoAvailable() const { return !m_doc->m_redoStack.isEmpty(); }

    QString addressString(quint64 address);

    QList<Markup> markup() const { return m_markup; }

    void setFontSettings(const FontSettingsData &fs);
    void highlightSearchResults(const QByteArray &pattern, QTextDocument::FindFlags findFlags = {});
    void copy(bool raw = false);
    void setMarkup(const QList<Markup> &markup);
    void setNewWindowRequestAllowed(bool c) { m_canRequestNewWindow = c; }
    void setEncoding(const Utils::TextEncoding &encoding);
    QByteArray toByteArray(const QString &s) const;

    void clearMarkup() { m_markup.clear(); }
    void addMarkup(quint64 a, quint64 l, const QColor &c, const QString &t) { m_markup.append(Markup(a, l, c, t)); }
    void commitMarkup() { setMarkup(m_markup); }

    QToolBar *toolBar() const { return m_toolBar; }

    void updateAddressDisplay() {
        m_addressEdit->setText(QString::number(baseAddress() + m_cursorPosition, 16));
    }

    void onDataAdded() { viewport()->update(); }
    void onSizesChanged() { init(); viewport()->update(); }
    void onCursorWanted(qint64 pos) { setCursorPosition(pos);  }

    void updateDisplaySettings() {
        m_bytesPerGroup = displaySettings().bytesPerGroup();
        m_reverseGroupBytes = m_bytesPerGroup > 1 && displaySettings().reverseGroupBytes();
        m_colorBytes = displaySettings().colorBytes();
        m_addressesUpward = displaySettings().addressesUpward();
    }

    void aboutToReload() { m_savedCursorPosition = m_cursorPosition; }
    void reloadFinished(bool) { m_cursorPosition = m_savedCursorPosition; }

signals:
    void encodingChanged();

public:
    void scrollContentsBy(int dx, int dy) final;
    void paintEvent(QPaintEvent *e) final;
    void resizeEvent(QResizeEvent *) final { init(); }
    void changeEvent(QEvent *) final;
    void wheelEvent(QWheelEvent *e) final;
    void mousePressEvent(QMouseEvent *e) final;
    void mouseMoveEvent(QMouseEvent *e) final;
    void mouseReleaseEvent(QMouseEvent *e) final;
    void keyPressEvent(QKeyEvent *e) final;
    void focusInEvent(QFocusEvent *) final;
    void focusOutEvent(QFocusEvent *) final;
    void timerEvent(QTimerEvent *) final;
    void contextMenuEvent(QContextMenuEvent *event) final;
    QChar displayChar(char ch) const;

    QPoint offsetToPos(qint64 offset) const;
    void asIntegers(qint64 offset, qint64 count, quint64 &bigEndianValue, quint64 &littleEndianValue,
                    bool old = false) const;
    void asFloat(qint64 offset, float &value, bool old) const;
    void asDouble(qint64 offset, double &value, bool old) const;
    QString toolTip(const QHelpEvent *helpEvent) const;

    int groupGap() const { return m_bytesPerGroup > 1 ? m_charWidth : 0; }
    int hexColumnOffset(int column) const;
    int hexAreaWidth() const;
    int columnFromHexX(int x) const;
    int displayColumn(int column) const;
    QRect groupGapRect(int leftColumn, int x, int y) const;
    qint64 steppedCursorPosition(int step) const;
    qint64 displayLine(qint64 line) const;
    qint64 lineAtRow(qint64 row) const;
    qint64 rowOfLine(qint64 line) const;

    std::shared_ptr<BinEditorDocument> m_doc;
    int m_bytesPerLine = 16;
    int m_bytesPerGroup = 1;          // hex display grouping (word size in bytes)
    bool m_reverseGroupBytes = false; // little-endian display order within a group
    bool m_colorBytes = true;         // give every byte a color of its own
    bool m_addressesUpward = false;   // the last line on top, as a stack is drawn
    bool m_settingUp = false;         // in init(), scrolling asks for no new range
    std::array<QColor, 16> m_leadingNibbleColors;
    QColor m_zeroByteColor;
    QColor m_fullByteColor;
    int m_readOnly = false;
    int m_margin = 0;
    int m_descent = 0;
    int m_ascent = 0;
    int m_lineHeight = 0;
    int m_charWidth = 0;
    int m_labelWidth = 0;
    int m_textWidth = 0;
    int m_columnWidth = 0;
    qint64 m_numLines = 0;
    qint64 m_numVisibleLines = 0;

    qint64 m_cursorPosition = 0;
    qint64 m_savedCursorPosition = 0;
    qint64 m_anchorPosition = 0;
    bool m_cursorVisible = false;
    bool m_hexCursor = true;
    bool m_lowNibble = false;
    bool m_isMonospacedFont = true;
    bool m_caseSensitiveSearch = false;

    QByteArray m_searchPattern;
    QByteArray m_searchPatternHex;

    QBasicTimer m_cursorBlinkTimer;

    std::optional<qint64> posAt(const QPoint &pos, bool includeEmptyArea = true) const;
    bool inTextArea(const QPoint &pos) const;
    QRect cursorRect() const;
    void updateLines() { updateLines(m_cursorPosition, m_cursorPosition); }
    void updateLines(qint64 fromPosition, qint64 toPosition);
    void ensureCursorVisible();
    void setBlinkingCursorEnabled(bool enable);

    qint64 findPattern(const QByteArray &data, const QByteArray &dataHex,
                       qint64 from, qint64 offset, qint64 *match);
    void drawItems(QPainter *painter, int x, int y, const QString &itemString,
                   const QColor *byteColors = nullptr, const char *changes = nullptr);
    void drawChanges(QPainter *painter, int x, int y, const char *changes);
    void updateByteColors();
    QColor byteColor(uchar value) const;

    void setupJumpToMenuAction(QMenu *menu, QAction *actionHere, QAction *actionNew,
                               quint64 addr);

    QBasicTimer m_autoScrollTimer;
    QString m_addressString;
    bool m_canRequestNewWindow = false;
    QList<Markup> m_markup;

    QLineEdit *m_addressEdit = nullptr;
    QToolBar *m_toolBar = nullptr;
    TextEncoding m_encoding;
};

const QChar MidpointChar(u'\u00B7');

static QByteArray calculateHexPattern(const QByteArray &pattern)
{
    QByteArray result;
    if (pattern.size() % 2 == 0) {
        bool ok = true;
        int i = 0;
        while (i < pattern.size()) {
            ushort s = pattern.mid(i, 2).toUShort(&ok, 16);
            if (!ok)
                return QByteArray();
            result.append(s);
            i += 2;
        }
    }
    return result;
}

BinEditorWidget::BinEditorWidget(const std::shared_ptr<BinEditorDocument> &doc)
{
    m_doc = doc;
    setFocusPolicy(Qt::WheelFocus);
    setFrameStyle(QFrame::Plain);

    connect(doc.get(), &BinEditorDocument::dataAdded,
            this, &BinEditorWidget::onDataAdded);
    connect(doc.get(), &BinEditorDocument::sizesChanged,
            this, &BinEditorWidget::onSizesChanged);
    connect(doc.get(), &BinEditorDocument::cursorWanted,
            this, &BinEditorWidget::onCursorWanted);
    connect(doc.get(), &BinEditorDocument::cleared,
            this, &BinEditorWidget::clear);
    connect(doc.get(), &BinEditorDocument::aboutToReload,
            this, &BinEditorWidget::aboutToReload);
    connect(doc.get(), &BinEditorDocument::reloadFinished,
            this, &BinEditorWidget::reloadFinished);
    connect(doc.get(), &BinEditorDocument::contentsChanged, this, [this] {
        update();
        viewport()->update();
    });

    // Font settings
    setFontSettings(globalFontSettings().data());
    connect(&globalFontSettings(), &FontSettings::changed,
            this, [this] { setFontSettings(globalFontSettings().data()); });

    m_addressEdit = new QLineEdit;
    auto addressValidator = new QRegularExpressionValidator(QRegularExpression("[0-9a-fA-F]{1,16}"), m_addressEdit);
    m_addressEdit->setValidator(addressValidator);

    connect(m_addressEdit, &QLineEdit::editingFinished, this, [this] {
        jumpToAddress(m_addressEdit->text().toULongLong(nullptr, 16));
    });

    updateAddressDisplay();

    // Encoding chooser
    auto codecChooser = new CodecChooser;
    codecChooser->prependNone();
    connect(codecChooser, &CodecChooser::encodingChanged, this, &BinEditorWidget::setEncoding);
    setEncoding(codecChooser->currentEncoding());
    const QVariant encodingSetting = ICore::settings()->value(C_ENCODING_SETTING);
    if (!encodingSetting.isNull())
        codecChooser->setAssignedEncoding(encodingSetting.toByteArray());

    updateDisplaySettings();
    connect(&displaySettings(), &DisplaySettings::changed, this, [this] {
        updateDisplaySettings();
        onSizesChanged();
    });

    // Tool bar
    using namespace Layouting;
    auto bar = Row {
        customMargins(0, 0, 5, 0),
        st,
        codecChooser,
        m_addressEdit
    }.emerge();

    m_toolBar = new QToolBar;
    m_toolBar->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
    m_toolBar->addWidget(bar);

    // Actions
    const Context context(Id::generate());
    IContext::attach(this, context);

    QAction *undoAction = nullptr;
    ActionBuilder(this, Core::Constants::UNDO)
        .bindContextAction(&undoAction)
        .setContext(context)
        .setEnabled(false)
        .addOnTriggered(doc.get(), &BinEditorDocument::undo);

    QAction *redoAction = nullptr;
    ActionBuilder(this, Core::Constants::REDO)
        .bindContextAction(&redoAction)
        .setContext(context)
        .setEnabled(false)
        .addOnTriggered(doc.get(), &BinEditorDocument::redo);

    ActionBuilder(this, Core::Constants::COPY)
        .setContext(context)
        .addOnTriggered(this, &BinEditorWidget::copy);

    ActionBuilder(this, Core::Constants::SELECTALL)
        .setContext(context)
        .setEnabled(true)
        .addOnTriggered(this, &BinEditorWidget::selectAll);

    connect(doc.get(), &BinEditorDocument::undoAvailable, this, [this, undoAction] {
        undoAction->setEnabled(isUndoAvailable());
    });
    connect(doc.get(), &BinEditorDocument::redoAvailable, this, [this, redoAction] {
        redoAction->setEnabled(isRedoAvailable());
    });

    init();
}

void BinEditorWidget::init()
{
    updateByteColors();

    const int addressLen = addressLength();
    const int addressStringWidth = 2 * addressLen + (addressLen - 1) / 2;
    m_addressString = QString(addressStringWidth, QLatin1Char(':'));
    QFontMetrics fm(fontMetrics());
    m_descent = fm.descent();
    m_ascent = fm.ascent();
    m_lineHeight = fm.lineSpacing();
    m_charWidth = fm.horizontalAdvance(QChar(QLatin1Char('M')));
    m_margin = m_charWidth;
    m_columnWidth = 2 * m_charWidth + fm.horizontalAdvance(QChar(QLatin1Char(' ')));
    m_numLines = documentSize() / m_bytesPerLine + 1;
    m_numVisibleLines = viewport()->height() / m_lineHeight;
    m_textWidth = m_bytesPerLine * m_charWidth + m_charWidth;
    int numberWidth = fm.horizontalAdvance(QChar(QLatin1Char('9')));
    m_labelWidth = 2 * addressLen * numberWidth + (addressLen - 1) / 2 * m_charWidth;

    int expectedCharWidth = m_columnWidth / 3;
    const char *hex = "0123456789abcdef";
    m_isMonospacedFont = true;
    while (*hex) {
        if (fm.horizontalAdvance(QLatin1Char(*hex)) != expectedCharWidth) {
            m_isMonospacedFont = false;
            break;
        }
        ++hex;
    }

    if (m_isMonospacedFont && fm.horizontalAdvance(QLatin1String("M M ")) != m_charWidth * 4) {
        // On Qt/Mac, monospace font widths may have a fractional component
        // This breaks the assumption that width("MMM") == width('M') * 3

        m_isMonospacedFont = false;
        m_columnWidth = fm.horizontalAdvance(QLatin1String("MMM"));
        m_labelWidth = addressLen == 4
            ? fm.horizontalAdvance(QLatin1String("MMMM:MMMM"))
            : fm.horizontalAdvance(QLatin1String("MMMM:MMMM:MMMM:MMMM"));
    }

    horizontalScrollBar()->setRange(0, 2 * m_margin + hexAreaWidth()
                                    + m_labelWidth + m_textWidth - viewport()->width());
    horizontalScrollBar()->setPageStep(viewport()->width());
    verticalScrollBar()->setRange(0, m_numLines - m_numVisibleLines);
    verticalScrollBar()->setPageStep(m_numVisibleLines);
    // Showing a stale cursor is no request for a new range.
    m_settingUp = true;
    ensureCursorVisible();
    m_settingUp = false;
}

void BinEditorDocument::addData(quint64 addr, const QByteArray &data)
{
    QTC_ASSERT(data.size() == m_blockSize, return);
    if (addr >= m_baseAddr && addr <= m_baseAddr + m_size - 1) {
        if (m_data.size() * m_blockSize >= 64 * 1024 * 1024)
            m_data.clear();
        const qint64 translatedBlock = (addr - m_baseAddr) / m_blockSize;
        m_data.insert(translatedBlock, data);
        m_requests.remove(translatedBlock);
        m_unreadable.remove(translatedBlock);
        emit dataAdded();
    }
}

// Marks bytes the debugger could not read. Their data is meaningless, and the
// mark lasts until the block is delivered anew.
void BinEditorDocument::addUnreadable(quint64 addr, quint64 length, const QString &reason)
{
    // Offsets from the base do not wrap, the exclusive end addresses do at the top.
    const quint64 last = addr + std::min(length - 1, std::numeric_limits<quint64>::max() - addr);
    if (length == 0 || m_size == 0 || last < m_baseAddr)
        return;
    const quint64 from = addr > m_baseAddr ? addr - m_baseAddr : 0;
    const quint64 to = std::min<quint64>(last - m_baseAddr, quint64(m_size) - 1);
    for (quint64 off = from; off <= to; ++off) {
        const qint64 pos = qint64(off);
        UnreadableBlock &block = m_unreadable[pos / m_blockSize];
        if (block.bytes.isEmpty())
            block.bytes.resize(m_blockSize);
        block.bytes.setBit(pos % m_blockSize);
        block.reason = reason;
    }
    emit dataAdded();
}

bool BinEditorDocument::isUnreadable(qint64 pos) const
{
    const auto it = m_unreadable.constFind(pos / m_blockSize);
    return it != m_unreadable.constEnd() && it->bytes.testBit(pos % m_blockSize);
}

QString BinEditorDocument::unreadableReason(qint64 pos) const
{
    if (!isUnreadable(pos))
        return {};
    const QString reason = m_unreadable.value(pos / m_blockSize).reason;
    return reason.isEmpty() ? Tr::tr("The memory could not be read.") : reason;
}

bool BinEditorDocument::requestDataAt(qint64 pos) const
{
    qint64 block = pos / m_blockSize;
    BlockMap::const_iterator it = m_modifiedData.find(block);
    if (it != m_modifiedData.constEnd())
        return true;
    it = m_data.find(block);
    if (it != m_data.end())
        return true;
    if (!Utils::insert(m_requests, block))
        return false;
    fetchData((m_baseAddr / m_blockSize + block) * m_blockSize);
    return true;
}

bool BinEditorDocument::requestOldDataAt(qint64 pos) const
{
    qint64 block = pos / m_blockSize;
    BlockMap::const_iterator it = m_oldData.find(block);
    return it != m_oldData.end();
}

char BinEditorDocument::dataAt(qint64 pos, bool old) const
{
    const qint64 block = pos / m_blockSize;
    const qint64 offset = pos - block * m_blockSize;
    return blockData(block, old).at(offset);
}

void BinEditorDocument::changeDataAt(qint64 pos, char c)
{
    const qint64 block = pos / m_blockSize;
    BlockMap::iterator it = m_modifiedData.find(block);
    const qint64 offset = pos - block * m_blockSize;
    if (it != m_modifiedData.end()) {
        it.value()[offset] = c;
    } else {
        it = m_data.find(block);
        if (it != m_data.end()) {
            QByteArray data = it.value();
            data[offset] = c;
            m_modifiedData.insert(block, data);
        }
    }

    emit contentsChanged();
    announceChangedData(m_baseAddr + pos, QByteArray(1, c));
}

QByteArray BinEditorDocument::dataMid(qint64 from, qint64 length, bool old) const
{
    qint64 end = from + length;
    qint64 block = from / m_blockSize;

    QByteArray data;
    data.reserve(length);
    do {
        data += blockData(block++, old);
    } while (block * m_blockSize < end);

    return data.mid(from - ((from / m_blockSize) * m_blockSize), length);
}

QByteArray BinEditorDocument::blockData(qint64 block, bool old) const
{
    if (old) {
        BlockMap::const_iterator it = m_modifiedData.find(block);
        return it != m_modifiedData.constEnd()
                ? it.value() : m_oldData.value(block, m_emptyBlock);
    }
    BlockMap::const_iterator it = m_modifiedData.find(block);
    return it != m_modifiedData.constEnd()
            ? it.value() : m_data.value(block, m_emptyBlock);
}

void BinEditorWidget::setFontSettings(const FontSettingsData &fs)
{
    setFont(fs.toTextCharFormat(TextEditor::C_TEXT).font());
}

void BinEditorWidget::setBlinkingCursorEnabled(bool enable)
{
    if (enable && QApplication::cursorFlashTime() > 0)
        m_cursorBlinkTimer.start(QApplication::cursorFlashTime() / 2, this);
    else
        m_cursorBlinkTimer.stop();
    m_cursorVisible = enable;
    updateLines();
}

void BinEditorWidget::focusInEvent(QFocusEvent *)
{
    setBlinkingCursorEnabled(true);
}

void BinEditorWidget::focusOutEvent(QFocusEvent *)
{
    setBlinkingCursorEnabled(false);
}

void BinEditorWidget::timerEvent(QTimerEvent *e)
{
    if (e->timerId() == m_autoScrollTimer.timerId()) {
        QRect visible = viewport()->rect();
        QPoint pos;
        const QPoint globalPos = QCursor::pos();
        pos = viewport()->mapFromGlobal(globalPos);
        QMouseEvent ev(QEvent::MouseMove, pos, globalPos,
            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        mouseMoveEvent(&ev);
        int deltaY = qMax(pos.y() - visible.top(),
                          visible.bottom() - pos.y()) - visible.height();
        int deltaX = qMax(pos.x() - visible.left(),
                          visible.right() - pos.x()) - visible.width();
        int delta = qMax(deltaX, deltaY);
        if (delta >= 0) {
            if (delta < 7)
                delta = 7;
            int timeout = 4900 / (delta * delta);
            m_autoScrollTimer.start(timeout, this);

            if (deltaY > 0)
                verticalScrollBar()->triggerAction(pos.y() < visible.center().y() ?
                                       QAbstractSlider::SliderSingleStepSub
                                       : QAbstractSlider::SliderSingleStepAdd);
            if (deltaX > 0)
                horizontalScrollBar()->triggerAction(pos.x() < visible.center().x() ?
                                       QAbstractSlider::SliderSingleStepSub
                                       : QAbstractSlider::SliderSingleStepAdd);
        }
    } else if (e->timerId() == m_cursorBlinkTimer.timerId()) {
        m_cursorVisible = !m_cursorVisible;
        updateLines();
    }
    QAbstractScrollArea::timerEvent(e);
}

void BinEditorDocument::setModified(bool modified)
{
    int unmodifiedState = modified ? -1 : m_undoStack.size();
    if (unmodifiedState == m_unmodifiedState)
        return;
    m_unmodifiedState = unmodifiedState;
    emit changed();
}

Result<> BinEditorDocument::save(const FilePath &oldFilePath, const FilePath &newFilePath)
{
    if (oldFilePath != newFilePath) {
        // Get a unique temporary file name
        FilePath tmpName;
        {
            const auto result = TemporaryFilePath::create(
                newFilePath.stringAppended("_XXXXXX.new"));
            if (!result)
                return ResultError(result.error());
            tmpName = (*result)->filePath();
        }

        if (Result<> res = oldFilePath.copyFile(tmpName); !res)
            return res;

        if (newFilePath.exists()) {
            if (Result<> res = newFilePath.removeFile(); !res)
                return res;
        }

        if (Result<> res = tmpName.renameFile(newFilePath); !res)
            return res;
    }

    FileSaver saver(newFilePath, QIODevice::ReadWrite); // QtBug: WriteOnly truncates.
    if (!saver.hasError()) {
        QFile *output = saver.file();
        const qint64 size = output->size();
        for (BlockMap::const_iterator it = m_modifiedData.constBegin();
            it != m_modifiedData.constEnd(); ++it) {
            if (!saver.setResult(output->seek(it.key() * m_blockSize)))
                break;
            if (!saver.write(it.value()))
                break;
            if (!saver.setResult(output->flush()))
                break;
        }

        // We may have padded the displayed data, so we have to make sure
        // changes to that area are not actually written back to disk.
        if (!saver.hasError())
            saver.setResult(output->resize(size));
    }

    if (const Result<> res = saver.finalize(); !res)
        return res;

    setModified(false);
    return ResultOk;
}

void BinEditorDocument::setSizes(quint64 startAddr, qint64 range, int blockSize)
{
    int newBlockSize = blockSize;
    QTC_ASSERT(blockSize, return);
    // QTC_ASSERT((blockSize/m_bytesPerLine) * m_bytesPerLine == blockSize,
    //            blockSize = (blockSize/m_bytesPerLine + 1) * m_bytesPerLine);
    // Users can edit data in the range
    // [startAddr - range/2, startAddr + range/2].
    quint64 newBaseAddr = quint64(range/2) > startAddr ? 0 : startAddr - range/2;
    newBaseAddr = (newBaseAddr / blockSize) * blockSize;

    const quint64 maxRange = Q_UINT64_C(0xffffffffffffffff) - newBaseAddr + 1;
    qint64 newSize = newBaseAddr != 0 && quint64(range) >= maxRange
              ? maxRange : range;
    int newAddressBytes = (newBaseAddr + newSize < quint64(1) << 32
                   && newBaseAddr + newSize >= newBaseAddr) ? 4 : 8;



    if (newBlockSize == m_blockSize
            && newBaseAddr == m_baseAddr
            && newSize == m_size
            && newAddressBytes == m_addressBytes)
        return;

    m_blockSize = blockSize;
    m_emptyBlock = QByteArray(blockSize, '\0');
    m_data.clear();
    m_modifiedData.clear();
    m_requests.clear();
    m_unreadable.clear();

    m_baseAddr = newBaseAddr;
    m_size = newSize;
    m_addressBytes = newAddressBytes;

    m_unmodifiedState = 0;
    m_undoStack.clear();
    m_redoStack.clear();

    emit sizesChanged();
    emit cursorWanted(startAddr - m_baseAddr);
}

void BinEditorWidget::scrollContentsBy(int dx, int dy)
{
    viewport()->scroll(isRightToLeft() ? -dx : dx, dy * m_lineHeight);
    if (m_settingUp)
        return;
    const QScrollBar * const scrollBar = verticalScrollBar();
    const int scrollPos = scrollBar->value();
    const quint64 endAddress = baseAddress() + documentSize();
    const quint64 bottomAddress = m_addressesUpward ? baseAddress() : endAddress;
    const quint64 topAddress = m_addressesUpward ? endAddress : baseAddress();
    if (dy <= 0 && scrollPos == scrollBar->maximum())
        m_doc->requestNewRange(bottomAddress);
    else if (dy >= 0 && scrollPos == scrollBar->minimum())
        m_doc->requestNewRange(topAddress);
}

void BinEditorWidget::changeEvent(QEvent *e)
{
    QAbstractScrollArea::changeEvent(e);
    if (e->type() == QEvent::ActivationChange) {
        if (!isActiveWindow())
            m_autoScrollTimer.stop();
    }
    init();
    viewport()->update();
}

void BinEditorWidget::wheelEvent(QWheelEvent *e)
{
    if (e->modifiers() & Qt::ControlModifier) {
        if (!TextEditor::globalBehaviorSettings().scrollWheelZooming()) {
            // When the setting is disabled globally,
            // we have to skip calling QAbstractScrollArea::wheelEvent()
            // that changes zoom in it.
            return;
        }

        const float delta = e->angleDelta().y() / 120.f;
        if (delta != 0)
            zoomF(delta);
        return;
    }
    QAbstractScrollArea::wheelEvent(e);
}

int BinEditorWidget::hexColumnOffset(int column) const
{
    const int g = m_bytesPerGroup;
    const int group = column / g;
    const int offsetInGroup = column % g;
    const int slot = m_reverseGroupBytes ? (g - 1 - offsetInGroup) : offsetInGroup;
    return group * (g * m_columnWidth + groupGap()) + slot * m_columnWidth;
}

int BinEditorWidget::hexAreaWidth() const
{
    const int groupCount = m_bytesPerLine / m_bytesPerGroup;
    return m_bytesPerLine * m_columnWidth + (groupCount - 1) * groupGap();
}

int BinEditorWidget::columnFromHexX(int x) const
{
    const int g = m_bytesPerGroup;
    const int pitch = g * m_columnWidth + groupGap();
    const int groupCount = m_bytesPerLine / g;
    const int group = qBound(0, x / pitch, groupCount - 1);
    const int slot = qBound(0, (x - group * pitch) / m_columnWidth, g - 1);
    const int offsetInGroup = m_reverseGroupBytes ? (g - 1 - slot) : slot;
    return qBound(0, group * g + offsetInGroup, m_bytesPerLine - 1);
}

// Maps a byte's position in the line to the slot it is drawn in, and back:
// reversing a group is its own inverse.
int BinEditorWidget::displayColumn(int column) const
{
    if (!m_reverseGroupBytes)
        return column;
    const int offsetInGroup = column % m_bytesPerGroup;
    return column - offsetInGroup + (m_bytesPerGroup - 1 - offsetInGroup);
}

// The gap to the right of the group that leftColumn is the last byte of, in the
// coordinates the byte cells of that line are drawn in.
QRect BinEditorWidget::groupGapRect(int leftColumn, int x, int y) const
{
    return QRect(x + hexColumnOffset(leftColumn) + m_columnWidth - m_charWidth / 2,
                 y - m_ascent, groupGap(), m_lineHeight);
}

qint64 BinEditorWidget::steppedCursorPosition(int step) const
{
    if (!m_hexCursor || !m_reverseGroupBytes)
        return m_cursorPosition + step;
    // Walk the drawn cells rather than the addresses: a slot no byte is drawn
    // in has to be skipped, and at the very ends there is nowhere to go, where
    // clamping the address would move the cursor back into the line.
    qint64 line = m_cursorPosition / m_bytesPerLine;
    int slot = displayColumn(m_cursorPosition % m_bytesPerLine);
    for (;;) {
        slot += step;
        if (slot < 0 || slot >= m_bytesPerLine) {
            line += step;
            if (line < 0 || line * m_bytesPerLine >= documentSize())
                return m_cursorPosition;
            slot = step > 0 ? 0 : m_bytesPerLine - 1;
        }
        const qint64 pos = line * m_bytesPerLine + displayColumn(slot);
        if (pos < documentSize())
            return pos;
    }
}

// Maps a line to its place counted from the top of the whole document, and
// back: reversing the lines is its own inverse.
qint64 BinEditorWidget::displayLine(qint64 line) const
{
    return m_addressesUpward ? m_numLines - 1 - line : line;
}

qint64 BinEditorWidget::lineAtRow(qint64 row) const
{
    return displayLine(verticalScrollBar()->value() + row);
}

qint64 BinEditorWidget::rowOfLine(qint64 line) const
{
    return displayLine(line) - verticalScrollBar()->value();
}

QRect BinEditorWidget::cursorRect() const
{
    int y = rowOfLine(m_cursorPosition / m_bytesPerLine) * m_lineHeight;
    int xoffset = horizontalScrollBar()->value();
    int column = m_cursorPosition % m_bytesPerLine;
    int x = m_hexCursor
            ? (-xoffset + m_margin + m_labelWidth + hexColumnOffset(column))
            : (-xoffset + m_margin + m_labelWidth + hexAreaWidth()
               + m_charWidth + column * m_charWidth);
    int w = m_hexCursor ? m_columnWidth : m_charWidth;
    return QRect(x, y, w, m_lineHeight);
}

QChar BinEditorWidget::displayChar(char ch) const
{
    // FIXME: We should perhaps handle more then plain 8bit encodings.
    const QChar qc = QLatin1Char(ch);
    if (qc.isPrint() && qc.unicode() < 128)
        return qc;
    if (!m_encoding.isValid() || qc.unicode() < 32)
        return MidpointChar;
    const QString uc = m_encoding.decode(QByteArrayView(&ch, 1));
    if (uc.isEmpty() || !uc.at(0).isLetterOrNumber())
        return MidpointChar;
    return uc.at(0);
}

std::optional<qint64> BinEditorWidget::posAt(const QPoint &pos, bool includeEmptyArea) const
{
    const int xoffset = horizontalScrollBar()->value();
    int x = xoffset + pos.x() - m_margin - m_labelWidth;
    if (!includeEmptyArea && x < 0)
        return std::nullopt;
    int column = columnFromHexX(qMax(0, x));
    const qint64 line = lineAtRow(pos.y() / m_lineHeight);

    // "clear text" area
    const qint64 docSize = documentSize();
    if (x > hexAreaWidth() + m_charWidth/2) {
        x -= hexAreaWidth() + m_charWidth;
        for (column = 0; column < m_bytesPerLine; ++column) {
            const qint64 dataPos = line * m_bytesPerLine + column;
            if (dataPos < 0 || dataPos >= docSize)
                break;
            const QChar qc = displayChar(m_doc->dataAt(dataPos));
            x -= fontMetrics().horizontalAdvance(qc);
            if (x <= 0)
                break;
        }
        if (!includeEmptyArea && x > 0) // right of the text area
            return std::nullopt;
    }

    const qint64 bytePos = line * m_bytesPerLine + column;
    if (!includeEmptyArea && (bytePos < 0 || bytePos >= docSize))
        return std::nullopt;
    return qMin(docSize - 1, bytePos);
}

bool BinEditorWidget::inTextArea(const QPoint &pos) const
{
    int xoffset = horizontalScrollBar()->value();
    int x = xoffset + pos.x() - m_margin - m_labelWidth;
    return (x > hexAreaWidth() + m_charWidth/2);
}

void BinEditorWidget::updateLines(qint64 fromPosition, qint64 toPosition)
{
    const qint64 fromRow = rowOfLine(fromPosition / m_bytesPerLine);
    const qint64 toRow = rowOfLine(toPosition / m_bytesPerLine);
    const int y = qMin(fromRow, toRow) * m_lineHeight;
    const int h = (qAbs(toRow - fromRow) + 1) * m_lineHeight;

    viewport()->update(0, y, viewport()->width(), h);
}

qint64 BinEditorDocument::dataIndexOf(const QByteArray &pattern, qint64 from, bool caseSensitive) const
{
    qint64 trailing = pattern.size();
    if (trailing > m_blockSize)
        return -1;

    QByteArray buffer;
    buffer.resize(m_blockSize + trailing);
    QByteArrayMatcher matcher(pattern);

    qint64 block = from / m_blockSize;
    const qint64 end = qMin<qint64>(from + SearchStride, m_size);
    while (from < end) {
        if (!requestDataAt(block * m_blockSize))
            return -1;
        QByteArray data = blockData(block);
        char *b = buffer.data();
        ::memcpy(b, b + m_blockSize, trailing);
        ::memcpy(b + trailing, data.constData(), m_blockSize);

        if (!caseSensitive)
            buffer = buffer.toLower();

        qint64 pos = matcher.indexIn(buffer, from - (block * m_blockSize) + trailing);
        if (pos >= 0)
            return pos + block * m_blockSize - trailing;
        ++block;
        from = block * m_blockSize - trailing;
    }
    return end == m_size ? -1 : -2;
}

qint64 BinEditorDocument::dataLastIndexOf(const QByteArray &pattern, qint64 from, bool caseSensitive) const
{
    qint64 trailing = pattern.size();
    if (trailing > m_blockSize)
        return -1;

    QByteArray buffer;
    buffer.resize(m_blockSize + trailing);

    if (from == -1)
        from = m_size;
    qint64 block = from / m_blockSize;
    const qint64 lowerBound = qMax<qint64>(0, from - SearchStride);
    while (from > lowerBound) {
        if (!requestDataAt(block * m_blockSize))
            return -1;
        QByteArray data = blockData(block);
        char *b = buffer.data();
        ::memcpy(b + m_blockSize, b, trailing);
        ::memcpy(b, data.constData(), m_blockSize);

        if (!caseSensitive)
            buffer = buffer.toLower();

        qint64 pos = buffer.lastIndexOf(pattern, from - (block * m_blockSize));
        if (pos >= 0)
            return pos + block * m_blockSize;
        --block;
        from = block * m_blockSize + (m_blockSize-1) + trailing;
    }
    return lowerBound == 0 ? -1 : -2;
}

qint64 BinEditorWidget::find(const QByteArray &pattern_arg,
                             qint64 from,
                             QTextDocument::FindFlags findFlags)
{
    if (pattern_arg.isEmpty())
        return 0;

    QByteArray pattern = pattern_arg;

    bool caseSensitiveSearch = (findFlags & QTextDocument::FindCaseSensitively);

    if (!caseSensitiveSearch)
        pattern = pattern.toLower();

    bool backwards = (findFlags & QTextDocument::FindBackward);
    qint64 found = backwards ? m_doc->dataLastIndexOf(pattern, from, caseSensitiveSearch)
                             : m_doc->dataIndexOf(pattern, from, caseSensitiveSearch);

    qint64 foundHex = -1;
    QByteArray hexPattern = calculateHexPattern(pattern_arg);
    if (!hexPattern.isEmpty()) {
        foundHex = backwards ? m_doc->dataLastIndexOf(hexPattern, from)
                             : m_doc->dataIndexOf(hexPattern, from);
    }

    qint64 pos = foundHex == -1 || (found >= 0 && (foundHex == -2 || found < foundHex))
              ? found : foundHex;

    if (pos >= documentSize())
        pos = -1;

    if (pos >= 0) {
        setCursorPosition(pos);
        setCursorPosition(pos + (found == pos ? pattern.size() : hexPattern.size()) - 1, KeepAnchor);
    }
    return pos;
}

qint64 BinEditorWidget::findPattern(const QByteArray &data, const QByteArray &dataHex,
                                    qint64 from, qint64 offset, qint64 *match)
{
    if (m_searchPattern.isEmpty())
        return -1;

    qint64 normal = m_searchPattern.isEmpty()
                        ? -1 : data.indexOf(m_searchPattern, from - offset);
    qint64 hex = m_searchPatternHex.isEmpty()
                     ? -1 : dataHex.indexOf(m_searchPatternHex, from - offset);

    if (normal >= 0 && (hex < 0 || normal < hex)) {
        if (match)
            *match = m_searchPattern.length();
        return normal + offset;
    }
    if (hex >= 0) {
        if (match)
            *match = m_searchPatternHex.length();
        return hex + offset;
    }

    return -1;
}

void BinEditorWidget::updateByteColors()
{
    // One hue per leading nibble, so that a run of bytes shows its shape as a
    // gradient. The hues are spaced by how far apart the eye holds them, not
    // evenly around the circle.
    static const double hues[16] = {360, 23, 50, 65, 77, 103, 130, 142,
                                    150, 163, 184, 209, 232, 254, 294, 328};
    // Every hue has the most chroma at a lightness of its own, and holding all
    // of them at one lightness leaves most far below it, which is what makes a
    // palette look washed out. Each hue is placed where it is most chromatic
    // instead, and pulled back from there only as far as it takes to clear the
    // background the theme brings: a color too near the background in
    // lightness reads as dull however much chroma it carries.
    const double MinimumDistance = 0.40;

    static const std::array<double, 16> peakLightness = [] {
        std::array<double, 16> result = {};
        for (int nibble = 0; nibble < 16; ++nibble)
            result[nibble] = StyleHelper::oklchMostChromaticLightness(hues[nibble]);
        return result;
    }();

    const double backgroundLightness = StyleHelper::oklab(palette().base().color()).lightness;
    const bool darkBackground = backgroundLightness <= 0.5;
    const double nearestAllowed = darkBackground ? backgroundLightness + MinimumDistance
                                                 : backgroundLightness - MinimumDistance;
    for (int nibble = 0; nibble < 16; ++nibble) {
        const double lightness = darkBackground
                                     ? std::max(peakLightness[nibble], nearestAllowed)
                                     : std::min(peakLightness[nibble], nearestAllowed);
        m_leadingNibbleColors[nibble] = StyleHelper::oklchColor(
            {lightness, StyleHelper::oklchFullChroma, hues[nibble]});
    }

    // 00 and ff are the two most common bytes in about any file, and worth
    // telling apart from their neighbours: the filler recedes towards the
    // background, the full byte stands out from everything else in the view.
    // Standing out is why the text color will not do for it: that is what an
    // uncolored byte is already drawn in, and a theme is free to make it a
    // grey that no longer reaches past the hues.
    m_zeroByteColor = StyleHelper::mergedColors(palette().text().color(),
                                                palette().base().color());
    m_fullByteColor = StyleHelper::oklchColor({darkBackground ? 1.0 : 0.0, 0, 0});
}

QColor BinEditorWidget::byteColor(uchar value) const
{
    if (value == 0x00)
        return m_zeroByteColor;
    if (value == 0xff)
        return m_fullByteColor;
    return m_leadingNibbleColors[value >> 4];
}

void BinEditorWidget::drawItems(QPainter *painter, int x, int y, const QString &itemString,
                                const QColor *byteColors, const char *changes)
{
    if (byteColors) {
        const QPen plainPen = painter->pen();
        for (int i = 0; i < m_bytesPerLine; ++i) {
            // The changed-byte background belongs to this column alone, so it
            // is here that a colored glyph on top of it becomes hard to read.
            const bool colored = byteColors[i].isValid() && !(changes && changes[i]);
            painter->setPen(colored ? QPen(byteColors[i]) : plainPen);
            painter->drawText(x + hexColumnOffset(i), y, itemString.mid(i*3, 2));
        }
        painter->setPen(plainPen);
    } else if (m_isMonospacedFont && m_bytesPerGroup == 1) {
        painter->drawText(x, y, itemString);
    } else {
        for (int i = 0; i < m_bytesPerLine; ++i)
            painter->drawText(x + hexColumnOffset(i), y, itemString.mid(i*3, 2));
    }
}

// Drawn character by character, which also means that a right-to-left one
// cannot reorder its neighbours, so the display string is not needed here.
static void drawPrintableChars(QPainter *painter, int x, int y, const QString &printable,
                               const QColor *byteColors)
{
    const QFontMetrics &fm = painter->fontMetrics();
    const QPen plainPen = painter->pen();
    for (int i = 0; i < printable.size(); ++i) {
        if (byteColors)
            painter->setPen(byteColors[i].isValid() ? QPen(byteColors[i]) : plainPen);
        painter->drawText(x, y, printable.mid(i, 1));
        x += fm.horizontalAdvance(printable.at(i));
    }
    painter->setPen(plainPen);
}

static int printableOffset(const QFontMetrics &fm, const QString &printable, int index)
{
    int x = 0;
    for (int i = 0; i < index; ++i)
        x += fm.horizontalAdvance(printable.at(i));
    return x;
}

void BinEditorWidget::drawChanges(QPainter *painter, int x, int y, const char *changes)
{
    const QBrush red(QColor(250, 150, 150));
    for (int i = 0; i < m_bytesPerLine; ++i) {
        if (changes[i]) {
            painter->fillRect(x + hexColumnOffset(i) - m_charWidth / 2, y - m_ascent,
                m_columnWidth, m_lineHeight, red);
        }
    }
    // Two changed bytes on either side of a group boundary are one region.
    if (m_bytesPerGroup > 1) {
        for (int slot = m_bytesPerGroup; slot < m_bytesPerLine; slot += m_bytesPerGroup) {
            const int leftColumn = displayColumn(slot - 1);
            if (changes[leftColumn] && changes[displayColumn(slot)])
                painter->fillRect(groupGapRect(leftColumn, x, y), red);
        }
    }
}

QString BinEditorWidget::addressString(quint64 address)
{
    QChar *addressStringData = m_addressString.data();
    const char *hex = "0123456789abcdef";

    // Take colons into account.
    const int indices[16] = {
        0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 16, 17, 18
    };

    const int addressLen = addressLength();
    for (int b = 0; b < addressLen; ++b) {
        addressStringData[indices[2 * addressLen - 1 - b * 2]] =
            QLatin1Char(hex[(address >> (8 * b)) & 0xf]);
        addressStringData[indices[2 * addressLen - 2 - b * 2]] =
            QLatin1Char(hex[(address >> (8 * b + 4)) & 0xf]);
    }
    return m_addressString;
}

static void paintCursorBorder(QPainter *painter, const QRect &cursorRect)
{
    painter->save();
    QPen borderPen(Qt::red);
    borderPen.setJoinStyle(Qt::MiterJoin);
    painter->setPen(borderPen);
    painter->drawRect(QRectF(cursorRect).adjusted(0.5, 0.5, -0.5, -0.5));
    painter->restore();
}

void BinEditorWidget::paintEvent(QPaintEvent *e)
{
    QPainter painter(viewport());
    // The lowest line in view, where the scan for search hits starts.
    const qint64 firstLine = qMax(qint64(0), lineAtRow(m_addressesUpward ? m_numVisibleLines : 0));
    const int xoffset = horizontalScrollBar()->value();
    const int x1 = -xoffset + m_margin + m_labelWidth - m_charWidth/2 - 1;
    const int x2 = -xoffset + m_margin + m_labelWidth + hexAreaWidth() + m_charWidth/2;
    painter.drawLine(x1, 0, x1, viewport()->height());
    painter.drawLine(x2, 0, x2, viewport()->height());

    int viewport_height = viewport()->height();
    for (int i = 0; i < 8; ++i) {
        int bg_x = -xoffset +  m_margin + m_labelWidth + hexColumnOffset(2 * i + 1);
        QRect r(bg_x - m_charWidth/2, 0, m_columnWidth, viewport_height);
        painter.fillRect(e->rect() & r, palette().alternateBase());
    }

    qint64 matchLength = 0;

    QByteArray patternData, patternDataHex;
    qint64 patternOffset = qMax(qint64(0), firstLine * m_bytesPerLine - m_searchPattern.size());
    if (!m_searchPattern.isEmpty()) {
        patternData = m_doc->dataMid(patternOffset,
                                     (m_numVisibleLines + 1) * m_bytesPerLine
                                         + (firstLine * m_bytesPerLine - patternOffset));
        patternDataHex = patternData;
        if (!m_caseSensitiveSearch)
            patternData = patternData.toLower();
    }

    qint64 foundPatternAt = findPattern(patternData, patternDataHex, patternOffset, patternOffset, &matchLength);

    qint64 selStart, selEnd;
    if (m_cursorPosition >= m_anchorPosition) {
        selStart = m_anchorPosition;
        selEnd = m_cursorPosition;
    } else {
        selStart = m_cursorPosition;
        selEnd = m_anchorPosition;
    }

    QString itemString(m_bytesPerLine*3, QLatin1Char(' '));
    QChar *itemStringData = itemString.data();
    const int maxBytesPerLine = 160;
    QTC_ASSERT(m_bytesPerLine < maxBytesPerLine, return);
    const char *hex = "0123456789abcdef";

    painter.setPen(palette().text().color());
    const QFontMetrics &fm = painter.fontMetrics();
    const qint64 docSize = documentSize();

    // In address order, as the scan for search hits only moves forward.
    for (qint64 n = 0; n <= m_numVisibleLines; ++n) {
        const qint64 i = m_addressesUpward ? m_numVisibleLines - n : n;
        const qint64 line = lineAtRow(i);
        if (line < 0 || line >= m_numLines)
            continue;

        const quint64 lineAddress = baseAddress() + line * m_bytesPerLine;
        qint64 y = i * m_lineHeight + m_ascent;
        if (y - m_ascent > e->rect().bottom() || y + m_descent < e->rect().top())
            continue;

        painter.drawText(-xoffset, i * m_lineHeight + m_ascent,
                         addressString(lineAddress));

        int cursor = -1;
        if (line * m_bytesPerLine <= m_cursorPosition
                && m_cursorPosition < line * m_bytesPerLine + m_bytesPerLine)
            cursor = m_cursorPosition - line * m_bytesPerLine;

        const bool hasData = m_doc->requestDataAt(line * m_bytesPerLine);
        const bool hasOldData = m_doc->requestOldDataAt(line * m_bytesPerLine);
        const bool isOld = hasOldData && !hasData;

        // itemString outlives the line it is filled for.
        for (int c = 0; c < m_bytesPerLine; ++c)
            itemStringData[c*3] = itemStringData[c*3+1] = QLatin1Char(' ');

        QString printable;
        QString printableDisp;

        if (hasData || hasOldData) {
            for (int c = 0; c < m_bytesPerLine; ++c) {
                qint64 pos = line * m_bytesPerLine + c;
                if (pos >= docSize)
                    break;
                const QChar qc = m_doc->isUnreadable(pos)
                                     ? QLatin1Char(' ') : displayChar(m_doc->dataAt(pos, isOld));
                printable += qc;
                printableDisp += qc;
                if (qc.direction() == QChar::Direction::DirR)
                    printableDisp += QChar(0x200E); // Add LRM to avoid reversing RTL text
            }
        } else {
            printableDisp = printable = QString(m_bytesPerLine, QLatin1Char(' '));
        }

        const int text_x = -xoffset + m_margin + m_labelWidth + hexAreaWidth() + m_charWidth;

        QRegion selectionRegion;
        QRect printableSelectionRect;
        char changedString[maxBytesPerLine] = {false};
        QColor columnColors[maxBytesPerLine];
        QColor byteColors[maxBytesPerLine];

        bool isFullySelected = (selStart < selEnd && selStart <= line*m_bytesPerLine && (line+1)*m_bytesPerLine <= selEnd);
        bool somethingChanged = false;
        bool anyByteColored = false;

        if (hasData || hasOldData) {
            int printable_item_x = text_x;
            for (int c = 0; c < m_bytesPerLine; ++c) {
                qint64 pos = line * m_bytesPerLine + c;
                if (pos >= m_doc->m_size)
                    break;
                if (foundPatternAt >= 0 && pos >= foundPatternAt + matchLength)
                    foundPatternAt = findPattern(patternData, patternDataHex, foundPatternAt + matchLength, patternOffset, &matchLength);


                const uchar value = uchar(m_doc->dataAt(pos, isOld));
                const bool unreadable = m_doc->isUnreadable(pos);
                if (unreadable) {
                    itemStringData[c*3] = itemStringData[c*3+1] = QLatin1Char('?');
                } else {
                    itemStringData[c*3] = QLatin1Char(hex[value >> 4]);
                    itemStringData[c*3+1] = QLatin1Char(hex[value & 0xf]);
                }
                if (hasOldData && !isOld && !unreadable
                        && value != uchar(m_doc->dataAt(pos, true))) {
                    changedString[c] = true;
                    somethingChanged = true;
                }

                int item_x = -xoffset +  m_margin + m_labelWidth + hexColumnOffset(c);
                const int printable_item_width = fm.horizontalAdvance(printable.at(c));

                QColor color;
                for (const Markup &m : std::as_const(m_markup)) {
                    if (m.covers(lineAddress + c)) {
                        color = m.color;
                        break;
                    }
                }
                if (foundPatternAt >= 0 && pos >= foundPatternAt && pos < foundPatternAt + matchLength)
                    color = QColor(0xffef0b);

                columnColors[c] = color;
                // A byte that has a background of its own is set apart by that
                // background already, and a colored glyph on top of it is what
                // becomes hard to read.
                if (m_colorBytes && !color.isValid() && !unreadable) {
                    byteColors[c] = byteColor(value);
                    anyByteColored = true;
                }
                if (color.isValid()) {
                    painter.fillRect(item_x - m_charWidth/2, y-m_ascent, m_columnWidth, m_lineHeight, color);
                    painter.fillRect(printable_item_x, y-m_ascent, printable_item_width,
                                     m_lineHeight, color);
                }

                if (!isFullySelected && pos >= selStart && pos <= selEnd) {
                    selectionRegion |= QRect(item_x - m_charWidth/2, y-m_ascent, m_columnWidth, m_lineHeight);
                    printableSelectionRect |= QRect(printable_item_x, y-m_ascent,
                                                    printable_item_width, m_lineHeight);
                }

                printable_item_x += printable_item_width;
            }

            // A markup, a search hit or a selection that spans a group
            // boundary covers the gap between the two groups as well.
            if (m_bytesPerGroup > 1) {
                const int gapBase = -xoffset + m_margin + m_labelWidth;
                for (int slot = m_bytesPerGroup; slot < m_bytesPerLine;
                     slot += m_bytesPerGroup) {
                    const int leftColumn = displayColumn(slot - 1);
                    const int rightColumn = displayColumn(slot);
                    const QColor &color = columnColors[leftColumn];
                    if (color.isValid() && color == columnColors[rightColumn])
                        painter.fillRect(groupGapRect(leftColumn, gapBase, y), color);
                    const qint64 left = line * m_bytesPerLine + leftColumn;
                    const qint64 right = line * m_bytesPerLine + rightColumn;
                    if (isFullySelected
                            || qMin(left, right) < selStart || qMax(left, right) > selEnd)
                        continue;
                    selectionRegion |= groupGapRect(leftColumn, gapBase, y);
                }
            }
        }

        int x = -xoffset +  m_margin + m_labelWidth;

        if (isFullySelected) {
            painter.save();
            painter.fillRect(x - m_charWidth/2, y-m_ascent, hexAreaWidth(), m_lineHeight, palette().highlight());
            painter.setPen(palette().highlightedText().color());
            drawItems(&painter, x, y, itemString);
            painter.restore();
        } else {
            if (somethingChanged)
                drawChanges(&painter, x, y, changedString);
            drawItems(&painter, x, y, itemString, anyByteColored ? byteColors : nullptr,
                      changedString);
            if (!selectionRegion.isEmpty()) {
                painter.save();
                painter.setClipRegion(selectionRegion);
                painter.fillRect(selectionRegion.boundingRect(), palette().highlight());
                painter.setPen(palette().highlightedText().color());
                drawItems(&painter, x, y, itemString);
                painter.restore();
            }
        }

        if (cursor >= 0) {
            int w = fm.boundingRect(itemString.mid(cursor*3, 2)).width();
            QRect cursorRect(x + hexColumnOffset(cursor), y - m_ascent, w + 1, m_lineHeight);
            paintCursorBorder(&painter, cursorRect);
            if (m_hexCursor && m_cursorVisible) {
                if (m_lowNibble)
                    cursorRect.adjust(fm.horizontalAdvance(itemString.left(1)), 0, 0, 0);
                painter.fillRect(cursorRect, Qt::red);
                painter.save();
                painter.setClipRect(cursorRect);
                painter.setPen(Qt::white);
                drawItems(&painter, x, y, itemString);
                painter.restore();
            }
        }

        // What is drawn over the printable text - a selection, the cursor -
        // has to be laid out the way that text was, or it will not line up.
        const auto drawPrintable = [&](const QColor *colors) {
            if (anyByteColored)
                drawPrintableChars(&painter, text_x, y, printable, colors);
            else
                painter.drawText(text_x, y, printableDisp);
        };

        if (isFullySelected) {
                painter.save();
                painter.fillRect(text_x, y-m_ascent, fm.horizontalAdvance(printable), m_lineHeight,
                                 palette().highlight());
                painter.setPen(palette().highlightedText().color());
                drawPrintable(nullptr);
                painter.restore();
        } else {
            drawPrintable(byteColors);
            if (!printableSelectionRect.isEmpty()) {
                painter.save();
                painter.fillRect(printableSelectionRect, palette().highlight());
                painter.setPen(palette().highlightedText().color());
                painter.setClipRect(printableSelectionRect);
                drawPrintable(nullptr);
                painter.restore();
            }
        }

        if (cursor >= 0 && !printable.isEmpty()) {
            QRect cursorRect(text_x + printableOffset(fm, printable, cursor),
                             y-m_ascent,
                             fm.horizontalAdvance(printable.at(cursor)),
                             m_lineHeight);
            if (m_hexCursor || !m_cursorVisible) {
                paintCursorBorder(&painter, cursorRect);
            } else {
                painter.save();
                painter.setClipRect(cursorRect);
                painter.fillRect(cursorRect, Qt::red);
                painter.setPen(Qt::white);
                drawPrintable(nullptr);
                painter.restore();
            }
        }
    }
}

void BinEditorWidget::setCursorPosition(qint64 pos, MoveMode moveMode)
{
    pos = qMin(m_doc->m_size - 1, qMax(qint64(0), pos));
    qint64 oldCursorPosition = m_cursorPosition;

    m_lowNibble = false;
    m_cursorPosition = pos;
    if (moveMode == MoveAnchor) {
        updateLines(m_anchorPosition, oldCursorPosition);
        m_anchorPosition = m_cursorPosition;
    }

    updateLines(oldCursorPosition, m_cursorPosition);
    ensureCursorVisible();
    updateAddressDisplay();
}

void BinEditorWidget::ensureCursorVisible()
{
    QRect cr = cursorRect();
    QRect vr = viewport()->rect();
    if (!vr.contains(cr)) {
        const qint64 cursorLine = displayLine(m_cursorPosition / m_bytesPerLine);
        if (cr.top() < vr.top())
            verticalScrollBar()->setValue(cursorLine);
        else if (cr.bottom() > vr.bottom())
            verticalScrollBar()->setValue(cursorLine - m_numVisibleLines + 1);
    }
}

void BinEditorWidget::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    const std::optional<qint64> pos = posAt(e->pos());
    if (!pos)
        return;
    MoveMode moveMode = e->modifiers() & Qt::ShiftModifier ? KeepAnchor : MoveAnchor;
    setCursorPosition(*pos, moveMode);
    setBlinkingCursorEnabled(true);
    if (m_hexCursor == inTextArea(e->pos())) {
        m_hexCursor = !m_hexCursor;
        updateLines();
    }
}

void BinEditorWidget::mouseMoveEvent(QMouseEvent *e)
{
    if (!(e->buttons() & Qt::LeftButton))
        return;
    const std::optional<qint64> pos = posAt(e->pos());
    if (!pos)
        return;
    setCursorPosition(*pos, KeepAnchor);
    if (m_hexCursor == inTextArea(e->pos())) {
        m_hexCursor = !m_hexCursor;
        updateLines();
    }
    QRect visible = viewport()->rect();
    if (visible.contains(e->pos()))
        m_autoScrollTimer.stop();
    else if (!m_autoScrollTimer.isActive())
        m_autoScrollTimer.start(100, this);
}

void BinEditorWidget::mouseReleaseEvent(QMouseEvent *)
{
    if (m_autoScrollTimer.isActive()) {
        m_autoScrollTimer.stop();
        ensureCursorVisible();
    }
}

void BinEditorWidget::selectAll()
{
    setCursorPosition(0);
    setCursorPosition(documentSize() - 1, KeepAnchor);
}

void BinEditorDocument::clear()
{
    m_baseAddr = 0;
    m_data.clear();
    m_oldData.clear();
    m_modifiedData.clear();
    m_requests.clear();
    m_size = 0;
    m_addressBytes = 4;

    m_unmodifiedState = 0;
    m_undoStack.clear();
    m_redoStack.clear();

    emit cleared();
}

void BinEditorWidget::clear()
{
    init();
    m_cursorPosition = 0;
    verticalScrollBar()->setValue(0);

    updateAddressDisplay();
    viewport()->update();
}

bool BinEditorWidget::event(QEvent *e)
{
    switch (e->type()) {
    case QEvent::KeyPress:
        switch (static_cast<QKeyEvent*>(e)->key()) {
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
            m_hexCursor = !m_hexCursor;
            setBlinkingCursorEnabled(true);
            ensureCursorVisible();
            e->accept();
            return true;
        case Qt::Key_Up:
        case Qt::Key_Down: {
            const int towardEnd = m_addressesUpward ? Qt::Key_Up : Qt::Key_Down;
            if (static_cast<QKeyEvent*>(e)->key() != towardEnd)
                break;
            // Only a cursor that has nowhere left to go asks for the next
            // range. One that is merely in a view scrolled to the end of the
            // document still moves on a line.
            if (m_cursorPosition / m_bytesPerLine < (documentSize() - 1) / m_bytesPerLine)
                break;
            const QScrollBar * const scrollBar = verticalScrollBar();
            const int maximum = scrollBar->maximum();
            const int distanceToEnd = m_addressesUpward ? scrollBar->value()
                                                        : maximum - scrollBar->value();
            if (maximum && distanceToEnd <= 1) {
                m_doc->requestNewRange(baseAddress() + documentSize());
                return true;
            }
            break;
        }
        default:;
        }
        break;
    case QEvent::ToolTip: {
        const QHelpEvent *helpEvent = static_cast<const QHelpEvent *>(e);
        const QString tt = toolTip(helpEvent);
        if (tt.isEmpty())
            QToolTip::hideText();
        else
            QToolTip::showText(helpEvent->globalPos(), tt, this);
        e->accept();
        return true;
    }
    default:
        break;
    }

    return QAbstractScrollArea::event(e);
}

static QString nonBreaking(const QString &text)
{
    QString result = text;
    return result.replace(' ', "&nbsp;");
}

QString BinEditorWidget::toolTip(const QHelpEvent *helpEvent) const
{
    qint64 selStart = selectionStart();
    qint64 selEnd = selectionEnd();
    qint64 byteCount = std::min(8LL, selEnd - selStart + 1);

    // check even position against selection line by line
    bool insideSelection = false;
    qint64 startInLine = selStart;
    do {
        const qint64 lineIndex = startInLine / m_bytesPerLine;
        const qint64 endOfLine = (lineIndex + 1) * m_bytesPerLine - 1;
        const qint64 endInLine = std::min(selEnd, endOfLine);
        const QSize itemSize(m_columnWidth, m_lineHeight);
        const QPoint lineTopLeft = offsetToPos(startInLine);
        if (helpEvent->pos().y() >= lineTopLeft.y()
                && helpEvent->pos().y() < lineTopLeft.y() + m_lineHeight) {
            // Not the bounding box of the two ends: in a reversed group they
            // are not the outermost cells, so it would cover unselected ones.
            QRegion selectionLineRegion;
            for (qint64 offset = startInLine; offset <= endInLine; ++offset)
                selectionLineRegion |= QRect(offsetToPos(offset), itemSize);
            if (selectionLineRegion.contains(helpEvent->pos())) {
                insideSelection = true;
                break;
            }
        }
        startInLine = endInLine + 1;
    } while (startInLine <= selEnd);
    if (!insideSelection) {
        // show popup for byte under cursor
        std::optional<qint64> pos = posAt(helpEvent->pos(), /*includeEmptyArea*/false);
        if (!pos)
            return QString();
        selStart = *pos;
        byteCount = 1;
    }

    for (qint64 pos = selStart; pos < selStart + byteCount; ++pos) {
        const QString reason = m_doc->unreadableReason(pos);
        if (!reason.isEmpty())
            return reason;
    }

    quint64 bigEndianValue, littleEndianValue;
    quint64 bigEndianValueOld, littleEndianValueOld;
    asIntegers(selStart, byteCount, bigEndianValue, littleEndianValue);
    asIntegers(selStart, byteCount, bigEndianValueOld, littleEndianValueOld, true);
    QString littleEndianSigned;
    QString bigEndianSigned;
    QString littleEndianSignedOld;
    QString bigEndianSignedOld;
    int intSize = 0;
    switch (byteCount) {
    case 8: case 7: case 6: case 5:
        littleEndianSigned = QString::number(static_cast<qint64>(littleEndianValue));
        bigEndianSigned = QString::number(static_cast<qint64>(bigEndianValue));
        littleEndianSignedOld = QString::number(static_cast<qint64>(littleEndianValueOld));
        bigEndianSignedOld = QString::number(static_cast<qint64>(bigEndianValueOld));
        intSize = 8;
        break;
    case 4: case 3:
        littleEndianSigned = QString::number(static_cast<qint32>(littleEndianValue));
        bigEndianSigned = QString::number(static_cast<qint32>(bigEndianValue));
        littleEndianSignedOld = QString::number(static_cast<qint32>(littleEndianValueOld));
        bigEndianSignedOld = QString::number(static_cast<qint32>(bigEndianValueOld));
        intSize = 4;
        break;
    case 2:
        littleEndianSigned = QString::number(static_cast<qint16>(littleEndianValue));
        bigEndianSigned = QString::number(static_cast<qint16>(bigEndianValue));
        littleEndianSignedOld = QString::number(static_cast<qint16>(littleEndianValueOld));
        bigEndianSignedOld = QString::number(static_cast<qint16>(bigEndianValueOld));
        intSize = 2;
        break;
    case 1:
        littleEndianSigned = QString::number(static_cast<qint8>(littleEndianValue));
        bigEndianSigned = QString::number(static_cast<qint8>(bigEndianValue));
        littleEndianSignedOld = QString::number(static_cast<qint8>(littleEndianValueOld));
        bigEndianSignedOld = QString::number(static_cast<qint8>(bigEndianValueOld));
        intSize = 1;
        break;
    }

    const quint64 address = baseAddress() + selStart;
    const char tableRowStartC[] = "<tr><td>";
    const char tableRowEndC[] = "</td></tr>";
    const char numericTableRowSepC[] = "</td><td align=\"right\">";

    QString msg;
    QTextStream str(&msg);
    str << "<html><head/><body><p align=\"center\"><b>"
        << Tr::tr("Memory at 0x%1").arg(address, 0, 16) << "</b></p>";

    for (const Markup &m : std::as_const(m_markup)) {
        if (m.covers(address) && !m.toolTip.isEmpty()) {
            str << "<p>" <<  m.toolTip << "</p><br>";
            break;
        }
    }
    const QString msgDecimalUnsigned = nonBreaking(Tr::tr("Decimal unsigned value:"));
    const QString msgDecimalSigned = nonBreaking(Tr::tr("Decimal signed value:"));
    const QString msgOldDecimalUnsigned = nonBreaking(Tr::tr("Previous decimal unsigned value:"));
    const QString msgOldDecimalSigned = nonBreaking(Tr::tr("Previous decimal signed value:"));

    // Table showing little vs. big endian integers for multi-byte
    if (intSize > 1) {
        str << "<table><tr><th>"
            << nonBreaking(Tr::tr("%1-bit Integer Type")).arg(8 * intSize) << "</th><th>"
            << Tr::tr("Little Endian") << "</th><th>" << Tr::tr("Big Endian") << "</th></tr>";
        str << tableRowStartC << msgDecimalUnsigned
            << numericTableRowSepC << littleEndianValue << numericTableRowSepC
            << bigEndianValue << tableRowEndC <<  tableRowStartC << msgDecimalSigned
            << numericTableRowSepC << littleEndianSigned << numericTableRowSepC
            << bigEndianSigned << tableRowEndC;
        if (bigEndianValue != bigEndianValueOld) {
            str << tableRowStartC << msgOldDecimalUnsigned
                << numericTableRowSepC << littleEndianValueOld << numericTableRowSepC
                << bigEndianValueOld << tableRowEndC << tableRowStartC
                << msgOldDecimalSigned << numericTableRowSepC << littleEndianSignedOld
                << numericTableRowSepC << bigEndianSignedOld << tableRowEndC;
        }
        str << "</table>";
    }

    switch (byteCount) {
    case 1:
        // 1 byte: As octal, decimal, etc.
        str << "<table>";
        str << tableRowStartC << msgDecimalUnsigned << numericTableRowSepC
            << littleEndianValue << tableRowEndC;
        if (littleEndianValue & 0x80) {
            str << tableRowStartC << msgDecimalSigned << numericTableRowSepC
                << littleEndianSigned << tableRowEndC;
        }
        str << tableRowStartC << nonBreaking(Tr::tr("Binary value:")) << numericTableRowSepC;
        str.setIntegerBase(2);
        str.setFieldWidth(8);
        str.setPadChar(QLatin1Char('0'));
        str << littleEndianValue;
        str.setFieldWidth(0);
        str << tableRowEndC << tableRowStartC
            << nonBreaking(Tr::tr("Octal value:")) << numericTableRowSepC;
        str.setIntegerBase(8);
        str.setFieldWidth(3);
        str << littleEndianValue << tableRowEndC;
        str.setIntegerBase(10);
        str.setFieldWidth(0);
        if (littleEndianValue != littleEndianValueOld) {
            str << tableRowStartC << msgOldDecimalUnsigned << numericTableRowSepC
                << littleEndianValueOld << tableRowEndC;
            if (littleEndianValueOld & 0x80) {
                str << tableRowStartC << msgOldDecimalSigned << numericTableRowSepC
                    << littleEndianSignedOld << tableRowEndC;
            }
            str << tableRowStartC << nonBreaking(Tr::tr("Previous binary value:"))
                << numericTableRowSepC;
            str.setIntegerBase(2);
            str.setFieldWidth(8);
            str << littleEndianValueOld;
            str.setFieldWidth(0);
            str << tableRowEndC << tableRowStartC << nonBreaking(Tr::tr("Previous octal value:"))
                << numericTableRowSepC;
            str.setIntegerBase(8);
            str.setFieldWidth(3);
            str << littleEndianValueOld << tableRowEndC;
        }
        str.setIntegerBase(10);
        str.setFieldWidth(0);
        str << "</table>";
        break;
    // Double value
    case sizeof(double): {
        str << "<br><table>";
        double doubleValue, doubleValueOld;
        asDouble(selStart, doubleValue, false);
        asDouble(selStart, doubleValueOld, true);
        //: %1 - double
        str << tableRowStartC << nonBreaking(Tr::tr("%1 value:")).arg("<i>double</i>") << numericTableRowSepC
            << doubleValue << tableRowEndC;
        if (doubleValue != doubleValueOld)
            //: %1 - double
            str << tableRowStartC << nonBreaking(Tr::tr("Previous %1 value:")).arg("<i>double</i>") << numericTableRowSepC
                << doubleValueOld << tableRowEndC;
        str << "</table>";
    }
    break;
    // Float value
    case sizeof(float): {
        str << "<br><table>";
        float floatValue, floatValueOld;
        asFloat(selStart, floatValue, false);
        asFloat(selStart, floatValueOld, true);
        //: %1 - float
        str << tableRowStartC << nonBreaking(Tr::tr("%1 value:")).arg("<i>float</i>") << numericTableRowSepC
            << floatValue << tableRowEndC;
        if (floatValue != floatValueOld)
            //: %1 - float
            str << tableRowStartC << nonBreaking(Tr::tr("Previous %1 value:")).arg("<i>float</i>") << numericTableRowSepC
                << floatValueOld << tableRowEndC;

        str << "</table>";
    }
    break;
    }
    str << "</body></html>";
    return msg;
}

void BinEditorWidget::keyPressEvent(QKeyEvent *e)
{
    MoveMode moveMode = e->modifiers() & Qt::ShiftModifier ? KeepAnchor : MoveAnchor;
    bool ctrlPressed = e->modifiers() & Qt::ControlModifier;
    const qint64 lineDown = m_addressesUpward ? -m_bytesPerLine : m_bytesPerLine;
    switch (e->key()) {
    case Qt::Key_Up:
        if (ctrlPressed)
            verticalScrollBar()->triggerAction(QScrollBar::SliderSingleStepSub);
        else
            setCursorPosition(m_cursorPosition - lineDown, moveMode);
        break;
    case Qt::Key_Down:
        if (ctrlPressed)
            verticalScrollBar()->triggerAction(QScrollBar::SliderSingleStepAdd);
        else
            setCursorPosition(m_cursorPosition + lineDown, moveMode);
        break;
    case Qt::Key_Right:
        setCursorPosition(steppedCursorPosition(1), moveMode);
        break;
    case Qt::Key_Left:
        setCursorPosition(steppedCursorPosition(-1), moveMode);
        break;
    case Qt::Key_PageUp:
    case Qt::Key_PageDown: {
        const qint64 row = qMax(qint64(0), rowOfLine(m_cursorPosition / m_bytesPerLine));
        verticalScrollBar()->triggerAction(e->key() == Qt::Key_PageUp ?
                                           QScrollBar::SliderPageStepSub : QScrollBar::SliderPageStepAdd);
        if (!ctrlPressed)
            setCursorPosition(lineAtRow(row) * m_bytesPerLine + m_cursorPosition % m_bytesPerLine,
                              moveMode);
        break;
    }
    case Qt::Key_Home:
    case Qt::Key_End: {
        const bool toEnd = e->key() == Qt::Key_End;
        qint64 pos;
        if (ctrlPressed) {
            pos = toEnd ? documentSize() : 0;
        } else {
            const int slot = toEnd ? m_bytesPerLine - 1 : 0;
            pos = m_cursorPosition / m_bytesPerLine * m_bytesPerLine
                  + (m_hexCursor ? displayColumn(slot) : slot);
        }
        setCursorPosition(pos, moveMode);
        break;
    }
    default: {
        if (m_readOnly || ctrlPressed)
            break;
        QString text = e->text();
        for (int i = 0; i < text.size(); ++i) {
            QChar c = text.at(i);
            if (m_hexCursor) {
                c = c.toLower();
                int nibble = -1;
                if (c.unicode() >= 'a' && c.unicode() <= 'f')
                    nibble = c.unicode() - 'a' + 10;
                else if (c.unicode() >= '0' && c.unicode() <= '9')
                    nibble = c.unicode() - '0';
                if (nibble < 0)
                    continue;
                if (m_lowNibble) {
                    m_doc->changeData(m_cursorPosition, nibble + (m_doc->dataAt(m_cursorPosition) & 0xf0));
                    m_lowNibble = false;
                    setCursorPosition(steppedCursorPosition(1));
                } else {
                    m_doc->changeData(m_cursorPosition, (nibble << 4) + (m_doc->dataAt(m_cursorPosition) & 0x0f), true);
                    m_lowNibble = true;
                    updateLines();
                }
            } else {
                if (c.unicode() >= 128 || !c.isPrint())
                    continue;
                m_doc->changeData(m_cursorPosition, c.unicode(), m_cursorPosition + 1);
                setCursorPosition(m_cursorPosition + 1);
            }
            setBlinkingCursorEnabled(true);
        }
    }
    }

    e->accept();
}

void BinEditorWidget::zoomF(float delta)
{
    float step = 10.f * delta;
    // Ensure we always zoom a minimal step in-case the resolution is more than 16x
    if (step > 0 && step < 1)
        step = 1;
    else if (step < 0 && step > -1)
        step = -1;

    const int newZoom = TextEditor::globalFontSettings().increaseFontZoom(int(step));

    FadingIndicator::showText(this,
                              Tr::tr("Zoom: %1%").arg(newZoom),
                              Utils::FadingIndicator::SmallText);
}

void BinEditorWidget::copy(bool raw)
{
    const qint64 selStart = selectionStart();
    const qint64 selEnd = selectionEnd();
    const qint64 selectionLength = selEnd - selStart + 1;
    if (selectionLength >> 22) {
        QMessageBox::warning(this, Tr::tr("Copying Failed"),
                             Tr::tr("You cannot copy more than 4 MB of binary data."));
        return;
    }
    QByteArray data = m_doc->dataMid(selStart, selectionLength);
    if (raw) {
        data.replace(0, ' ');
        const TextEncoding encoding = m_encoding.isValid() ? m_encoding : TextEncoding(TextEncoding::Latin1);
        setClipboardAndSelection(encoding.decode(data));
        return;
    }
    QString hexString;
    const char * const hex = "0123456789abcdef";
    hexString.reserve(3 * data.size());
    for (qint64 i = 0; i < data.size(); ++i) {
        const uchar val = static_cast<uchar>(data[i]);
        hexString.append(QLatin1Char(hex[val >> 4])).append(QLatin1Char(hex[val & 0xf])).append(QLatin1Char(' '));
    }
    hexString.chop(1);
    setClipboardAndSelection(hexString);
}

void BinEditorWidget::highlightSearchResults(const QByteArray &pattern, QTextDocument::FindFlags findFlags)
{
    if (m_searchPattern == pattern)
        return;
    m_searchPattern = pattern;
    m_caseSensitiveSearch = (findFlags & QTextDocument::FindCaseSensitively);
    if (!m_caseSensitiveSearch)
        m_searchPattern = m_searchPattern.toLower();
    m_searchPatternHex = calculateHexPattern(pattern);
    viewport()->update();
}

void BinEditorDocument::changeData(qint64 position, uchar character, bool highNibble)
{
    if (!requestDataAt(position))
        return;
    m_redoStack.clear();
    if (m_unmodifiedState > m_undoStack.size())
        m_unmodifiedState = -1;
    BinEditorEditCommand cmd{int(position), (uchar) dataAt(position), highNibble};
    if (!highNibble
            && !m_undoStack.isEmpty()
            && m_undoStack.top().position == position
            && m_undoStack.top().highNibble) {
        // compress
        cmd.character = m_undoStack.top().character;
        m_undoStack.pop();
    }

    changeDataAt(position, (char) character);
    bool emitModificationChanged = (m_undoStack.size() == m_unmodifiedState);
    m_undoStack.push(cmd);
    if (emitModificationChanged)
        emit changed();

    if (m_undoStack.size() == 1)
        emit undoAvailable(true);
}

void BinEditorDocument::undo()
{
    if (m_undoStack.isEmpty())
        return;
    bool emitModificationChanged = (m_undoStack.size() == m_unmodifiedState);
    BinEditorEditCommand cmd = m_undoStack.pop();
    emitModificationChanged |= (m_undoStack.size() == m_unmodifiedState);
    uchar c = dataAt(cmd.position);
    changeDataAt(cmd.position, (char)cmd.character);
    cmd.character = c;
    m_redoStack.push(cmd);
    emit cursorWanted(cmd.position);
    if (emitModificationChanged)
        emit changed();
    if (m_undoStack.isEmpty())
        emit undoAvailable(false);
    if (m_redoStack.size() == 1)
        emit redoAvailable(true);
}

void BinEditorDocument::redo()
{
    if (m_redoStack.isEmpty())
        return;
    BinEditorEditCommand cmd = m_redoStack.pop();
    uchar c = dataAt(cmd.position);
    changeDataAt(cmd.position, (char)cmd.character);
    cmd.character = c;
    bool emitModificationChanged = (m_undoStack.size() == m_unmodifiedState);
    m_undoStack.push(cmd);
    emit cursorWanted(cmd.position + 1);
    if (emitModificationChanged)
        emit changed();
    if (m_undoStack.size() == 1)
        emit undoAvailable(true);
    if (m_redoStack.isEmpty())
        emit redoAvailable(false);
}

void BinEditorWidget::contextMenuEvent(QContextMenuEvent *event)
{
    const qint64 selStart = selectionStart();
    const qint64 byteCount = selectionEnd() - selStart + 1;

    QPointer<QMenu> contextMenu(new QMenu(this));

    auto copyAsciiAction = new QAction(Tr::tr("Copy Selection as ASCII Characters"), contextMenu);
    auto copyHexAction = new QAction(Tr::tr("Copy Selection as Hex Values"), contextMenu);
    auto copyBeValue = new QAction(contextMenu);
    auto copyLeValue = new QAction(contextMenu);
    auto jumpToBeAddressHereAction = new QAction(contextMenu);
    auto jumpToBeAddressNewWindowAction = new QAction(contextMenu);
    auto jumpToLeAddressHereAction = new QAction(contextMenu);
    auto jumpToLeAddressNewWindowAction = new QAction(contextMenu);
    auto addWatchpointAction = new QAction(Tr::tr("Set Data Breakpoint on Selection"), contextMenu);
    contextMenu->addAction(copyAsciiAction);
    contextMenu->addAction(copyHexAction);
    contextMenu->addAction(addWatchpointAction);

    addWatchpointAction->setEnabled(byteCount > 0 && byteCount <= 32);

    quint64 beAddress = 0;
    quint64 leAddress = 0;
    if (byteCount <= 8) {
        asIntegers(selStart, byteCount, beAddress, leAddress);
        copyBeValue->setText(Tr::tr("Copy 0x%1").arg(QString::number(beAddress, 16)));
        contextMenu->addAction(copyBeValue);
        // If the menu entries would be identical, show only one of them.
        if (beAddress != leAddress) {
            copyLeValue->setText(Tr::tr("Copy 0x%1").arg(QString::number(leAddress, 16)));
            contextMenu->addAction(copyLeValue);
        }
        setupJumpToMenuAction(contextMenu, jumpToBeAddressHereAction,
                              jumpToBeAddressNewWindowAction, beAddress);

        if (beAddress != leAddress) {
            setupJumpToMenuAction(contextMenu, jumpToLeAddressHereAction,
                                  jumpToLeAddressNewWindowAction, leAddress);
        }
    } else {
        jumpToBeAddressHereAction->setText(Tr::tr("Jump to Address in This Window"));
        jumpToBeAddressNewWindowAction->setText(Tr::tr("Jump to Address in New Window"));
        copyBeValue->setText(Tr::tr("Copy Value"));
        jumpToBeAddressHereAction->setEnabled(false);
        jumpToBeAddressNewWindowAction->setEnabled(false);
        copyBeValue->setEnabled(false);
        contextMenu->addAction(copyBeValue);
        contextMenu->addAction(jumpToBeAddressHereAction);
        contextMenu->addAction(jumpToBeAddressNewWindowAction);
    }

    contextMenu->addSeparator();
    QMenu *groupMenu = contextMenu->addMenu(Tr::tr("Group Bytes"));
    auto groupActions = new QActionGroup(contextMenu);
    for (const int groupSize : {1, 2, 4, 8}) {
        QAction *groupAction = groupMenu->addAction(groupSize == 1
                                                        ? Tr::tr("Single Bytes")
                                                        : Tr::tr("%n Bytes", nullptr, groupSize));
        groupAction->setCheckable(true);
        groupAction->setData(groupSize);
        groupActions->addAction(groupAction);
        groupAction->setChecked(m_bytesPerGroup == groupSize);
    }
    auto reverseAction = new QAction(Tr::tr("Little-Endian Byte Order"), contextMenu);
    reverseAction->setCheckable(true);
    reverseAction->setChecked(displaySettings().reverseGroupBytes());
    reverseAction->setEnabled(m_bytesPerGroup > 1);
    contextMenu->addAction(reverseAction);

    auto colorAction = new QAction(Tr::tr("Color Bytes by Value"), contextMenu);
    colorAction->setCheckable(true);
    colorAction->setChecked(m_colorBytes);
    contextMenu->addAction(colorAction);

    auto upwardAction = new QAction(Tr::tr("Addresses Increase Upward"), contextMenu);
    upwardAction->setCheckable(true);
    upwardAction->setChecked(m_addressesUpward);
    contextMenu->addAction(upwardAction);

    QAction *action = contextMenu->exec(event->globalPos());
    if (!contextMenu)
        return;

    if (action == copyAsciiAction)
        copy(true);
    else if (action == copyHexAction)
        copy(false);
    else if (action == copyBeValue)
        setClipboardAndSelection("0x" + QString::number(beAddress, 16));
    else if (action == copyLeValue)
        setClipboardAndSelection("0x" + QString::number(leAddress, 16));
    else if (action == jumpToBeAddressHereAction)
        jumpToAddress(beAddress);
    else if (action == jumpToLeAddressHereAction)
        jumpToAddress(leAddress);
    else if (action == jumpToBeAddressNewWindowAction)
        m_doc->requestNewWindow(beAddress);
    else if (action == jumpToLeAddressNewWindowAction)
        m_doc->requestNewWindow(leAddress);
    else if (action == addWatchpointAction)
        m_doc->requestWatchPoint(baseAddress() + selStart, byteCount);
    else if (action == reverseAction)
        displaySettings().setGrouping(m_bytesPerGroup, reverseAction->isChecked());
    else if (action == colorAction)
        displaySettings().setColorBytes(colorAction->isChecked());
    else if (action == upwardAction)
        displaySettings().setAddressesUpward(upwardAction->isChecked());
    else if (action && action->actionGroup() == groupActions)
        displaySettings().setGrouping(action->data().toInt(), displaySettings().reverseGroupBytes());
    delete contextMenu;
}

void BinEditorWidget::setupJumpToMenuAction(QMenu *menu, QAction *actionHere,
                                      QAction *actionNew, quint64 addr)
{
    actionHere->setText(Tr::tr("Jump to Address 0x%1 in This Window")
                        .arg(QString::number(addr, 16)));
    actionNew->setText(Tr::tr("Jump to Address 0x%1 in New Window")
                        .arg(QString::number(addr, 16)));
    menu->addAction(actionHere);
    menu->addAction(actionNew);
    if (!m_canRequestNewWindow)
        actionNew->setEnabled(false);
}

void BinEditorWidget::jumpToAddress(quint64 address)
{
    if (address >= baseAddress() && address < baseAddress() + documentSize())
        setCursorPosition(address - baseAddress());
    else
        m_doc->requestNewRange(address);
}

// Selects the bytes from begin up to end.
void BinEditorWidget::selectAddresses(quint64 begin, quint64 end)
{
    if (end <= begin)
        return;
    jumpToAddress(begin);
    setCursorPosition(qint64(end - 1 - baseAddress()), KeepAnchor);
}

void BinEditorWidget::setEncoding(const TextEncoding &encoding)
{
    if (encoding == m_encoding)
        return;
    m_encoding = encoding;
    ICore::settings()->setValue(C_ENCODING_SETTING, encoding.name());
    viewport()->update();
    emit encodingChanged();
}

QByteArray BinEditorWidget::toByteArray(const QString &s) const
{
    if (m_encoding.isValid())
        return m_encoding.encode(s);
    return s.toLatin1();
}

void BinEditorDocument::updateContents()
{
    m_oldData = m_data;
    m_data.clear();
    m_modifiedData.clear();
    m_requests.clear();
    for (auto it = m_oldData.constBegin(), et = m_oldData.constEnd(); it != et; ++it)
        fetchData(m_baseAddr + it.key());
}

QPoint BinEditorWidget::offsetToPos(qint64 offset) const
{
    const int x = -horizontalScrollBar()->value() + m_margin + m_labelWidth
                  + hexColumnOffset(offset % m_bytesPerLine);
    const int y = rowOfLine(offset / m_bytesPerLine) * m_lineHeight;
    return QPoint(x, y);
}

void BinEditorWidget::asFloat(qint64 offset, float &value, bool old) const
{
    value = 0;
    const QByteArray data = m_doc->dataMid(offset, sizeof(float), old);
    QTC_ASSERT(data.size() ==  sizeof(float), return);
    const float *f = reinterpret_cast<const float *>(data.constData());
    value = *f;
}

void BinEditorWidget::asDouble(qint64 offset, double &value, bool old) const
{
    value = 0;
    const QByteArray data = m_doc->dataMid(offset, sizeof(double), old);
    QTC_ASSERT(data.size() ==  sizeof(double), return);
    const double *f = reinterpret_cast<const double *>(data.constData());
    value = *f;
}

void BinEditorWidget::asIntegers(qint64 offset, qint64 count, quint64 &bigEndianValue,
                                 quint64 &littleEndianValue, bool old) const
{
    bigEndianValue = littleEndianValue = 0;
    const QByteArray &data = m_doc->dataMid(offset, count, old);
    for (qint64 pos = 0; pos < data.size(); ++pos) {
        const quint64 val = static_cast<quint64>(data.at(pos)) & 0xff;
        littleEndianValue += val << (pos * 8);
        bigEndianValue += val << ((count - pos - 1) * 8);
    }
}

void BinEditorWidget::setMarkup(const QList<Markup> &markup)
{
    m_markup = markup;
    viewport()->update();
}

class BinEditorFind final : public IFindSupport
{
public:
    BinEditorFind(BinEditorWidget *widget)
    {
        m_widget = widget;
    }

    bool supportsReplace() const final { return false; }
    QString currentFindString() const final { return {}; }
    QString completedFindString() const final { return {}; }

    FindFlags supportedFindFlags() const final
    {
        return FindBackward | FindCaseSensitively;
    }

    void resetIncrementalSearch() final
    {
        m_incrementalStartPos = m_contPos = -1;
        m_incrementalWrappedState = false;
    }

    void rehighlightAll()
    {
        findIncremental(m_lastText, m_lastFindFlags);
    }

    void highlightAll(const QString &txt, FindFlags findFlags) final
    {
        m_lastText = txt;
        m_lastFindFlags = findFlags;
        m_widget->highlightSearchResults(
            m_widget->toByteArray(txt), Utils::textDocumentFlagsForFindFlags(findFlags));
    }

    void clearHighlights() final
    {
        m_widget->highlightSearchResults(QByteArray());
    }

    qint64 find(const QByteArray &pattern, qint64 pos, FindFlags findFlags, bool *wrapped)
    {
        if (wrapped)
            *wrapped = false;
        if (pattern.isEmpty()) {
            m_widget->setCursorPosition(pos);
            return pos;
        }

        qint64 res = m_widget->find(pattern, pos, Utils::textDocumentFlagsForFindFlags(findFlags));
        if (res < 0) {
            pos = (findFlags & FindBackward) ? -1 : 0;
            res = m_widget->find(pattern, pos, Utils::textDocumentFlagsForFindFlags(findFlags));
            if (res < 0)
                return res;
            if (wrapped)
                *wrapped = true;
        }
        return res;
    }

    Result findIncremental(const QString &txt, FindFlags findFlags) final
    {
        QByteArray pattern = m_widget->toByteArray(txt);
        if (txt != m_lastText)
            resetIncrementalSearch(); // Because we don't search for nibbles.
        m_lastText = txt;
        m_lastFindFlags = findFlags;
        if (m_incrementalStartPos < 0)
            m_incrementalStartPos = m_widget->selectionStart();
        if (m_contPos == -1)
            m_contPos = m_incrementalStartPos;
        bool wrapped;
        qint64 found = find(pattern, m_contPos, findFlags, &wrapped);
        if (wrapped != m_incrementalWrappedState && (found >= 0)) {
            m_incrementalWrappedState = wrapped;
            showWrapIndicator(m_widget);
        }
        Result result;
        if (found >= 0) {
            result = Found;
            m_widget->highlightSearchResults(pattern,
                                             Utils::textDocumentFlagsForFindFlags(findFlags));
            m_contPos = -1;
        } else {
            if (found == -2) {
                result = NotYetFound;
                m_contPos += findFlags & FindBackward ? -SearchStride : SearchStride;
            } else {
                result = NotFound;
                m_contPos = -1;
                m_widget->highlightSearchResults(QByteArray(), {});
            }
        }
        return result;
    }

    Result findStep(const QString &txt, FindFlags findFlags) final
    {
        QByteArray pattern = m_widget->toByteArray(txt);
        bool wasReset = (m_incrementalStartPos < 0);
        if (m_contPos == -1) {
            m_contPos = m_widget->cursorPosition() + 1;
            if (findFlags & FindBackward)
                m_contPos = m_widget->selectionStart()-1;
        }
        bool wrapped;
        qint64 found = find(pattern, m_contPos, findFlags, &wrapped);
        if (wrapped)
            showWrapIndicator(m_widget);
        Result result;
        if (found >= 0) {
            result = Found;
            m_incrementalStartPos = found;
            m_contPos = -1;
            if (wasReset) {
                m_widget->highlightSearchResults(pattern,
                                                 Utils::textDocumentFlagsForFindFlags(findFlags));
            }
        } else if (found == -2) {
            result = NotYetFound;
            m_contPos += findFlags & FindBackward ? -SearchStride : SearchStride;
        } else {
            result = NotFound;
            m_contPos = -1;
        }

        return result;
    }

private:
    BinEditorWidget *m_widget;
    qint64 m_incrementalStartPos = -1;
    qint64 m_contPos = -1; // Only valid if last result was NotYetFound.
    bool m_incrementalWrappedState = false;
    QString m_lastText;
    FindFlags m_lastFindFlags;
};


#ifdef WITH_TESTS

// Builds a binary blob with `count` occurrences of `needle`, each preceded by
// NUL padding, and records their offsets. Mimics QTCREATORBUG-21473, where a
// binary file (an ELF with embedded GLSL shaders) was searched for "#version".
static QByteArray makeHaystack(const QByteArray &needle, int count, QList<qint64> *offsets)
{
    QByteArray data;
    for (int i = 0; i < count; ++i) {
        data += QByteArray(40, '\0');
        offsets->append(data.size());
        data += needle + " 330\n";
    }
    data += QByteArray(40, '\0');
    return data;
}

// The left padding of a cell, which no hex digit is drawn over, so that a
// glyph cannot stand in for the background the cell is drawn on.
static QColor cellColor(BinEditorWidget &widget, int line, int column)
{
    QImage image(widget.viewport()->size(), QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    widget.viewport()->render(&image);
    return image.pixelColor(widget.m_margin + widget.m_labelWidth
                                + widget.hexColumnOffset(column) - widget.m_charWidth / 2 + 1,
                            line * widget.m_lineHeight + widget.m_lineHeight / 2);
}

static QImage cellImage(BinEditorWidget &widget, int line, int column)
{
    QImage image(widget.viewport()->size(), QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    widget.viewport()->render(&image);
    return image.copy(widget.m_margin + widget.m_labelWidth
                          + widget.hexColumnOffset(column) - widget.m_charWidth / 2,
                      line * widget.m_lineHeight, widget.m_columnWidth, widget.m_lineHeight);
}

// A cell a digit is drawn into is no longer of one color.
static bool cellIsBlank(BinEditorWidget &widget, int line, int column)
{
    const QImage cell = cellImage(widget, line, column);
    for (int y = 0; y < cell.height(); ++y) {
        for (int x = 0; x < cell.width(); ++x) {
            if (cell.pixel(x, y) != cell.pixel(0, 0))
                return false;
        }
    }
    return true;
}

class BinEditorTest final : public QObject
{
    Q_OBJECT

private slots:
    // QTCREATORBUG-21473: searching a binary file crashed when searching past
    // the last match. Verify the low-level find returns the expected offsets
    // and, crucially, a plain "not found" (not a crash) beyond the last match.
    void testFindPastLastMatch()
    {
        const QByteArray needle = "#version";
        QList<qint64> offsets;
        const QByteArray data = makeHaystack(needle, 3, &offsets);

        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(data).has_value());
        BinEditorWidget widget(document);

        qint64 pos = 0;
        for (qint64 expected : std::as_const(offsets)) {
            const qint64 found = widget.find(needle, pos, {});
            QCOMPARE(found, expected);
            pos = found + 1;
        }
        // Searching beyond the last match must report "not found", not crash.
        QCOMPARE(widget.find(needle, pos, {}), qint64(-1));
        // A fresh search from the top still finds the first match.
        QCOMPARE(widget.find(needle, 0, {}), offsets.first());
    }

    // Drive the find toolbar's "Find Next" (findStep) far more often than there
    // are matches: it must keep wrapping around without crashing, which is the
    // exact interaction reported in QTCREATORBUG-21473.
    void testFindStepWrapsAround()
    {
        const QByteArray needle = "#version";
        QList<qint64> offsets;
        const QByteArray data = makeHaystack(needle, 3, &offsets);

        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(data).has_value());
        BinEditorWidget widget(document);
        BinEditorFind finder(&widget);

        int foundCount = 0;
        for (int i = 0; i < 4 * offsets.size(); ++i) {
            if (finder.findStep(QString::fromLatin1(needle), {}) == IFindSupport::Found)
                ++foundCount;
        }
        // Every step resolves (data is fully in memory) and wraps around, so it
        // keeps finding matches instead of getting stuck or crashing.
        QCOMPARE(foundCount, 4 * offsets.size());
    }

    // QTCREATORBUG-12996: Find in a debugger memory view (a lazily backed
    // region, not a preloaded file) flooded the debugger with repeated
    // -data-read-memory calls. Drive the same fetch API the MemoryAgent uses
    // and verify each memory block is fetched at most once.
    void testFindDoesNotRefetchMemory()
    {
        const int blockSize = 4096;
        const qint64 blocks = 1024; // 4 MB region, spanning several SearchStrides.
        const qint64 size = qint64(blockSize) * blocks;

        // The "device memory": needle placed in the last block, so a forward
        // search must scan the whole region.
        const QByteArray needle = "NEEDLE";
        QByteArray mem(size, '\0');
        const qint64 needlePos = size - blockSize + 100;
        mem.replace(needlePos, needle.size(), needle);

        auto document = std::make_shared<BinEditorDocument>();
        document->setSizes(0, size, blockSize);

        // Mimic the debugger: on a fetch request, count it per address and
        // deliver the block synchronously.
        QMap<quint64, int> fetchCount;
        document->m_fetchDataHandler = [&](quint64 addr) {
            ++fetchCount[addr];
            document->addData(addr, mem.mid(qint64(addr), blockSize));
        };

        BinEditorWidget widget(document);
        BinEditorFind finder(&widget);

        // Drive "Find Next" until the needle is found (crossing several
        // strides), the same way the find toolbar re-invokes on NotYetFound.
        int steps = 0;
        IFindSupport::Result r = IFindSupport::NotYetFound;
        while (r == IFindSupport::NotYetFound && steps < 1000) {
            r = finder.findStep(QString::fromLatin1(needle), {});
            ++steps;
        }
        QCOMPARE(r, IFindSupport::Found);

        // Re-search over now-cached data a few times: must not re-fetch.
        for (int i = 0; i < 5; ++i)
            widget.find(needle, 0, {});

        QVERIFY(!fetchCount.isEmpty()); // The region really was lazily backed.
        int maxFetches = 0;
        for (int c : std::as_const(fetchCount))
            maxFetches = qMax(maxFetches, c);
        QCOMPARE(maxFetches, 1); // No block fetched twice: no flood.
    }

    // We are the editor of last resort for a path with no detectable MIME type,
    // so we are the one to tell the user that the file is not there at all.
    void testOpenMissingFile()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const FilePath dir = FilePath::fromString(tempDir.path());

        const FilePath missing = dir / "missing";
        QVERIFY(!missing.exists());
        auto document = std::make_shared<BinEditorDocument>();
        const Result<> missingResult = document->open(missing, missing);
        QVERIFY(!missingResult);
        QCOMPARE(
            missingResult.error(),
            Tr::tr("File \"%1\" does not exist.").arg(missing.toUserOutput()));

        const FilePath empty = dir / "empty";
        QVERIFY(empty.writeFileContents({}));
        QVERIFY(empty.exists());
        const Result<> emptyResult = document->open(empty, empty);
        QVERIFY(!emptyResult);
        QCOMPARE(emptyResult.error(), Tr::tr("The Binary Editor cannot open empty files."));
    }

    // The byte-to-x mapping of the grouped hex column and the hit test that
    // inverts it have to agree, for every grouping and both byte orders, and
    // together they have to fill exactly the announced hex area.
    void testGroupedColumnGeometry()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);
        QVERIFY(widget.m_columnWidth > 0);

        for (const int group : {1, 2, 4, 8}) {
            for (const bool reverse : {false, true}) {
                widget.m_bytesPerGroup = group;
                widget.m_reverseGroupBytes = group > 1 && reverse;
                const QByteArray tag = QByteArray::number(group) + (reverse ? " reversed" : "");

                QList<int> slotOffsets;
                int rightmost = 0;
                for (int column = 0; column < widget.m_bytesPerLine; ++column) {
                    const int x = widget.hexColumnOffset(column);
                    QVERIFY2(!slotOffsets.contains(x), tag.constData());
                    slotOffsets.append(x);
                    rightmost = qMax(rightmost, x + widget.m_columnWidth);
                    // A click in the middle of a slot lands on the byte drawn there.
                    QCOMPARE(widget.columnFromHexX(x + widget.m_columnWidth / 2), column);
                    // The offset used for the tooltip hit test is the same one.
                    QCOMPARE(widget.offsetToPos(column).x(),
                             widget.m_margin + widget.m_labelWidth + x);
                }
                QCOMPARE(rightmost, widget.hexAreaWidth());
            }
        }
    }

    // With a little-endian display the cursor follows what the user sees:
    // Right moves to the byte drawn next to the right, across group and line
    // boundaries, not to the next address.
    void testGroupedCursorMovement()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);
        QCOMPARE(widget.m_bytesPerLine, 16);

        // What Key_Left and Key_Right do.
        const auto step = [&widget](qint64 from, int delta) {
            widget.setCursorPosition(from);
            widget.setCursorPosition(widget.steppedCursorPosition(delta));
            return widget.m_cursorPosition;
        };

        widget.m_bytesPerGroup = 4;
        widget.m_reverseGroupBytes = false;
        QCOMPARE(step(3, 1), qint64(4));

        widget.m_reverseGroupBytes = true;
        // Line 0 is drawn as 3 2 1 0 7 6 5 4 11 10 9 8 15 14 13 12.
        QCOMPARE(step(3, 1), qint64(2));    // within the group
        QCOMPARE(step(4, 1), qint64(11));   // on into the next group
        QCOMPARE(step(4, -1), qint64(5));
        QCOMPARE(step(12, 1), qint64(19));  // on into the next line
        QCOMPARE(step(19, -1), qint64(12));
        // Nothing is drawn beyond the first and the last cell, so the cursor
        // stays where it is instead of being clamped back into the line.
        QCOMPARE(step(3, -1), qint64(3));
        QCOMPARE(step(60, 1), qint64(60));

        const auto keyPress = [&widget](int key, const QString &text = {}) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier, text);
            QCoreApplication::sendEvent(&widget, &event);
            return widget.m_cursorPosition;
        };

        // Home and End go to the ends of the line as displayed.
        widget.setCursorPosition(6);
        QCOMPARE(keyPress(Qt::Key_Home), qint64(3));
        QCOMPARE(keyPress(Qt::Key_End), qint64(12));
        QCOMPARE(keyPress(Qt::Key_Right), qint64(19));

        // A byte typed in full advances the same way.
        widget.setCursorPosition(3);
        QCOMPARE(keyPress(Qt::Key_A, "a"), qint64(3)); // still the high nibble
        QCOMPARE(keyPress(Qt::Key_1, "1"), qint64(2));
        QCOMPARE(uchar(widget.m_doc->dataAt(3)), uchar(0xa1));

        // The text column is unaffected: it is always drawn in address order.
        widget.m_hexCursor = false;
        QCOMPARE(step(3, 1), qint64(4));

        // A last line that stops mid-group has slots with no byte in them.
        auto shortDocument = std::make_shared<BinEditorDocument>();
        QVERIFY(shortDocument->setContents(QByteArray(66, '\0')).has_value());
        BinEditorWidget shortWidget(shortDocument);
        shortWidget.m_bytesPerGroup = 4;
        shortWidget.m_reverseGroupBytes = true;
        // Line 4 holds bytes 64 and 65 only, drawn as _ _ 65 64.
        shortWidget.setCursorPosition(60);
        QCOMPARE(shortWidget.steppedCursorPosition(1), qint64(65));
        shortWidget.setCursorPosition(65);
        QCOMPARE(shortWidget.steppedCursorPosition(-1), qint64(60));
    }

    // A view scrolled to the end of the document is still a view the cursor
    // can move down in: only a cursor on the last line asks the document for
    // the range behind it.
    void testCursorMovesDownAtEndOfDocument()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(4096, '\0')).has_value());
        BinEditorWidget widget(document);
        const qint64 bytesPerLine = widget.m_bytesPerLine;
        const qint64 lastLine = (widget.documentSize() - 1) / bytesPerLine;
        QVERIFY(widget.verticalScrollBar()->maximum() > 0);

        const auto keyPress = [&widget](int key) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&widget, &event);
            return widget.m_cursorPosition;
        };

        widget.setCursorPosition((lastLine - 1) * bytesPerLine);
        widget.verticalScrollBar()->setValue(widget.verticalScrollBar()->maximum());
        QCOMPARE(keyPress(Qt::Key_Down), lastLine * bytesPerLine);

        // On the last line there is nothing below, and no handler that could
        // provide it here, so the cursor stays.
        QCOMPARE(keyPress(Qt::Key_Down), lastLine * bytesPerLine);
    }

    // The selection highlight otherwise follows the byte cells, so the gap
    // between two selected groups is the one part of it that has to be filled
    // in on its own.
    void testSelectedGroupGapIsFilled()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.m_bytesPerGroup = 4;
        widget.m_reverseGroupBytes = false;
        widget.init();
        QVERIFY(widget.groupGap() > 0);
        QVERIFY(widget.viewport()->height() >= widget.m_lineHeight);

        // The middle of the gap between the first two groups of the first line.
        const QPoint gapCenter(widget.m_margin + widget.m_labelWidth
                                   + widget.hexColumnOffset(3) + widget.m_columnWidth
                                   - widget.m_charWidth / 2 + widget.groupGap() / 2,
                               widget.m_lineHeight / 2);
        const QColor highlight = widget.palette().highlight().color();
        // Rendered from the viewport, whose coordinates are the ones above.
        const auto gapColor = [&widget, gapCenter] {
            QImage image(widget.viewport()->size(), QImage::Format_ARGB32);
            image.fill(Qt::transparent);
            widget.viewport()->render(&image);
            return image.pixelColor(gapCenter);
        };

        widget.setCursorPosition(0);
        widget.setCursorPosition(2, KeepAnchor);
        QVERIFY(gapColor() != highlight); // The gap is outside the selection.

        widget.setCursorPosition(8, KeepAnchor);
        QCOMPARE(gapColor(), highlight);
    }

    // The tooltip hit test has to use the cells a selection is drawn in, not
    // their bounding box, which in a reversed group holds unselected ones too.
    void testToolTipHitTestFollowsTheCells()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QByteArray contents(64, '\0');
        for (int i = 0; i < contents.size(); ++i)
            contents[i] = char(i);
        QVERIFY(document->setContents(contents).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.m_bytesPerGroup = 4;
        widget.m_reverseGroupBytes = true;
        widget.init();

        // Byte 0 is drawn in the last slot of the first group, so it lies
        // between bytes 2 and 5 on screen without being in their selection.
        const QPoint overByteZero = widget.offsetToPos(0)
                                    + QPoint(widget.m_columnWidth / 2, widget.m_lineHeight / 2);
        const auto toolTipAt = [&widget](const QPoint &pos) {
            QHelpEvent event(QEvent::ToolTip, pos, widget.mapToGlobal(pos));
            return widget.toolTip(&event);
        };

        widget.setCursorPosition(40);
        const QString singleByte = toolTipAt(overByteZero);
        QVERIFY(!singleByte.isEmpty());

        widget.setCursorPosition(2);
        widget.setCursorPosition(5, KeepAnchor);
        QCOMPARE(toolTipAt(overByteZero), singleByte);
    }

    // The same holds for a markup, a search hit and the changed-byte
    // highlight: they are drawn cell by cell, so one spanning a group
    // boundary would have a hole in the middle.
    void testMarkupAndChangeGroupGapIsFilled()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.m_bytesPerGroup = 4;
        widget.m_reverseGroupBytes = false;
        widget.init();
        QVERIFY(widget.groupGap() > 0);

        const QPoint gapCenter(widget.m_margin + widget.m_labelWidth
                                   + widget.hexColumnOffset(3) + widget.m_columnWidth
                                   - widget.m_charWidth / 2 + widget.groupGap() / 2,
                               widget.m_lineHeight / 2);
        const auto gapColor = [&widget, gapCenter] {
            QImage image(widget.viewport()->size(), QImage::Format_ARGB32);
            image.fill(Qt::transparent);
            widget.viewport()->render(&image);
            return image.pixelColor(gapCenter);
        };

        const QColor markupColor(0x40, 0x80, 0xc0);
        widget.addMarkup(0, 4, markupColor, {}); // Up to the boundary only.
        widget.commitMarkup();
        QVERIFY(gapColor() != markupColor);

        widget.clearMarkup();
        widget.addMarkup(0, 8, markupColor, {}); // Across it.
        widget.commitMarkup();
        QCOMPARE(gapColor(), markupColor);

        widget.clearMarkup();
        widget.commitMarkup();

        // A byte counts as changed where the current data differs from the
        // data the document was last filled with.
        const QColor changedColor(250, 150, 150);
        const QByteArray original(64, '\0');
        QByteArray modified = original;
        modified[3] = 1;
        document->m_oldData.insert(0, original);
        document->m_data.insert(0, modified);
        QVERIFY(gapColor() != changedColor); // Only the byte left of the gap.

        modified[4] = 1;
        document->m_data.insert(0, modified);
        QCOMPARE(gapColor(), changedColor); // Both sides of it.
    }

    void testChangedBytesDoNotLeakIntoLaterLines()
    {
        auto document = std::make_shared<BinEditorDocument>();
        const QByteArray original(64, '\0');
        QVERIFY(document->setContents(original).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();

        const QColor changedColor(250, 150, 150);
        QByteArray modified = original;
        modified[5] = 1; // Line 0, column 5.
        modified[widget.m_bytesPerLine] = 1; // Line 1, column 0.
        document->m_oldData.insert(0, original);
        document->m_data.insert(0, modified);

        QCOMPARE(cellColor(widget, 0, 5), changedColor);
        QCOMPARE(cellColor(widget, 1, 0), changedColor);
        QVERIFY(cellColor(widget, 1, 5) != changedColor);
    }

    // The last line of a document fills only as many columns as it has bytes,
    // so a marker must not survive into the columns it leaves alone either.
    void testChangedByteDoesNotLeakPastTheEndOfTheFile()
    {
        const int bytesPerLine = 16;
        const int lastLine = 4;
        const int column = 9; // Past the end of the last, shorter line.

        auto document = std::make_shared<BinEditorDocument>();
        const QByteArray original(lastLine * bytesPerLine + 4, '\0');
        QVERIFY(document->setContents(original).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();
        QCOMPARE(widget.m_bytesPerLine, bytesPerLine);
        QCOMPARE(widget.m_numLines, qint64(lastLine + 1));

        QByteArray modified = original;
        modified[(lastLine - 1) * bytesPerLine + column] = 1;
        modified[lastLine * bytesPerLine + 1] = 1; // So the last line has one.
        document->m_oldData.insert(0, original);
        document->m_data.insert(0, modified);

        const QColor changedColor(250, 150, 150);
        QCOMPARE(cellColor(widget, lastLine - 1, column), changedColor);
        QCOMPARE(cellColor(widget, lastLine, 1), changedColor);
        QVERIFY(cellColor(widget, lastLine, column) != changedColor);

        // Nor may a digit, now that the columns past the last byte are blanked
        // before the line is filled rather than where the fill loop breaks.
        QVERIFY(!cellIsBlank(widget, lastLine, 1));
        QVERIFY(cellIsBlank(widget, lastLine, column));
    }

    // The memory view fetches a block at a time, so a line can be drawn before
    // its data is there. It must come out blank, not carry the digits of the
    // line drawn before it.
    void testLineWithoutDataIsBlank()
    {
        auto document = std::make_shared<BinEditorDocument>();
        document->setSizes(0, 2 * 16, 16); // One block, and one line, per row.
        document->addData(0, QByteArray(16, '\xff'));
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();
        QCOMPARE(widget.m_bytesPerLine, 16);

        // The rendering below is the second one: the first requests the block
        // that is missing and draws the empty one it is handed meanwhile, and
        // only from then on is line 1 left unfilled.
        QVERIFY(!cellIsBlank(widget, 0, 5));
        QVERIFY(cellIsBlank(widget, 1, 5));
    }

    // Bytes the debugger could not read are zero in the data, and must not
    // look like zeros the target holds.
    void testUnreadableBytesAreMarked()
    {
        auto document = std::make_shared<BinEditorDocument>();
        document->setSizes(0, 16, 16);
        document->addData(0, QByteArray(16, '\0'));
        BinEditorWidget widget(document);
        widget.m_colorBytes = false;
        widget.resize(600, 200);
        widget.init();
        QVERIFY(document->requestDataAt(0));

        document->addUnreadable(4, 4, "Cannot access memory at address 0x4");
        QCOMPARE(document->unreadableReason(5), "Cannot access memory at address 0x4");
        QVERIFY(document->unreadableReason(3).isEmpty());
        QVERIFY(cellImage(widget, 0, 5) != cellImage(widget, 0, 3));

        const QPoint overByteFive = widget.offsetToPos(5)
                                    + QPoint(widget.m_columnWidth / 2, widget.m_lineHeight / 2);
        QHelpEvent event(QEvent::ToolTip, overByteFive, widget.mapToGlobal(overByteFive));
        QCOMPARE(widget.toolTip(&event), "Cannot access memory at address 0x4");

        document->addData(0, QByteArray(16, '\0'));
        QVERIFY(document->unreadableReason(5).isEmpty());
        QCOMPARE(cellImage(widget, 0, 5), cellImage(widget, 0, 3));
    }

    void testUnreadableBytesAtTopOfAddressSpace()
    {
        BinEditorDocument document;
        document.setSizes(0xffffffffffffffffULL, 16, 16);
        document.addData(0xfffffffffffffff0ULL, QByteArray(16, '\0'));
        document.addUnreadable(0xfffffffffffffff8ULL, 8, "x");
        QCOMPARE(document.unreadableReason(8), "x");
        QVERIFY(document.unreadableReason(7).isEmpty());
    }

    // The grouping is global, so choosing one in a context menu has to reach
    // the editors that are already open.
    void testGroupingIsShared()
    {
        const int savedGroup = displaySettings().bytesPerGroup();
        const bool savedReverse = displaySettings().reverseGroupBytes();
        const QScopeGuard restoreGrouping([savedGroup, savedReverse] {
            displaySettings().setGrouping(savedGroup, savedReverse);
        });

        auto firstDocument = std::make_shared<BinEditorDocument>();
        auto secondDocument = std::make_shared<BinEditorDocument>();
        QVERIFY(firstDocument->setContents(QByteArray(64, '\0')).has_value());
        QVERIFY(secondDocument->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget first(firstDocument);
        BinEditorWidget second(secondDocument);

        displaySettings().setGrouping(4, true);
        QCOMPARE(first.m_bytesPerGroup, 4);
        QCOMPARE(second.m_bytesPerGroup, 4);
        QVERIFY(second.m_reverseGroupBytes);

        // Single bytes have no order to reverse, but the choice is remembered,
        // so that picking a group size again brings it back.
        displaySettings().setGrouping(1, true);
        QCOMPARE(second.m_bytesPerGroup, 1);
        QVERIFY(!second.m_reverseGroupBytes);
        QVERIFY(displaySettings().reverseGroupBytes());

        displaySettings().setGrouping(4, displaySettings().reverseGroupBytes());
        QVERIFY(second.m_reverseGroupBytes);
    }

    // Bytes are told apart by their leading nibble, with 00 and ff set apart
    // from the nibble they belong to.
    void testEveryByteGroupHasItsOwnColor()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);

        QSet<QRgb> colors;
        for (int value = 0; value < 256; ++value) {
            const QColor color = widget.byteColor(uchar(value));
            QVERIFY(color.isValid());
            colors.insert(color.rgb());
        }
        QCOMPARE(colors.size(), qsizetype(18));

        QVERIFY(widget.byteColor(0x00) != widget.byteColor(0x01));
        QVERIFY(widget.byteColor(0xff) != widget.byteColor(0xfe));
        QCOMPARE(widget.byteColor(0x01), widget.byteColor(0x0f));
    }

    // Every hue keeps its distance from the background the theme brings - a
    // mid-grey one is what a light-or-dark guess gets wrong - and spends
    // whatever is left on chroma, which is what a single lightness for all of
    // them cannot do.
    void testByteColorsFollowTheBackground()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);

        const QList<QColor> backgrounds = {QColor(Qt::white), QColor(0xf0, 0xf0, 0xf0),
                                           QColor(0x80, 0x80, 0x80), QColor(0x33, 0x33, 0x33),
                                           QColor(0x2e, 0x2f, 0x30)};
        for (const QColor &background : backgrounds) {
            QPalette palette = widget.palette();
            palette.setColor(QPalette::Base, background);
            widget.setPalette(palette);
            widget.init();

            const double backgroundLightness = StyleHelper::oklab(background).lightness;
            const auto distance = [backgroundLightness](const QColor &color) {
                return std::abs(StyleHelper::oklab(color).lightness - backgroundLightness);
            };
            for (int nibble = 0; nibble < 16; ++nibble) {
                const StyleHelper::OklchColor lch =
                    StyleHelper::oklch(widget.byteColor(uchar(nibble * 16 + 1)));
                QVERIFY(distance(widget.byteColor(uchar(nibble * 16 + 1))) > 0.25);
                QVERIFY(lch.chroma > StyleHelper::oklchFittingChroma(
                                     {lch.lightness, StyleHelper::oklchFullChroma, lch.hue})
                                     - 0.01);
                // The full byte stands out, so it reaches past every hue.
                QVERIFY(distance(widget.byteColor(0xff)) > distance(widget.byteColor(
                            uchar(nibble * 16 + 1))));
            }
        }
    }

    // Coloring reaches the hex column, but leaves the bytes alone that are
    // drawn on a background of their own.
    void testBytesAreColoredByValue()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QByteArray contents(64, '\0');
        for (int i = 0; i < contents.size(); ++i)
            contents[i] = char(i * 4);
        QVERIFY(document->setContents(contents).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();

        const QRect hexArea(widget.m_margin + widget.m_labelWidth - widget.m_charWidth / 2, 0,
                            widget.hexAreaWidth(), widget.viewport()->height());
        const auto renderedHexArea = [&widget, hexArea](bool colorBytes) {
            widget.m_colorBytes = colorBytes;
            QImage image(widget.viewport()->size(), QImage::Format_ARGB32);
            image.fill(Qt::transparent);
            widget.viewport()->render(&image);
            return image.copy(hexArea);
        };

        renderedHexArea(false); // The first rendering polishes the widget.

        // Colored or not, the hex column is then drawn byte by byte, so the two
        // renderings differ in the pen color and in nothing else. Polishing the
        // widget runs init() again, hence after the rendering above.
        widget.m_isMonospacedFont = false;

        QVERIFY(renderedHexArea(false) != renderedHexArea(true));

        widget.addMarkup(0, document->m_size, QColor(0x40, 0x80, 0xc0), {});
        widget.commitMarkup();
        QVERIFY(!widget.m_isMonospacedFont);
        QCOMPARE(renderedHexArea(false), renderedHexArea(true));
    }

    // Coloring is global just as the grouping is.
    void testByteColoringIsShared()
    {
        const bool savedColorBytes = displaySettings().colorBytes();
        const QScopeGuard restoreColoring([savedColorBytes] {
            displaySettings().setColorBytes(savedColorBytes);
        });

        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);

        displaySettings().setColorBytes(false);
        QVERIFY(!widget.m_colorBytes);
        displaySettings().setColorBytes(true);
        QVERIFY(widget.m_colorBytes);
    }

    // With addresses increasing upward, as a stack is usually drawn, the
    // painting, the hit test and the cursor keys all have to agree on it.
    void testAddressesIncreaseUpward()
    {
        const bool savedUpward = displaySettings().addressesUpward();
        const QScopeGuard restoreUpward([savedUpward] {
            displaySettings().setAddressesUpward(savedUpward);
        });
        displaySettings().setAddressesUpward(false);

        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, '\0')).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();
        QCOMPARE(widget.m_bytesPerLine, 16);
        QVERIFY(widget.m_numVisibleLines > widget.m_numLines);

        const auto rowCenter = [&widget](int row) {
            return QPoint(widget.m_margin + widget.m_labelWidth + widget.hexColumnOffset(5),
                          row * widget.m_lineHeight + widget.m_lineHeight / 2);
        };
        QCOMPARE(widget.posAt(rowCenter(0)), std::optional<qint64>(5));

        displaySettings().setAddressesUpward(true);
        QVERIFY(widget.m_addressesUpward);

        // The empty line after the data is on top, the first one at the bottom.
        const int bottomRow = widget.m_numLines - 1;
        QCOMPARE(widget.posAt(rowCenter(bottomRow)), std::optional<qint64>(5));
        QCOMPARE(widget.posAt(rowCenter(bottomRow - 3)), std::optional<qint64>(3 * 16 + 5));
        QCOMPARE(widget.offsetToPos(5).y(), bottomRow * widget.m_lineHeight);
        QCOMPARE(widget.posAt(rowCenter(bottomRow + 1), false), std::optional<qint64>());

        widget.setCursorPosition(5);
        QCOMPARE(widget.cursorRect().top(), bottomRow * widget.m_lineHeight);
        widget.setCursorPosition(5 + 16, KeepAnchor);
        const QColor highlight = widget.palette().highlight().color();
        QCOMPARE(cellColor(widget, bottomRow, 6), highlight);
        QCOMPARE(cellColor(widget, bottomRow - 1, 4), highlight);
        QVERIFY(cellColor(widget, bottomRow - 2, 4) != highlight);

        const auto keyPress = [&widget](int key) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&widget, &event);
            return widget.m_cursorPosition;
        };
        widget.setCursorPosition(16 + 5);
        QCOMPARE(keyPress(Qt::Key_Up), qint64(2 * 16 + 5));
        QCOMPARE(keyPress(Qt::Key_Down), qint64(16 + 5));
        QCOMPARE(keyPress(Qt::Key_Down), qint64(5));
    }

    // In a document taller than the view, the start of it is at the bottom.
    void testAddressesIncreaseUpwardScrolls()
    {
        const bool savedUpward = displaySettings().addressesUpward();
        const QScopeGuard restoreUpward([savedUpward] {
            displaySettings().setAddressesUpward(savedUpward);
        });
        displaySettings().setAddressesUpward(true);

        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(4096, '\0')).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();
        QScrollBar * const scrollBar = widget.verticalScrollBar();
        QVERIFY(scrollBar->maximum() > 0);

        widget.setCursorPosition(0);
        QCOMPARE(scrollBar->value(), scrollBar->maximum());
        QVERIFY(widget.viewport()->rect().contains(widget.cursorRect()));

        widget.setCursorPosition(widget.documentSize() - 1);
        QCOMPARE(widget.cursorRect().top(), 0);

        // Paging up keeps the cursor in the row it was in, at higher addresses.
        widget.setCursorPosition(0);
        const int row = widget.cursorRect().top() / widget.m_lineHeight;
        QKeyEvent pageUp(QEvent::KeyPress, Qt::Key_PageUp, Qt::NoModifier);
        QCoreApplication::sendEvent(&widget, &pageUp);
        QVERIFY(widget.m_cursorPosition > 0);
        QCOMPARE(widget.cursorRect().top() / widget.m_lineHeight, row);
    }

    void testAddressesIncreaseUpwardSearch()
    {
        const bool savedUpward = displaySettings().addressesUpward();
        const QScopeGuard restoreUpward([savedUpward] {
            displaySettings().setAddressesUpward(savedUpward);
        });
        displaySettings().setAddressesUpward(true);

        QByteArray data(4096, '\0');
        data[4082] = '\x7f';
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(data).has_value());
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        widget.init();
        // Rendering lays out the scroll bars and so changes the visible lines.
        cellColor(widget, 0, 0);
        widget.init();
        QScrollBar * const scrollBar = widget.verticalScrollBar();
        QVERIFY(scrollBar->maximum() > 1);
        scrollBar->setValue(1);

        // Row 0 shows the line holding the byte, a full row in a view that is
        // not scrolled to the end.
        QCOMPARE(widget.lineAtRow(0), qint64(4082 / widget.m_bytesPerLine));
        widget.highlightSearchResults(QByteArray("\x7f"));
        QCOMPARE(cellColor(widget, 0, 4082 % widget.m_bytesPerLine), QColor(0xffef0b));
    }

    // A fresh view of a debugger memory range shows the address asked for.
    void testAddressesIncreaseUpwardNewRange()
    {
        const bool savedUpward = displaySettings().addressesUpward();
        const QScopeGuard restoreUpward([savedUpward] {
            displaySettings().setAddressesUpward(savedUpward);
        });
        displaySettings().setAddressesUpward(true);

        auto document = std::make_shared<BinEditorDocument>();
        BinEditorWidget widget(document);
        widget.resize(600, 200);
        document->m_newRangeRequestHandler = [&document](quint64 address) {
            document->setSizes(address, 0x100000, 1024);
        };
        constexpr quint64 address = 0x200000;
        document->setSizes(address, 0x100000, 1024);
        QCOMPARE(widget.baseAddress() + widget.m_cursorPosition, address);
    }
};

#endif // WITH_TESTS


// BinEditorDocument

BinEditorDocument::BinEditorDocument()
{
    setId(Core::Constants::K_DEFAULT_BINARY_EDITOR_ID);
    setMimeType(Utils::Constants::OCTET_STREAM_MIMETYPE);
    m_fetchDataHandler = [this](quint64 address) { provideData(address); };
    m_newRangeRequestHandler = [this](quint64 offset) { provideNewRange(offset); };
}

Result<> BinEditorDocument::setContents(const QByteArray &contents)
{
    clear();
    if (!contents.isEmpty()) {
        setSizes(0, contents.length(), contents.length());
        addData(0, contents);
    }
    return ResultOk;
}

Result<> BinEditorDocument::openImpl(const FilePath &filePath, quint64 offset)
{
    // fileSize() reports zero both for a missing and for an empty file.
    if (!filePath.exists())
        return ResultError(Tr::tr("File \"%1\" does not exist.").arg(filePath.toUserOutput()));

    const qint64 size = filePath.fileSize();
    if (size == 0)
        return ResultError(Tr::tr("The Binary Editor cannot open empty files."));

    // The limit is 2^31 lines (due to QText* interfaces) * 16 bytes per line.
    if (size / 16 >= qint64(1) << 31)
        return ResultError(Tr::tr("The file is too big for the Binary Editor (max. 32GB)."));

    if (offset >= quint64(size))
        return ResultError(Tr::tr("File offset too large."));

    setFilePath(filePath);
    setSizes(offset, size);
    return ResultOk;
}

void BinEditorDocument::provideData(quint64 address)
{
    const FilePath fn = filePath();
    if (fn.isEmpty())
        return;
    QByteArray data = fn.fileContents(m_blockSize, address).value_or(QByteArray());
    const int dataSize = data.size();
    if (dataSize != m_blockSize)
        data += QByteArray(m_blockSize - dataSize, 0);
    addData(address, data);
//       QMessageBox::critical(ICore::dialogParent(), Tr::tr("File Error"),
//                             Tr::tr("Cannot open %1: %2").arg(
//                                   fn.toUserOutput(), file.errorString()));
}

bool BinEditorDocument::isModified() const
{
    if (isTemporary()) /*e.g. memory view*/
        return false;

    return m_undoStack.size() != m_unmodifiedState;
}

Result<> BinEditorDocument::reload(ReloadFlag flag, ChangeType type)
{
    Q_UNUSED(type)
    if (flag == FlagIgnore)
        return ResultOk;
    emit aboutToReload();
    clear();
    const Result<> result = openImpl(filePath());
    emit reloadFinished(result.has_value());
    return result;
}

Result<> BinEditorDocument::saveImpl(const FilePath &filePath, SaveOption option)
{
    QTC_ASSERT(
        option != SaveOption::AutoSave,
        return ResultOk); // bineditor does not support autosave - it would be a bit expensive
    if (Result<> res = save(this->filePath(), filePath); !res)
        return res;
    setFilePath(filePath);
    return ResultOk;
}

class BinEditorImpl final : public IEditor, public EditorService
{
public:
    BinEditorImpl(const std::shared_ptr<BinEditorDocument> &doc)
        : m_document(doc), m_widget(new BinEditorWidget(doc))
    {
        setWidget(m_widget);
        setDuplicateSupported(true);

        auto aggregate = new Aggregation::Aggregate;
        auto binEditorFind = new BinEditorFind(m_widget);
        connect(m_widget, &BinEditorWidget::encodingChanged,
                binEditorFind, &BinEditorFind::rehighlightAll);

        aggregate->add(binEditorFind);
        aggregate->add(m_widget);
    }

    ~BinEditorImpl() final { delete m_widget; }

    IDocument *document() const final { return m_document.get(); }

    QWidget *toolBar() final { return m_widget->toolBar(); }

    void selectSearchResult(const SearchResultItem &item) final
    {
        if (const std::optional<SearchResultItem::Bytes> bytes = item.bytes(); bytes && m_widget)
            m_widget->selectAddresses(bytes->begin, bytes->end);
    }

    IEditor *duplicate() final
    {
        auto editor = new BinEditorImpl(m_document);
        editor->m_widget->setCursorPosition(m_widget->cursorPosition());
        emit editorDuplicated(editor);
        return editor;
    }

    // Service interface
    IEditor *editor() final { return this; }

    // "Slots"
    void setSizes(quint64 address, qint64 range, int blockSize) final
    {
        m_document->setSizes(address, range, blockSize);
    }

    void setReadOnly(bool on) final
    {
        if (m_widget)
            m_widget->setReadOnly(on);
    }

    void setFinished() final
    {
        if (m_widget)
            m_widget->setReadOnly(true);
        m_document->setFinished();
    }

    void setNewWindowRequestAllowed(bool on) final
    {
        if (m_widget)
            m_widget->setNewWindowRequestAllowed(on);
    }

    void setCursorPosition(qint64 pos, MoveMode moveMode = MoveAnchor) final
    {
        if (m_widget)
            m_widget->setCursorPosition(pos, moveMode);
    }

    void updateContents() final
    {
        m_document->updateContents();
    }

    void addData(quint64 address, const QByteArray &data) final
    {
        m_document->addData(address, data);
    }

    void addUnreadable(quint64 address, quint64 length, const QString &reason) final
    {
        m_document->addUnreadable(address, length, reason);
    }

    void clearMarkup() final
    {
        if (m_widget)
            m_widget->clearMarkup();
    }
    void addMarkup(quint64 address, quint64 len, const QColor &color, const QString &toolTip) final
    {
        if (m_widget)
            m_widget->addMarkup(address, len, color, toolTip);
    }
    void commitMarkup() final
    {
        if (m_widget)
            m_widget->commitMarkup();
    }

    // "Signals"
    void setFetchDataHandler(const std::function<void(quint64)> &cb) final { m_document->m_fetchDataHandler = cb; }
    void setNewWindowRequestHandler(const std::function<void(quint64)> &cb) final { m_document->m_newWindowRequestHandler = cb; }
    void setNewRangeRequestHandler(const std::function<void(quint64)> &cb) final { m_document->m_newRangeRequestHandler = cb; }
    void setDataChangedHandler(const std::function<void(quint64, const QByteArray &)> &cb) final { m_document->m_dataChangedHandler = cb; }
    void setWatchPointRequestHandler(const std::function<void(quint64, uint)> &cb) final { m_document->m_watchPointRequestHandler = cb; }
    void setAboutToBeDestroyedHandler(const std::function<void()> & cb) final { m_document->m_aboutToBeDestroyedHandler = cb; }

private:
    std::shared_ptr<BinEditorDocument> m_document;
    QPointer<BinEditorWidget> m_widget;

};

class BinEditorFactoryService final : public QObject, public FactoryService
{
    Q_OBJECT
    Q_INTERFACES(BinEditor::FactoryService)

public:
    EditorService *createEditorService(const QString &title, bool wantsEditor) final
    {
        auto document = std::make_shared<BinEditorDocument>();
        auto service = new BinEditorImpl(document);
        service->widget()->setWindowTitle(title);
        service->document()->setPreferredDisplayName(title);
        if (wantsEditor)
            EditorManager::addEditor(service);
        return service;
    }
};

static BinEditorFactoryService &binEditorService()
{
    static BinEditorFactoryService theBinEditorFactoryService;
    return theBinEditorFactoryService;
}

///////////////////////////////// BinEditorFactory //////////////////////////////////

class BinEditorFactory final : public IEditorFactory
{
public:
    BinEditorFactory()
    {
        setId(Core::Constants::K_DEFAULT_BINARY_EDITOR_ID);
        setDisplayName(Tr::tr("Binary Editor"));
        addMimeType(Utils::Constants::OCTET_STREAM_MIMETYPE);

        setEditorCreator([] {
            return new BinEditorImpl(std::make_shared<BinEditorDocument>());
        });
    }
};

static void setupBinEditor()
{
    static BinEditorFactory theBinEditorFactory;
}

///////////////////////////////// BinEditorPlugin //////////////////////////////////

#ifdef WITH_TESTS

class BinEditorSearchResultTest final : public QObject
{
    Q_OBJECT

private slots:
    // Opening a search result in a file that is not text selects the bytes of the match.
    void testSelectsTheBytesOfTheMatch()
    {
        auto document = std::make_shared<BinEditorDocument>();
        QVERIFY(document->setContents(QByteArray(64, 'x')).has_value());
        BinEditorImpl editor(document);
        auto widget = static_cast<BinEditorWidget *>(editor.widget());

        SearchResultItem item;
        item.setBytes(SearchResultItem::Bytes{10, 16, 0, {}});
        editor.selectSearchResult(item);
        QCOMPARE(widget->selectionStart(), 10);
        QCOMPARE(widget->selectionEnd(), 15);

        // A match located only by line and column leaves the editor as it is.
        editor.selectSearchResult(SearchResultItem());
        QCOMPARE(widget->selectionStart(), 10);
        QCOMPARE(widget->selectionEnd(), 15);
    }
};

#endif // WITH_TESTS

class BinEditorPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "BinEditor.json")

    ~BinEditorPlugin() final
    {
        ExtensionSystem::PluginManager::removeObject(&binEditorService());
    }

    void initialize() final
    {
        setupBinEditor();
        ExtensionSystem::PluginManager::addObject(&binEditorService());

#ifdef WITH_TESTS
        addTest<BinEditorTest>();
        addTest<BinEditorSearchResultTest>();
#endif
    }
};

} // BinEditor::Internal

#include "bineditorplugin.moc"
