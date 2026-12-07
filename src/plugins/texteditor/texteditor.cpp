// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "texteditor.h"

#include "autocompleter.h"
#include "basehoverhandler.h"
#include "behaviorsettings.h"
#include "bookmarkmanager.h"
#include "circularclipboard.h"
#include "circularclipboardassist.h"
#include "codeassist/assistinterface.h"
#include "codeassist/assistproposaliteminterface.h"
#include "codeassist/codeassistant.h"
#include "codeassist/completionassistprovider.h"
#include "codeassist/documentcontentcompletion.h"
#include "codeassist/genericproposal.h"
#include "codeassist/genericproposalmodel.h"
#include "codeassist/iassistprocessor.h"
#include "completionsettings.h"
#include "displaysettings.h"
#include "editorconfig.h"
#include "extraencodingsettings.h"
#include "fontsettings.h"
#include "highlighter.h"
#include "highlighterhelper.h"
#include "highlightersettings.h"
#include "icodestylepreferences.h"
#include "icodestylepreferencesfactory.h"
#include "inlayhint.h"
#include "inlinediffdecorator.h"
#include "linenumberfilter.h"
#include "marginsettings.h"
#include "mergeconflict.h"
#include "refactoroverlay.h"
#include "snippets/snippetassistcollector.h"
#include "snippets/snippetchoiceassist.h"
#include "snippets/snippetoverlay.h"
#include "snippets/snippetscollection.h"
#include "spellcheckmenu.h"
#include "storagesettings.h"
#include "tabsettings.h"
#include "textdocument.h"
#include "textdocumentlayout.h"
#include "texteditorconstants.h"
#include "texteditoroverlay.h"
#include "codestylepool.h"
#include "texteditortr.h"
#include "typehierarchy.h"
#include "typingsettings.h"

#include <coreplugin/actionmanager/actioncontainer.h>
#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/dialogs/codecselector.h>
#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/find/basetextfind.h>
#include <coreplugin/find/highlightscrollbarcontroller.h>
#include <coreplugin/find/minimapcontroller.h>
#include <coreplugin/icore.h>
#include <coreplugin/locator/locatormanager.h>
#include <coreplugin/manhattanstyle.h>
#include <coreplugin/navigationwidget.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <utils/aggregate.h>
#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/camelcasecursor.h>
#include <utils/dropsupport.h>
#include <utils/fadingindicator.h>
#include <utils/filesearch.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/infobar.h>
#include <utils/mimeutils.h>
#include <utils/minimizableinfobars.h>
#include <utils/multitextcursor.h>
#include <utils/plaintextedit/texteditorlayout.h>
#include <utils/qtcassert.h>
#include <utils/searchresultitem.h>
#include <utils/stylehelper.h>
#include <utils/textutils.h>
#include <utils/theme/theme.h>
#include <utils/tooltip/tooltip.h>
#include <utils/uncommentselection.h>
#include <utils/widgets.h>

#include <QAbstractTextDocumentLayout>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDebug>
#include <QDesktopServices>
#include <QDrag>
#include <QGridLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QMetaMethod>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPrintDialog>
#include <QPrinter>
#include <QPropertyAnimation>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QSequentialAnimationGroup>
#include <QShortcut>
#include <QStyle>
#include <QStyleFactory>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocumentFragment>
#include <QTextLayout>
#include <QTime>
#include <QTimeLine>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>

#include <algorithm>

/*!
    \namespace TextEditor
    \brief The TextEditor namespace contains the base text editor and several classes which
    provide supporting functionality like snippets, highlighting, \l{CodeAssist}{code assist},
    indentation and style, and others.
*/

/*!
    \namespace TextEditor::Internal
    \internal
*/

/*!
    \class TextEditor::BaseTextEditor
    \brief The BaseTextEditor class is base implementation for PlainTextEdit-based
    text editors. It can use the Kate text highlighting definitions, and some basic
    auto indentation.

    The corresponding document base class is BaseTextDocument, the corresponding
    widget base class is BaseTextEditorWidget.

    It is the default editor for text files used by \QC, if no other editor
    implementation matches the MIME type.
*/

using namespace Core;
using namespace QtTaskTree;
using namespace Utils;

namespace TextEditor {

using namespace Internal;

static QHash<TextDocument *, QSet<TextEditorWidget *>> &textEditorWidgetsByDocument()
{
    static QHash<TextDocument *, QSet<TextEditorWidget *>> widgets;
    return widgets;
}

static void unregisterTextEditorWidget(TextEditorWidget *widget, TextDocument *document)
{
    if (!document)
        return;
    auto &widgets = textEditorWidgetsByDocument();
    auto it = widgets.find(document);
    if (it == widgets.end())
        return;
    it->remove(widget);
    if (it->isEmpty())
        widgets.erase(it);
}

static void registerTextEditorWidget(TextEditorWidget *widget, TextDocument *document)
{
    if (document)
        textEditorWidgetsByDocument()[document].insert(widget);
}

static QList<TextEditorWidget *> registeredTextEditorWidgetsForDocument(TextDocument *document)
{
    return textEditorWidgetsByDocument().value(document).values();
}

namespace Internal {

class TextEditorWidgetFind;

enum { NExtraSelectionKinds = 13 };

using TransformationMethod = QString(const QString &);
using ListTransformationMethod = void(QStringList &);

static constexpr char dropProperty[] = "dropProp";
const char OUTLINE_ID[] = "TextEditor.Outline";
const char STRETCH_ID[] = "TextEditor.Stretch";
const char EDITOR_TOOLS_ID[] = "TextEditor.Tools";
const char LINE_ENDING_ID[] = "TextEditor.LineEnding";
const char ENCODING_ID[] = "TextEditor.Encoding";
const char CURSOR_POSITION_ID[] = "TextEditor.CursorPosition";
const char TAB_SETTINGS_ID[] = "TextEditor.TabSettings";
static const Id decodingErrorScrollBarHighlight("TextEditor.DecodingErrorScrollBarHighlight");
static constexpr qsizetype maximumDecodingErrorMarkers
    = TextFileFormat::MaximumDecodingErrorOffsets;

class LineColumnButtonPrivate
{
public:
    TextEditorWidget * const m_editor;
    QSize m_maxSize = {};
};

} // namespace Internal

LineColumnButton::LineColumnButton(TextEditorWidget *parent)
    : QToolButton(parent)
    , m_d(new LineColumnButtonPrivate{parent})
{
    connect(m_d->m_editor, &PlainTextEdit::cursorPositionChanged, this, &LineColumnButton::update);
    connect(this, &QToolButton::clicked, ActionManager::instance(), [this] {
        m_d->m_editor->setFocus();
        QMetaObject::invokeMethod(
            ActionManager::instance(),
            [] {
                if (Command *cmd = ActionManager::command(Core::Constants::GOTO)) {
                    if (QAction *act = cmd->action())
                        act->trigger();
                }
            },
            Qt::QueuedConnection);
    });
}

LineColumnButton::~LineColumnButton() = default;

void LineColumnButton::update()
{
    const Utils::MultiTextCursor &cursors = m_d->m_editor->multiTextCursor();
    QString text;
    if (cursors.hasMultipleCursors()) {
        text = Tr::tr("Cursors: %1").arg(cursors.cursorCount());
    } else {
        const QTextCursor cursor = cursors.mainCursor();
        const QTextBlock block = cursor.block();
        const int line = block.blockNumber() + 1;
        const TabSettingsData &tabSettings = m_d->m_editor->textDocument()->tabSettings();
        const int column = tabSettings.columnAt(block.text(), cursor.positionInBlock()) + 1;
        text = Tr::tr("Line: %1, Col: %2").arg(line).arg(column);
        const QString toolTipText = Tr::tr("Cursor position: %1");
        setToolTip(toolTipText.arg(cursor.position()));
    }
    int selection = 0;
    for (const QTextCursor &cursor : cursors)
        selection += cursor.selectionEnd() - cursor.selectionStart();
    if (selection > 0)
        text += " " + Tr::tr("(Sel: %1)").arg(selection);
    setText(text);
}

bool LineColumnButton::event(QEvent *event)
{
    if (event->type() == QEvent::Leave)
        ToolTip::hideImmediately();

    if (event->type() != QEvent::ToolTip)
        return QToolButton::event(event);

    QString tooltipText = "<table cellpadding='2'>\n";

    const MultiTextCursor multiCursor = m_d->m_editor->multiTextCursor();
    const QList<QTextCursor> cursors = multiCursor.cursors().mid(0, 15);

    tooltipText += "<tr>";
    tooltipText += QString("<th align='left'>%1</th>").arg(Tr::tr("Cursors:"));
    tooltipText += QString("<td>%1</td>").arg(multiCursor.cursorCount());
    tooltipText += "</tr>\n";

    auto addRow = [&](const QString &header, auto cellText) {
        tooltipText += "<tr>";
        tooltipText += QString("<th align='left'>%1</th>").arg(header);
        for (const QTextCursor &c : cursors)
            tooltipText += QString("<td>%1</td>").arg(cellText(c));
        if (multiCursor.cursorCount() > cursors.count())
            tooltipText += QString("<td>...</td>");
        tooltipText += "</tr>\n";
    };

    addRow(Tr::tr("Line:"), [](const QTextCursor &c) { return c.blockNumber() + 1; });

    const TabSettingsData &tabSettings = m_d->m_editor->textDocument()->tabSettings();
    addRow(Tr::tr("Column:"), [&](const QTextCursor &c) {
        return tabSettings.columnAt(c.block().text(), c.positionInBlock()) + 1;
    });

    addRow(Tr::tr("Selection length:"),
           [](const QTextCursor &c) { return c.selectionEnd() - c.selectionStart(); });

    addRow(Tr::tr("Selected lines:"), [](const QTextCursor &c) {
        if (!c.hasSelection())
            return 1;

        QTextCursor startCursor = c;
        startCursor.setPosition(c.selectionStart());
        QTextCursor endCursor = c;
        endCursor.setPosition(c.selectionEnd());

        const int startBlock = startCursor.blockNumber();
        const int endBlock = endCursor.blockNumber();
        int selectedLines = endBlock - startBlock + 1;

        // When selection ends at the start of a line, don't count that line
        if (endBlock > startBlock && endCursor.positionInBlock() == 0)
            --selectedLines;

        return selectedLines;
    });

    addRow(Tr::tr("Position in document:"), [](const QTextCursor &c) { return c.position(); });

    addRow(Tr::tr("Anchor:"), [](const QTextCursor &c) { return c.anchor(); });

    tooltipText += "</table>\n";

    ToolTip::show(static_cast<const QHelpEvent *>(event)->globalPos(), tooltipText, Qt::RichText);
    event->accept();
    return true;
}

QSize LineColumnButton::sizeHint() const
{
    const QSize size = QToolButton::sizeHint();
    auto wider = [](const QSize &left, const QSize &right) { return left.width() < right.width(); };
    if (m_d->m_editor->multiTextCursor().hasSelection())
        return std::max(m_d->m_maxSize, size, wider); // do not save the size if we have a selection
    m_d->m_maxSize = std::max(m_d->m_maxSize, size, wider);
    return m_d->m_maxSize;
}

namespace Internal {

class TabSettingsButton : public QToolButton
{
public:
    TabSettingsButton(TextEditorWidget *parent)
        : QToolButton(parent)
    {
        connect(this, &QToolButton::clicked, this, &TabSettingsButton::showMenu);
    }

    void setDocument(TextDocument *doc)
    {
        if (m_doc)
            disconnect(m_doc, &TextDocument::tabSettingsChanged, this, &TabSettingsButton::update);
        m_doc = doc;
        if (QTC_GUARD(m_doc)) {
            connect(m_doc, &TextDocument::tabSettingsChanged, this, &TabSettingsButton::update);
            update();
        }
    }

private:
    void update()
    {
        QTC_ASSERT(m_doc, return);
        const TabSettingsData ts = m_doc->tabSettings();
        QString policy;
        switch (ts.m_tabPolicy) {
        case TabSettingsData::SpacesOnlyTabPolicy:
            policy = Tr::tr("Spaces");
            break;
        case TabSettingsData::TabsOnlyTabPolicy:
            policy = Tr::tr("Tabs");
            break;
        }
        setText(QString("%1: %2").arg(policy).arg(ts.m_indentSize));
        //: %1=policy, %2=size
        setToolTip(Tr::tr("Indentation settings: %1 (%2)").arg(policy).arg(ts.m_indentSize));
    }

    void showMenu()
    {
        QTC_ASSERT(m_doc, return);
        auto menu = new QMenu(this);
        menu->addAction(ActionManager::command(Constants::AUTO_INDENT_SELECTION)->action());
        menu->setAttribute(Qt::WA_DeleteOnClose);
        if (auto indenter = m_doc->indenter(); indenter && indenter->respectsTabSettings()) {
            auto documentSettings = menu->addMenu(Tr::tr("Document Settings"));

            auto modifyTabSettings =
                [this](std::function<void(TabSettingsData & tabSettings)> modifier) {
                    return [this, modifier]() {
                        auto ts = m_doc->tabSettings();
                        ts.m_autoDetect = false;
                        modifier(ts);
                        m_doc->setTabSettings(ts);
                    };
                };
            documentSettings->addAction(
                Tr::tr("Auto detect"),
                modifyTabSettings([doc = m_doc->document()](TabSettingsData &tabSettings) {
                    tabSettings.m_autoDetect = true;
                }));
            auto tabSettings = documentSettings->addMenu(Tr::tr("Tab Settings"));
            tabSettings->addAction(Tr::tr("Spaces"), modifyTabSettings([](TabSettingsData &tabSettings) {
                                       tabSettings.m_tabPolicy = TabSettingsData::SpacesOnlyTabPolicy;
                                   }));
            tabSettings->addAction(Tr::tr("Tabs"), modifyTabSettings([](TabSettingsData &tabSettings) {
                                       tabSettings.m_tabPolicy = TabSettingsData::TabsOnlyTabPolicy;
                                   }));
            auto indentSize = documentSettings->addMenu(Tr::tr("Indent Size"));
            auto indentSizeGroup = new QActionGroup(indentSize);
            indentSizeGroup->setExclusive(true);
            for (int i = 1; i <= 8; ++i) {
                auto action = indentSizeGroup->addAction(QString::number(i));
                action->setCheckable(true);
                action->setChecked(i == m_doc->tabSettings().m_indentSize);
                connect(action, &QAction::triggered, modifyTabSettings([i](TabSettingsData &tabSettings) {
                            tabSettings.m_indentSize = i;
                        }));
            }
            indentSize->addActions(indentSizeGroup->actions());
            auto tabSize = documentSettings->addMenu(Tr::tr("Tab Size"));
            auto tabSizeGroup = new QActionGroup(tabSize);
            tabSizeGroup->setExclusive(true);
            for (int i = 1; i <= 8; ++i) {
                auto action = tabSizeGroup->addAction(QString::number(i));
                action->setCheckable(true);
                action->setChecked(i == m_doc->tabSettings().m_tabSize);
                connect(action, &QAction::triggered, modifyTabSettings([i](TabSettingsData &tabSettings) {
                            tabSettings.m_tabSize = i;
                        }));
                }
                tabSize->addActions(tabSizeGroup->actions());
        }

        Id globalSettingsCategory;
        if (auto codeStyle = m_doc->codeStyle())
            globalSettingsCategory = codeStyle->globalSettingsCategory();
        if (!globalSettingsCategory.isValid())
            globalSettingsCategory = Constants::TEXT_EDITOR_BEHAVIOR_SETTINGS;
        menu->addAction(Tr::tr("Global Settings..."), [globalSettingsCategory] {
            Core::ICore::showSettings(globalSettingsCategory);
        });

        menu->popup(QCursor::pos());
    }

    TextDocument *m_doc = nullptr;
};

class TextEditorAnimator : public QObject
{
    Q_OBJECT

public:
    TextEditorAnimator(QObject *parent);

    void init(const QTextCursor &cursor, const QFont &f, const QPalette &pal);
    inline QTextCursor cursor() const { return m_cursor; }

    void draw(QPainter *p, const QPointF &pos);
    QRectF rect() const;

    inline qreal value() const { return m_value; }
    inline QPointF lastDrawPos() const { return m_lastDrawPos; }

    void finish();

    bool isRunning() const;

signals:
    void updateRequest(const QTextCursor &cursor, QPointF lastPos, QRectF rect);

private:
    void step(qreal v);

    QTimeLine m_timeline;
    qreal m_value;
    QTextCursor m_cursor;
    QPointF m_lastDrawPos;
    QFont m_font;
    QPalette m_palette;
    QString m_text;
    QSizeF m_size;
};

class TextEditExtraArea : public QWidget
{
public:
    TextEditExtraArea(TextEditorWidget *edit)
        : QWidget(edit)
    {
        textEdit = edit;
        setAutoFillBackground(true);
    }

protected:
    QSize sizeHint() const override {
        return {textEdit->extraAreaWidth(), 0};
    }
    void paintEvent(QPaintEvent *event) override {
        textEdit->extraAreaPaintEvent(event);
    }
    void mousePressEvent(QMouseEvent *event) override {
        textEdit->extraAreaMouseEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        textEdit->extraAreaMouseEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        textEdit->extraAreaMouseEvent(event);
    }
    void leaveEvent(QEvent *event) override {
        textEdit->extraAreaLeaveEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        textEdit->extraAreaContextMenuEvent(event);
    }
    void changeEvent(QEvent *event) override {
        if (event->type() == QEvent::PaletteChange)
            QCoreApplication::sendEvent(textEdit, event);
    }
    void wheelEvent(QWheelEvent *event) override {
        QCoreApplication::sendEvent(textEdit->viewport(), event);
    }
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::ToolTip) {
            textEdit->extraAreaToolTipEvent(static_cast<QHelpEvent *>(event));
            return true;
        }
        return QWidget::event(event);
    }

private:
    TextEditorWidget *textEdit;
};

class BaseTextEditorPrivate
{
public:
    BaseTextEditorPrivate() = default;

    TextEditorFactoryPrivate *m_origin = nullptr;
    QByteArray m_savedNavigationState;
};

class HoverHandlerRunner
{
public:
    using Callback = std::function<void(TextEditorWidget *, BaseHoverHandler *, int)>;
    using FallbackCallback = std::function<void(TextEditorWidget *)>;

    HoverHandlerRunner(TextEditorWidget *widget, QList<BaseHoverHandler *> &handlers)
        : m_widget(widget)
        , m_handlers(handlers)
    {
    }

    ~HoverHandlerRunner() { abortHandlers(); }

    void startChecking(const QTextCursor &textCursor, const Callback &callback, const FallbackCallback &fallbackCallback)
    {
        if (m_handlers.empty()) {
            fallbackCallback(m_widget);
            return;
        }

        // Does the last handler still applies?
        const int documentRevision = textCursor.document()->revision();
        const int position = Text::wordStartCursor(textCursor).position();
        if (m_lastHandlerInfo.applies(documentRevision, position, m_widget)) {
            callback(m_widget, m_lastHandlerInfo.handler, position);
            return;
        }

        if (isCheckRunning(documentRevision, position))
            return;

        // Update invocation data
        m_documentRevision = documentRevision;
        m_position = position;
        m_callback = callback;
        m_fallbackCallback = fallbackCallback;

        restart();
    }

    bool isCheckRunning(int documentRevision, int position) const
    {
        return m_currentHandlerIndex >= 0
            && m_documentRevision == documentRevision
            && m_position == position;
    }

    void checkNext()
    {
        QTC_ASSERT(m_currentHandlerIndex >= 0, return);
        QTC_ASSERT(m_currentHandlerIndex < m_handlers.size(), return);
        BaseHoverHandler *currentHandler = m_handlers[m_currentHandlerIndex];

        currentHandler->checkPriority(m_widget, m_position, [this](int priority) {
            onHandlerFinished(m_documentRevision, m_position, priority);
        });
    }

    void onHandlerFinished(int documentRevision, int position, int priority)
    {
        QTC_ASSERT(m_currentHandlerIndex >= 0, return);
        QTC_ASSERT(m_currentHandlerIndex < m_handlers.size(), return);
        QTC_ASSERT(documentRevision == m_documentRevision, return);
        QTC_ASSERT(position == m_position, return);

        BaseHoverHandler *currentHandler = m_handlers[m_currentHandlerIndex];
        if (priority > m_highestHandlerPriority) {
            m_highestHandlerPriority = priority;
            m_bestHandler = currentHandler;
        }

        // There are more, check next
        ++m_currentHandlerIndex;
        if (m_currentHandlerIndex < m_handlers.size()) {
            checkNext();
            return;
        }
        m_currentHandlerIndex = -1;

        // All were queried, run the best
        if (m_bestHandler) {
            m_lastHandlerInfo = LastHandlerInfo(m_bestHandler, m_documentRevision, m_position);
            m_callback(m_widget, m_bestHandler, m_position);
        } else {
            m_fallbackCallback(m_widget);
        }
    }

    void handlerRemoved(BaseHoverHandler *handler)
    {
        if (m_lastHandlerInfo.handler == handler)
            m_lastHandlerInfo = LastHandlerInfo();
        if (m_currentHandlerIndex >= 0)
            restart();
    }

    void abortHandlers()
    {
        for (BaseHoverHandler *handler : m_handlers)
            handler->abort();
        m_currentHandlerIndex = -1;
    }

private:
    void restart()
    {
        abortHandlers();

        if (m_handlers.empty())
            return;

        // Re-initialize process data
        m_currentHandlerIndex = 0;
        m_bestHandler = nullptr;
        m_highestHandlerPriority = BaseHoverHandler::Priority_None;

        // Start checking
        checkNext();
    }

    TextEditorWidget *m_widget;
    const QList<BaseHoverHandler *> &m_handlers;

    struct LastHandlerInfo {
        LastHandlerInfo() = default;
        LastHandlerInfo(BaseHoverHandler *handler, int documentRevision, int cursorPosition)
            : handler(handler)
            , documentRevision(documentRevision)
            , cursorPosition(cursorPosition)
        {}

        bool applies(int documentRevision, int cursorPosition, TextEditorWidget *widget) const
        {
            return handler
                && handler->lastHelpItemAppliesTo(widget)
                && documentRevision == this->documentRevision
                && cursorPosition == this->cursorPosition;
        }

        BaseHoverHandler *handler = nullptr;
        int documentRevision = -1;
        int cursorPosition = -1;
    } m_lastHandlerInfo;

    // invocation data
    Callback m_callback;
    FallbackCallback m_fallbackCallback;
    int m_position = -1;
    int m_documentRevision = -1;

    // processing data
    int m_currentHandlerIndex = -1;
    int m_highestHandlerPriority = BaseHoverHandler::Priority_None;
    BaseHoverHandler *m_bestHandler = nullptr;
};

struct CursorData
{
    QTextLayout *layout = nullptr;
    QPointF offset;
    int pos = 0;
    QPen pen;
};

struct PaintEventData
{
    PaintEventData(TextEditorWidget *editor, QPaintEvent *event, QPointF offset)
        : mainLayoutOffset(offset)
        , viewportRect(editor->viewport()->rect())
        , eventRect(event->rect())
        , doc(editor->document())
        , documentLayout(qobject_cast<TextDocumentLayout *>(doc->documentLayout()))
        , documentWidth(int(doc->size().width()))
        , textCursor(editor->textCursor())
        , isEditable(!editor->isReadOnly())
        , fontSettings(editor->textDocument()->fontSettings())
        , lineSpacing(fontSettings.lineSpacing())
        , searchScopeFormat(fontSettings.toTextCharFormat(C_SEARCH_SCOPE))
        , searchResultFormat(fontSettings.toTextCharFormat(C_SEARCH_RESULT))
        , visualWhitespaceFormat(fontSettings.toTextCharFormat(C_VISUAL_WHITESPACE))
        , trailingWhitespaceColor(fontSettings.colorScheme().formatFor(C_TRAILING_WHITESPACE)
                                      .foreground())
        , ifdefedOutFormat(fontSettings.toTextCharFormat(C_DISABLED_CODE))
        , inlayTextFormat(fontSettings.toTextCharFormat(C_INLAY_TEXT))
        , suppressSyntaxInIfdefedOutBlock(ifdefedOutFormat.foreground()
                                          != fontSettings.toTextCharFormat(C_TEXT).foreground())
        , tabSettings(editor->textDocument()->tabSettings())

    { }
    QPointF mainLayoutOffset;
    const QRect viewportRect;
    const QRect eventRect;
    qreal rightMargin = -1;
    const QTextDocument *doc;
    TextDocumentLayout *documentLayout;
    const int documentWidth;
    const QTextCursor textCursor;
    const bool isEditable;
    const FontSettingsData fontSettings;
    const int lineSpacing;
    const QTextCharFormat searchScopeFormat;
    const QTextCharFormat searchResultFormat;
    const QTextCharFormat visualWhitespaceFormat;
    const QColor trailingWhitespaceColor;
    const QTextCharFormat ifdefedOutFormat;
    const QTextCharFormat inlayTextFormat;
    const bool suppressSyntaxInIfdefedOutBlock;
    QAbstractTextDocumentLayout::PaintContext context;
    QTextBlock visibleCollapsedBlock;
    QPointF visibleCollapsedBlockOffset;
    QTextBlock block;
    QList<CursorData> cursors;
    const TabSettingsData tabSettings;
};

struct PaintEventBlockData
{
    QRectF boundingRect;
    QList<QTextLayout::FormatRange> selections;
    QTextLayout *layout = nullptr;
    int position = 0;
    int length = 0;
    QRectF scopeLabelRect;
};

struct ExtraAreaPaintEventData;

struct TextEditorPrivateHighlightBlocks
{
    QList<int> open;
    QList<int> close;
    QList<int> visualIndent;
    inline int count() const { return visualIndent.size(); }
    inline bool isEmpty() const { return open.isEmpty() || close.isEmpty() || visualIndent.isEmpty(); }
    inline bool operator==(const TextEditorPrivateHighlightBlocks &o) const {
        return (open == o.open && close == o.close && visualIndent == o.visualIndent);
    }
};

class SnippetTriggerModel final : public GenericProposalModel
{
    bool supportsPrefixExpansion() const final { return false; }
};

class SnippetTriggerProcessor final : public IAssistProcessor
{
public:
    SnippetTriggerProcessor(const QString &groupId, const QString &trigger, int basePosition)
        : m_groupId(groupId)
        , m_trigger(trigger)
        , m_basePosition(basePosition)
    {}

private:
    IAssistProposal *perform() final
    {
        SnippetAssistCollector collector(m_groupId, QIcon(":/texteditor/images/snippet.png"));
        collector.setTriggerFilter(m_trigger);
        auto model = GenericProposalModelPtr(new SnippetTriggerModel);
        model->loadContent(collector.collect());
        return new GenericProposal(m_basePosition, model);
    }

    const QString m_groupId;
    const QString m_trigger;
    const int m_basePosition;
};

// Offers the snippets that share the trigger in front of the cursor.
class SnippetTriggerProvider final : public IAssistProvider
{
public:
    void setGroupId(const QString &groupId) { m_groupId = groupId; }
    void setTrigger(const QString &trigger) { m_trigger = trigger; }
    void setBasePosition(int basePosition) { m_basePosition = basePosition; }

    IAssistProcessor *createProcessor(const AssistInterface *) const final
    {
        return new SnippetTriggerProcessor(m_groupId, m_trigger, m_basePosition);
    }

private:
    QString m_groupId;
    QString m_trigger;
    int m_basePosition = 0;
};

class TextEditorWidgetPrivate : public QObject
{
public:
    TextEditorWidgetPrivate(TextEditorWidget *parent);
    ~TextEditorWidgetPrivate() override;

    void updateLineSelectionColor();

    void print(QPrinter *printer);
    int printPageCount(QPrinter *printer) const;
    QTextDocument *createPrintDocument(bool selectionOnly) const;

    void maybeSelectLine();
    void extendSelectionToLines();
    void duplicateSelection(bool comment);
    void updateCannotDecodeInfo();
    void handOffDecodingErrorInfo(TextDocument *document);
    static TextEditorWidgetPrivate *forDocument(TextDocument *document);
    static void clearDecodingErrorsForDocument(TextDocument *document);
    static void clearDecodingErrorByteDataForDocument(TextDocument *document);
    static void replicateDecodingErrorInfo(TextDocument *document,
                                           TextEditorWidgetPrivate *source);
    void addDecodingErrorMarkers(const QList<qsizetype> &byteOffsets,
                                 const QByteArray &data = {});
    void updateDecodingErrorHighlights();
    void clearManualDecodingErrors();
    void navigateDecodingError(int direction);
    void collectToCircularClipboard();
    void setClipboardSelection();

    void setDocument(const QSharedPointer<TextDocument> &doc);
    void handleHomeKey(bool anchor, bool block);
    void handleBackspaceKey();
    void insertTypedText(MultiTextCursor &cursors, const QString &text, bool overwrite);
    void moveLineUpDown(bool up);
    void copyLineUpDown(bool up);
    void addSelectionNextFindMatch();
    void addCursorsToLineEnds();
    void saveCurrentCursorPositionForNavigation();
    void updateHighlights();
    void updateCurrentLineInScrollbar();
    void updateCurrentLineHighlight();
    int indentDepthForBlock(const QTextBlock &block, const PaintEventData &data);

    void drawFoldingMarker(QPainter *painter, const QPalette &pal,
                           const QRect &rect,
                           bool expanded,
                           bool active,
                           bool hovered) const;
    bool updateAnnotationBounds(const QTextBlock &block, TextDocumentLayout *layout,
                                bool annotationsVisible);
    qreal annotationItemOffset(const PaintEventBlockData &blockData) const;
    void updateLineAnnotation(const PaintEventData &data, const PaintEventBlockData &blockData,
                              QPainter &painter);
    void paintRightMarginArea(PaintEventData &data, QPainter &painter) const;
    void paintRightMarginLine(const PaintEventData &data, QPainter &painter) const;
    void paintBlockHighlight(const PaintEventData &data, QPainter &painter) const;
    void paintSearchResultOverlay(const PaintEventData &data, QPainter &painter) const;
    void paintSelectionOverlay(const PaintEventData &data, QPainter &painter) const;
    void paintIfDefedOutBlocks(const PaintEventData &data, QPainter &painter) const;
    void paintFindScope(const PaintEventData &data, QPainter &painter) const;
    void paintLineHighlight(const PaintEventData &data, QPainter &painter) const;
    void paintAnnotationHoverHighlight(const PaintEventData &data,
                                       const PaintEventBlockData &blockData,
                                       QPainter &painter) const;
    QRectF cursorBlockRect(const QTextDocument *doc,
                           const QTextBlock &block,
                           int cursorPosition,
                           QRectF blockBoundingRect = {},
                           bool *doSelection = nullptr) const;
    void paintCursorAsBlock(const PaintEventData &data,
                            QPainter &painter,
                            PaintEventBlockData &blockData,
                            int cursorPosition) const;
    void paintAdditionalVisualWhitespaces(PaintEventData &data, QPainter &painter, qreal top) const;
    void paintIndentDepth(PaintEventData &data, QPainter &painter, const PaintEventBlockData &blockData);
    bool hasFoldedReplacement(const QTextBlock &block) const;
    QRectF replacementRect(const QTextBlock &block, const QRectF &lineRect) const;
    void paintReplacement(PaintEventData &data, QPainter &painter, qreal top) const;
    bool paintsScopeLabels() const;
    QRectF paintScopeLabel(const PaintEventData &data,
                           const PaintEventBlockData &blockData,
                           QPainter &painter,
                           qreal top) const;
    void paintInlayHints(const PaintEventData &data, QPainter &painter,
                         const PaintEventBlockData &blockData,
                         const QPointF &mainLayoutOffset) const;
    std::optional<InlayHintChipRect> inlayHintAt(const QPoint &pos) const;
    QFontMetricsF inlayHintFontMetrics() const;
    qreal inlayHintWidthAfterCursorAt(
        const QTextBlock &block, const QTextLayout &layout, int positionInBlock) const;
    void paintWidgetBackground(const PaintEventData &data, QPainter &painter) const;
    void paintOverlays(const PaintEventData &data, QPainter &painter) const;
    void paintCursor(const PaintEventData &data, QPainter &painter) const;

    void setupBlockLayout(const PaintEventData &data, QPainter &painter,
                          PaintEventBlockData &blockData) const;
    void setupSelections(const PaintEventData &data, PaintEventBlockData &blockData) const;
    void addCursorsPosition(PaintEventData &data,
                           QPainter &painter,
                           const PaintEventBlockData &blockData,
                           const QList<QTextCursor> &paintedCursors) const;
    // skips document-invisible blocks and blocks hidden in this widget's
    // layout only (e.g. unchanged lines collapsed by the inline diff editor)
    QTextBlock nextVisibleBlock(const QTextBlock &block) const;
    QTextBlock previousVisibleBlock(const QTextBlock &block) const;
    bool isBlockVisibleInEditor(const QTextBlock &block) const;
    void scheduleCleanupAnnotationCache();
    void cleanupAnnotationCache();

    // extra area paint methods
    int annotationGutterWidth(const QFontMetrics &metrics) const;
    bool isInAnnotationGutter(int x) const;
    const TextEditorWidget::AnnotationGutterItem *annotationGutterItem(int blockNumber) const;
    bool sharesAnnotationGroup(const TextEditorWidget::AnnotationGutterItem *item,
                               int otherLine) const;
    void updateAnnotationHover(int line);
    void paintAnnotationGutter(QPainter &painter, const ExtraAreaPaintEventData &data,
                               const QRectF &blockBoundingRect) const;
    std::optional<TextEditorWidget::AnnotationGutter> m_annotationGutter;
    QString m_hoveredAnnotationId;
    int m_firstHoveredAnnotationLine = -1;
    int m_lastHoveredAnnotationLine = -1;
    QString m_annotationGutterWidthSample;
    void paintLineNumbers(QPainter &painter, const ExtraAreaPaintEventData &data,
                          const QRectF &blockBoundingRect) const;
    int leadingTextWidth() const;
    void paintLeadingTexts(QPainter &painter, const ExtraAreaPaintEventData &data,
                           const QRectF &blockBoundingRect) const;
    void paintTextMarks(QPainter &painter, const ExtraAreaPaintEventData &data,
                        const QRectF &blockBoundingRect) const;
    void paintCodeFolding(QPainter &painter, const ExtraAreaPaintEventData &data,
                          const QRectF &blockBoundingRect) const;
    void paintRevisionMarker(QPainter &painter, const ExtraAreaPaintEventData &data,
                             const QRectF &blockBoundingRect) const;
    void paintDiffChangeSigns(QPainter &painter, const ExtraAreaPaintEventData &data,
                              const QRectF &blockBoundingRect) const;
    // width of the +/- diff sign column in the extra area, 0 when the feature
    // is off or the editor shows no inline diff
    int diffChangeSignWidth(const QFontMetrics &fm) const;
    bool hasDiffChangeSigns() const;

    void toggleBlockVisible(const QTextBlock &block);
    QRect foldBox();

    QTextBlock foldedBlockAt(const QPoint &pos, QRect *box = nullptr) const;

    bool isMouseNavigationEvent(QMouseEvent *e) const;
    void requestUpdateLink(QMouseEvent *e);
    void updateLink();
    void showLink(const Utils::Link &);
    void clearLink();

    void universalHelper(); // test function for development

    bool cursorMoveKeyEvent(QKeyEvent *e);

    void processTooltipRequest(const QTextCursor &c, int hoveredPosition = -1);
    bool processAnnotaionTooltipRequest(const QTextBlock &block, const QPoint &pos) const;
    bool processScopeEndTooltipRequest(const QTextBlock &block,
                                       int hoveredPosition,
                                       const QPoint &globalPos) const;
    void updateHoveredBlock(int blockNumber);
    void updateBlockRow(int blockNumber);
    void showTextMarksToolTip(const QPoint &pos,
                              const TextMarks &marks,
                              const TextMark *mainTextMark = nullptr) const;

    void transformSelection(TransformationMethod method);

    void slotUpdateExtraAreaWidth(std::optional<int> width = {});
    void slotUpdateBlockCount();
    void slotUpdateRequest(const QRect &r, int dy);
    void slotUpdateBlockNotify(const QTextBlock &);
    void updateSpellCheckRange();
    void scheduleUpdateSpellCheckRange();
    void updateTabStops();
    void applyTabSettings();
    void applyFontSettingsDelayed();
    void markRemoved(TextMark *mark);

    void editorContentsChange(int position, int charsRemoved, int charsAdded);
    void documentAboutToBeReloaded();
    void documentReloadFinished(bool success);
    void updateReadOnlyState();
    void highlightSearchResultsSlot(const QString &txt, FindFlags findFlags);
    void setupScrollBar();
    void highlightSearchResultsInScrollBar();
    void scheduleUpdateHighlightScrollBar();
    void slotFoldChanged(const int blockNumber, bool folded);
    void updateHighlightScrollBarNow();
    struct SearchResult {
        int start;
        int length;
    };
    void addSearchResultsToScrollBar(
        const Id &category,
        const QList<SearchResult> &results,
        Theme::Color color,
        Highlight::Priority prio);
    void addSearchResultsToScrollBar(const QList<SearchResult> &results);
    void addSelectionHighlightToScrollBar(const QList<SearchResult> &selections);
    void adjustScrollBarRanges();

    void setFindScope(const MultiTextCursor &scope);

    void updateCursorPosition();

    // parentheses matcher
    void _q_matchParentheses();
    void _q_highlightBlocks();
    void autocompleterHighlight(const QTextCursor &cursor = QTextCursor());
    void updateAnimator(QPointer<TextEditorAnimator> animator, QPainter &painter);
    void cancelCurrentAnimations();
    void slotSelectionChanged();
    void _q_animateUpdate(const QTextCursor &cursor, QPointF lastPos, QRectF rect);
    void updateCodeFoldingVisible();
    void setupToolBar();
    enum class ActionOwnership { Owned, External };
    bool addExtraToolBarItem(const Key &before, const Key &id, const QString &displayName,
                             QWidget *widget, QAction *action, ActionOwnership ownership);
    void removeExtraToolBarItem(const Key &id);
    void updateToolBarStretch();
    void updateToolBarToolsVisible();
    bool eventFilter(QObject *watched, QEvent *event) override;
    void updateFileLineEndingVisible();
    void updateTabSettingsButtonVisible();

    void reconfigure();
    void updateSyntaxInfoBar(const HighlighterHelper::Definitions &definitions, const QString &fileName);
    void removeSyntaxInfoBar();
    void configureGenericHighlighter(const KSyntaxHighlighting::Definition &definition);
    void setupFromDefinition(const KSyntaxHighlighting::Definition &definition);
    KSyntaxHighlighting::Definition currentDefinition();
    void rememberCurrentSyntaxDefinition();
    void openLinkUnderCursor(bool openInNextSplit,
                             const std::function<void(bool opened)> &answer = {});
    void openTypeUnderCursor(bool openInNextSplit);
    qreal charWidth() const;
    qreal tabStopDistance() const;

    std::unique_ptr<EmbeddedWidgetInterface> insertWidget(QWidget *widget, int pos);
    void forceUpdateScrollbarSize();

    // actions
    void registerActions();
    void updateActions();
    void updateOptionalActions();
    void updateRedoAction();
    void updateUndoAction();
    void updateCopyAction(bool on);

    void updateCenteringContentMargins();
    bool detectCombinedEditor() const;
    void setBackgroundColor();

public:
    TextEditorWidget *q;
    Utils::StyledBarItemGroup *m_toolBarItems = nullptr;
    Utils::StyledBar *m_toolBarWidget = nullptr;
    QToolBar *m_toolBar = nullptr;
    class ExtraToolBarItem
    {
    public:
        Key id;
        QPointer<QWidget> widget;
        QPointer<QAction> action; // Its visibility is the one of the item.
        ActionOwnership ownership = ActionOwnership::External;
    };
    QList<ExtraToolBarItem> m_extraToolBarItems;
    KeyList m_leftToolBarItems;
    KeyList m_expandingToolBarItems;
    QPointer<QWidget> m_toolbarOutline;
    LineColumnButton *m_cursorPositionButton = nullptr;
    TabSettingsButton *m_tabSettingsButton = nullptr;
    QToolButton *m_fileEncodingButton = nullptr;
    TextEditorWidgetFind *m_find = nullptr;

    QToolButton *m_fileLineEnding = nullptr;

    uint m_optionalActionMask = OptionalActions::None;
    bool m_contentsChanged = false;
    bool m_contentsChangedAtCursor = false;
    bool m_lastCursorChangeWasInteresting = false;
    std::shared_ptr<void> m_suggestionBlocker;

    QSharedPointer<TextDocument> m_document;
    QList<QMetaObject::Connection> m_documentConnections;
    QByteArray m_tempState;

    bool m_parenthesesMatchingEnabled = false;
    QTimer m_parenthesesMatchingTimer;

    QWidget *m_extraArea = nullptr;
    mutable QStringList m_leadingTexts; // What m_leadingTextWidth was measured for
    mutable QFont m_leadingTextFont;
    mutable int m_leadingTextWidth = 0;

    Id m_tabSettingsId;
    DisplaySettingsData m_displaySettings;
    // per 0-based block number, the +/- sign for a changed (added or removed)
    // main line published by an InlineDiffDecorator; ghost (removed) rows carry
    // their own sign and are detected from the layout instead
    QHash<int, QChar> m_diffChangeSigns;
    bool m_diffHasRemovedRows = false;
    // the distinct sign glyphs currently in use, the column is sized after them
    QString m_diffSignGlyphs;
    bool m_annotationsrRight = true;
    MarginSettingsData m_marginSettings;
    MarginSettingsData m_configuredMarginSettings;
    std::optional<int> m_appliedMaxLineLength;
    // apply when making visible the first time, for the split case
    bool m_fontSettingsNeedsApply = true;
    bool m_wasNotYetShown = true;
    BehaviorSettingsData m_behaviorSettings;

    int extraAreaSelectionAnchorBlockNumber = -1;
    int extraAreaToggleMarkBlockNumber = -1;
    int extraAreaHighlightFoldedBlockNumber = -1;
    int extraAreaPreviousMarkTooltipRequestedLine = -1;

    mutable TextEditorOverlay m_overlay;
    mutable SnippetOverlay m_snippetOverlay;
    mutable TextEditorOverlay m_searchResultOverlay;
    mutable TextEditorOverlay m_selectionHighlightOverlay;
    bool snippetCheckCursor(const QTextCursor &cursor);
    void snippetTabOrBacktab(bool forward);
    void showSnippetChoices(const QTextCursor &cursor);
    void finishSnippet();
    void applySnippetChoice(const QString &choice);
    SnippetChoiceAssistProvider m_snippetChoiceAssistProvider{
        [this](const QString &choice) { applySnippetChoice(choice); }};
    QString snippetGroupId() const;
    bool expandSnippetTrigger();
    SnippetTriggerProvider m_snippetTriggerProvider;
    QSet<int> m_foldedBlockCache;

    struct AnnotationRect
    {
        QRectF rect;
        const TextMark *mark;
        friend bool operator==(const AnnotationRect &a, const AnnotationRect &b)
        { return a.mark == b.mark && a.rect == b.rect; }
    };
    bool cleanupAnnotationRectsScheduled = false;
    int m_hoveredBlockNumber = -1;
    bool spellCheckRangeUpdateScheduled = false;
    QMap<int, QList<AnnotationRect>> m_annotationRects;
    QRectF getLastLineLineRect(const QTextBlock &block);

    RefactorOverlay m_refactorOverlay;
    HelpItem m_contextHelpItem;

    QBasicTimer foldedBlockTimer;
    int visibleFoldedBlockNumber = -1;
    int suggestedVisibleFoldedBlockNumber = -1;
    void clearVisibleFoldedBlock();
    bool m_mouseOnFoldedMarker = false;
    void foldLicenseHeader();

    QBasicTimer autoScrollTimer;

    // Middle-button auto-scroll. Only used where the middle button is not already the
    // X11 selection paste, i.e. clipboard()->supportsSelection() is false.
    QBasicTimer m_middleClickScrollTimer;
    QPoint m_middleClickScrollAnchor;
    QPoint m_middleClickScrollPos;
    bool m_middleClickScrolling = false;
    void startMiddleClickScroll(const QPoint &viewportPos);
    void stopMiddleClickScroll();
    void doMiddleClickScroll();

    uint m_marksVisible : 1;
    uint m_codeFoldingVisible : 1;
    uint m_codeFoldingSupported : 1;
    uint m_revisionsVisible : 1;
    uint m_lineNumbersVisible : 1;
    uint m_highlightCurrentLine : 1;
    uint m_requestMarkEnabled : 1;
    uint m_lineSeparatorsAllowed : 1;
    uint m_maybeFakeTooltipEvent : 1;
    int m_visibleWrapColumn = 0;

    Utils::Link m_currentLink;
    bool m_linkPressed = false;
    QTextCursor m_pendingLinkUpdate;
    QTextCursor m_lastLinkUpdate;

    QRegularExpression m_searchExpr;
    mutable QList<std::pair<int, int>> m_multiLineMatches;
    mutable int m_multiLineMatchesRevision = -1;
    QString m_findText;
    FindFlags m_findFlags;
    void highlightSearchResults(const QTextBlock &block, const PaintEventData &data) const;
    const QList<std::pair<int, int>> &multiLineMatches() const;
    void highlightMultiLineMatches(int firstPosition, int lastPosition) const;
    void highlightSelection(const QTextBlock &block, const PaintEventData &data) const;
    QTimer m_delayedUpdateTimer;

    void setExtraSelections(Utils::Id kind, const QList<QTextEdit::ExtraSelection> &selections);
    QHash<Utils::Id, QList<QTextEdit::ExtraSelection>> m_extraSelections;

    void startCursorFlashTimer();
    void resetCursorFlashTimer();
    QBasicTimer m_cursorFlashTimer;
    bool m_cursorVisible = false;
    bool m_paintOnlyMainCursor = false;
    QList<QTextCursor> paintedCursors() const;
    bool m_moveLineUndoHack = false;
    void updateCursorSelections();
    QString identicalSingleLineSelection() const;
    void moveCursor(QTextCursor::MoveOperation operation,
                    QTextCursor::MoveMode mode = QTextCursor::MoveAnchor);
    QRect cursorUpdateRect(const MultiTextCursor &cursor);

    Utils::MultiTextCursor m_findScope;

    QTextCursor m_selectBlockAnchor;

    void moveCursorVisible(bool ensureVisible = true);

    int visualIndent(const QTextBlock &block) const;
    TextEditorPrivateHighlightBlocks m_highlightBlocksInfo;
    QTimer m_highlightBlocksTimer;

    CodeAssistant m_codeAssistant;

    QList<BaseHoverHandler *> m_hoverHandlers; // Not owned
    HoverHandlerRunner m_hoverHandlerRunner;

    QPointer<QSequentialAnimationGroup> m_navigationAnimation;

    QPointer<TextEditorAnimator> m_bracketsAnimator;

    // Animation and highlighting of auto completed text
    QPointer<TextEditorAnimator> m_autocompleteAnimator;
    bool m_skipFormatOnPaste = false;
    bool m_keepAutoCompletionHighlight = false;
    QTextCursor m_autoCompleteHighlightPos;
    void updateAutoCompleteHighlight();

    // Where typing with multiple cursors left off, to continue its undo step.
    int m_typingRevision = -1;
    QList<int> m_typingPositions;

    QSet<int> m_cursorBlockNumbers;
    int m_blockCount = 0;

    QPoint m_markDragStart;
    bool m_markDragging = false;
    QCursor m_markDragCursor;
    TextMark* m_dragMark = nullptr;
    QTextCursor m_dndCursor;

    QScopedPointer<AutoCompleter> m_autoCompleter;
    CommentDefinition m_commentDefinition;

    QList<SearchResult> m_searchResults;
    QList<SearchResult> m_selectionResults;
    QList<SearchResult> m_decodingErrorResults;
    struct DecodingErrorMarker
    {
        QTextCursor cursor;
        QString originalText;
    };
    struct DecodingErrorInfo
    {
        QList<DecodingErrorMarker> markers;
        QList<qsizetype> byteOffsets;
        QByteArray data;
        bool markersTruncated = false;
        int currentError = -1;
        bool cleanupActive = false;
    };
    static bool decodingErrorMarkerWasEdited(const DecodingErrorMarker &marker);
    DecodingErrorInfo m_decodingErrorInfo;
    bool m_updatingDecodingErrorInfo = false;
    bool m_ownsDecodingErrorInfo = false;
    bool m_documentReloading = false;
    QTimer m_scrollBarUpdateTimer;
    HighlightScrollBarController *m_highlightScrollBarController = nullptr;
    QHash<Id, QList<TextEditorWidget::ScrollBarHighlight>> m_scrollBarHighlights;
    MinimapController *m_minimapController = nullptr;
    // in-editor merge conflict resolution controls; off for editors that
    // provide their own (e.g. the inline diff editor)
    bool m_mergeConflictResolutionEnabled = true;
    QPointer<MergeConflictController> m_mergeConflictController;
    void updateMergeConflictController();
    std::optional<bool> m_minimapVisible;

    bool m_scrollBarUpdateScheduled = false;

    const MultiTextCursor m_cursors;
    struct BlockSelection
    {
        int blockNumber = -1;
        int column = -1;
        int anchorBlockNumber = -1;
        int anchorColumn = -1;
    };
    QList<BlockSelection> m_blockSelections;
    int visualColumnAt(const QString &text, int position) const;
    int positionAtVisualColumn(const QString &text, int column) const;
    QList<QTextCursor> generateCursorsForBlockSelection(const BlockSelection &blockSelection);
    void initBlockSelection();
    void clearBlockSelection();
    void handleMoveBlockSelection(QTextCursor::MoveOperation op);

    class UndoCursor
    {
    public:
        int position = 0;
        int anchor = 0;
    };
    using UndoMultiCursor = QList<UndoCursor>;
    QMap<int, UndoMultiCursor> m_undoCursors;
    QMap<int, UndoMultiCursor> m_redoCursors;
    UndoMultiCursor m_cursorsBeforeEdit;
    int m_undoStepsBeforeEdit = 0;
    int m_revisionAfterEdit = 0;

    UndoMultiCursor currentCursors() const;
    void rememberCursorsBeforeEdit();
    void rememberDocumentState();
    void documentContentsChanged();
    void addUndoCursors();
    void trimUndoCursors();
    void restoreCursors(const UndoMultiCursor &cursors);
    void undoRedo(bool undo);

    mutable QPair<QFont, qreal> m_charWidthCache;
    QList<int> m_visualIndentCache;
    // By block number, the number of the block conditionalStartBlock() returned, or -1.
    QHash<int, int> m_conditionalStartCache;
    int m_visualIndentOffset = 0;

    void insertSuggestion(std::unique_ptr<TextSuggestion> &&suggestion);
    void updateSuggestion();
    void clearCurrentSuggestion();
    void updateSuggestionActions();

    QTextBlock m_suggestionBlock;
    int m_numEmbeddedWidgets = 0;

    Context m_editorContext;
    QAction *m_undoAction = nullptr;
    QAction *m_redoAction = nullptr;
    QAction *m_copyAction = nullptr;
    QAction *m_copyHtmlAction = nullptr;
    QAction *m_cutAction = nullptr;
    QAction *m_autoIndentAction = nullptr;
    QAction *m_autoFormatAction = nullptr;
    QAction *m_visualizeWhitespaceAction = nullptr;
    QAction *m_textWrappingAction = nullptr;
    QAction *m_unCommentSelectionAction = nullptr;
    QAction *m_unfoldAllAction = nullptr;
    QAction *m_followSymbolAction = nullptr;
    QAction *m_followSymbolInNextSplitAction = nullptr;
    QAction *m_followToTypeAction = nullptr;
    QAction *m_followToTypeInNextSplitAction = nullptr;
    QAction *m_findUsageAction = nullptr;
    QAction *m_openCallHierarchyAction = nullptr;
    QAction *m_openTypeHierarchyAction = nullptr;
    QAction *m_renameSymbolAction = nullptr;
    QAction *m_jumpToFileAction = nullptr;
    QAction *m_jumpToFileInNextSplitAction = nullptr;
    QList<QAction *> m_modifyingActions;
    QList<QAction *> m_suggestionActions;

    QSingleTaskTreeRunner m_searchRunner;
    QSingleTaskTreeRunner m_selectionHighlightRunner;

    bool m_isCombinedEditor = false;
};

class TextEditorWidgetFind : public BaseTextFind<TextEditorWidget>
{
public:
    TextEditorWidgetFind(TextEditorWidget *editor)
        : BaseTextFind(editor)
        , m_editor(editor)
    {
        setResultHighlightingEnabled(false);
        setMultiTextCursorProvider([editor]() { return editor->multiTextCursor(); });
    }

    bool supportsSelectAll() const override { return true; }
    void selectAll(const QString &txt, FindFlags findFlags) override;

    void cancelCurrentSelectAll();

private:
    TextEditorWidget * const m_editor;
    QSingleTaskTreeRunner m_taskTreeRunner;
};

static QTextCursor selectRange(QTextDocument *textDocument, const Text::Range &range,
                               TextEditorWidgetPrivate::SearchResult *searchResult = nullptr)
{
    const int startLine = qMax(range.begin.line - 1, 0);
    const int startColumn = qMax(range.begin.column, 0);
    const int endLine = qMax(range.end.line - 1, 0);
    const int endColumn = qMax(range.end.column, 0);
    const int startPosition = textDocument->findBlockByNumber(startLine).position() + startColumn;
    const int endPosition = textDocument->findBlockByNumber(endLine).position() + endColumn;
    QTextCursor textCursor(textDocument);
    textCursor.setPosition(startPosition);
    textCursor.setPosition(endPosition, QTextCursor::KeepAnchor);
    if (searchResult)
        *searchResult = {startPosition + 1, endPosition + 1};
    return textCursor;
}

void TextEditorWidgetFind::selectAll(const QString &txt, FindFlags findFlags)
{
    if (txt.isEmpty())
        return;

    const auto onSetup = [this, txt, findFlags](Async<SearchResultItems> &task) {
        task.setConcurrentCallData(Utils::searchInContents, txt, findFlags,
                                   m_editor->textDocument()->filePath(),
                                   m_editor->textDocument()->plainText());
    };
    const auto onDone = [this](const Async<SearchResultItems> &task) {
        if (!task.isResultAvailable())
            return;
        const SearchResultItems &results = task.result();
        if (results.isEmpty())
            return;
        const auto cursorForResult = [this](const SearchResultItem &item) {
            return selectRange(m_editor->document(), item.mainRange());
        };
        QList<QTextCursor> cursors = Utils::transform(results, cursorForResult);
        cursors = Utils::filtered(cursors, [this](const QTextCursor &c) {
            return m_editor->inFindScope(c);
        });
        m_editor->setMultiTextCursor(MultiTextCursor(cursors));
        m_editor->setFocus();
    };
    m_taskTreeRunner.start({AsyncTask<SearchResultItems>(onSetup, onDone)});
}

void TextEditorWidgetFind::cancelCurrentSelectAll()
{
    m_taskTreeRunner.reset();
}

TextEditorWidgetPrivate::TextEditorWidgetPrivate(TextEditorWidget *parent)
    : q(parent)
    , m_suggestionBlocker((void *) this, [](void *) {})
    , m_overlay(q)
    , m_snippetOverlay(q)
    , m_searchResultOverlay(q)
    , m_selectionHighlightOverlay(q)
    , m_refactorOverlay(q)
    , m_marksVisible(false)
    , m_codeFoldingVisible(false)
    , m_codeFoldingSupported(false)
    , m_revisionsVisible(false)
    , m_lineNumbersVisible(true)
    , m_highlightCurrentLine(true)
    , m_requestMarkEnabled(true)
    , m_lineSeparatorsAllowed(false)
    , m_maybeFakeTooltipEvent(false)
    , m_codeAssistant(parent)
    , m_hoverHandlerRunner(parent, m_hoverHandlers)
    , m_autoCompleter(new AutoCompleter)
    , m_editorContext(Id::generate())
{
    m_selectionHighlightOverlay.show();
    m_find = new TextEditorWidgetFind(q);
    connect(
        m_find,
        &BaseTextFindBase::highlightAllRequested,
        this,
        &TextEditorWidgetPrivate::highlightSearchResultsSlot);
    connect(m_find, &BaseTextFindBase::findScopeChanged, this, &TextEditorWidgetPrivate::setFindScope);
    Aggregation::aggregate({q, m_find});

    m_extraArea = new TextEditExtraArea(q);
    m_extraArea->setMouseTracking(true);

    m_toolBarItems = new Utils::StyledBarItemGroup;
    m_toolBar = new QToolBar;
    m_toolBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);

    const int spacing = q->style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing) / 2;
    m_fileLineEnding = new QToolButton(q);
    m_fileLineEnding->setContentsMargins(spacing, 0, spacing, 0);

    m_fileEncodingButton = new QToolButton;
    m_fileEncodingButton->setContentsMargins(spacing, 0, spacing, 0);

    m_cursorPositionButton = new LineColumnButton(q);
    m_cursorPositionButton->setContentsMargins(spacing, 0, spacing, 0);

    m_tabSettingsButton = new TabSettingsButton(q);
    m_tabSettingsButton->setContentsMargins(spacing, 0, spacing, 0);

    m_extraSelections.reserve(NExtraSelectionKinds);

    connect(&m_codeAssistant, &CodeAssistant::finished,
            q, &TextEditorWidget::assistFinished);

    connect(q, &PlainTextEdit::blockCountChanged,
            this, &TextEditorWidgetPrivate::slotUpdateBlockCount);

    connect(q, &PlainTextEdit::modificationChanged,
            m_extraArea, QOverload<>::of(&QWidget::update));

    connect(q, &PlainTextEdit::cursorPositionChanged,
            q, &TextEditorWidget::slotCursorPositionChanged);

    connect(q, &PlainTextEdit::cursorPositionChanged,
            this, &TextEditorWidgetPrivate::updateCursorPosition);

    connect(q, &PlainTextEdit::cursorPositionChanged,
            this, &TextEditorWidgetPrivate::rememberCursorsBeforeEdit);
    connect(q, &PlainTextEdit::selectionChanged,
            this, &TextEditorWidgetPrivate::rememberCursorsBeforeEdit);

    connect(q, &PlainTextEdit::updateRequest,
            this, &TextEditorWidgetPrivate::slotUpdateRequest);

    // Scrolling moves the lines under a mouse that does not move.
    connect(q->verticalScrollBar(), &QScrollBar::valueChanged,
            this, [this] {
        updateHoveredBlock(-1);
        updateAnnotationHover(-1);
    });

    connect(q, &PlainTextEdit::selectionChanged,
            this, &TextEditorWidgetPrivate::slotSelectionChanged);

    connect(q, &PlainTextEdit::undoAvailable,
            this, &TextEditorWidgetPrivate::updateUndoAction);

    connect(q, &PlainTextEdit::redoAvailable,
            this, &TextEditorWidgetPrivate::updateRedoAction);

    connect(q, &PlainTextEdit::copyAvailable,
            this, &TextEditorWidgetPrivate::updateCopyAction);

    m_parenthesesMatchingTimer.setSingleShot(true);
    m_parenthesesMatchingTimer.setInterval(50);
    connect(&m_parenthesesMatchingTimer, &QTimer::timeout,
            this, &TextEditorWidgetPrivate::_q_matchParentheses);

    m_highlightBlocksTimer.setSingleShot(true);
    connect(&m_highlightBlocksTimer, &QTimer::timeout,
            this, &TextEditorWidgetPrivate::_q_highlightBlocks);

    m_scrollBarUpdateTimer.setSingleShot(true);
    connect(&m_scrollBarUpdateTimer, &QTimer::timeout,
            this, &TextEditorWidgetPrivate::highlightSearchResultsInScrollBar);

    m_delayedUpdateTimer.setSingleShot(true);
    connect(&m_delayedUpdateTimer, &QTimer::timeout,
            q->viewport(), QOverload<>::of(&QWidget::update));

    connect(m_fileEncodingButton, &QToolButton::clicked,
            q, &TextEditorWidget::selectEncoding);

    connect(m_fileLineEnding, &QToolButton::clicked, ActionManager::instance(), [this] {
        QMenu *menu = new QMenu(q);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(Tr::tr("Unix Line Endings (LF)"),
                        [this] { q->selectLineEnding(TextFileFormat::LFLineTerminator); });
        menu->addAction(Tr::tr("Windows Line Endings (CRLF)"),
                        [this] { q->selectLineEnding(TextFileFormat::CRLFLineTerminator); });
        menu->popup(QCursor::pos());
    });

    // Connect to settings change signals
    connect(&globalTypingSettings(), &AspectContainer::changed, this, [this] {
        q->setTypingSettings(globalTypingSettings().data());
    });
    connect(&globalStorageSettings(), &AspectContainer::changed, this, [this] {
        q->setStorageSettings(globalStorageSettings().data());
    });
    connect(&globalBehaviorSettings(), &AspectContainer::changed, this, [this] {
        q->setBehaviorSettings(globalBehaviorSettings().data());
    });
    connect(&TextEditor::marginSettings(), &MarginSettings::changed, this, [this](){
        q->setConfiguredMarginSettings(TextEditor::marginSettings().data());
    });
    connect(&TextEditor::displaySettings(), &DisplaySettings::changed, this, [this](){
        q->setDisplaySettings(TextEditor::displaySettings().data());
    });
    connect(&globalCompletionSettings(), &AspectContainer::changed,
            q, &TextEditorWidget::updateCompletionSettings);
    connect(&globalExtraEncodingSettings(), &AspectContainer::changed, this, [this] {
        q->setExtraEncodingSettings(globalExtraEncodingSettings().data());
    });

    auto context = new Core::IContext(this);
    context->setWidget(q);
    context->setContext(m_editorContext);
    Core::ICore::addContextObject(context);

    registerActions();
    updateActions();
}

TextEditorWidgetPrivate::~TextEditorWidgetPrivate()
{
    handOffDecodingErrorInfo(m_document.data());
    QTextDocument *doc = m_document->document();
    QTC_CHECK(doc);
    auto documentLayout = qobject_cast<TextDocumentLayout*>(doc->documentLayout());
    QTC_CHECK(documentLayout);
    QTC_CHECK(m_document.data());
    documentLayout->disconnect(this);
    documentLayout->disconnect(m_extraArea);
    doc->disconnect(this);
    m_document.data()->disconnect(this);
    q->disconnect(documentLayout);
    q->disconnect(this);
    delete m_toolBarWidget;
    delete m_toolBarItems;
    delete m_highlightScrollBarController;
    delete m_minimapController;
}

TextEditorWidgetPrivate *TextEditorWidgetPrivate::forDocument(TextDocument *document)
{
    TextEditorWidgetPrivate *fallback = nullptr;
    for (TextEditorWidget *textEditorWidget : registeredTextEditorWidgetsForDocument(document)) {
        TextEditorWidgetPrivate *widget = textEditorWidget->d.get();
        if (widget->m_ownsDecodingErrorInfo)
            return widget;
        if (!widget->m_decodingErrorInfo.markers.isEmpty())
            fallback = widget;
        else if (!fallback)
            fallback = widget;
    }
    return fallback;
}

void TextEditorWidgetPrivate::clearDecodingErrorsForDocument(TextDocument *document)
{
    for (TextEditorWidget *textEditorWidget : registeredTextEditorWidgetsForDocument(document)) {
        TextEditorWidgetPrivate *widget = textEditorWidget->d.get();
        widget->m_ownsDecodingErrorInfo = false;
        widget->clearManualDecodingErrors();
    }
}

void TextEditorWidgetPrivate::clearDecodingErrorByteDataForDocument(TextDocument *document)
{
    for (TextEditorWidget *textEditorWidget : registeredTextEditorWidgetsForDocument(document)) {
        DecodingErrorInfo &info = textEditorWidget->d->m_decodingErrorInfo;
        info.byteOffsets.clear();
        info.data.clear();
    }
}

bool TextEditorWidgetPrivate::decodingErrorMarkerWasEdited(const DecodingErrorMarker &marker)
{
    return !marker.cursor.hasSelection()
           || marker.cursor.selectedText() != marker.originalText;
}

void TextEditorWidgetPrivate::replicateDecodingErrorInfo(TextDocument *document,
                                                          TextEditorWidgetPrivate *source)
{
    for (TextEditorWidget *textEditorWidget : registeredTextEditorWidgetsForDocument(document)) {
        TextEditorWidgetPrivate *target = textEditorWidget->d.get();
        if (target == source)
            continue;
        target->m_decodingErrorInfo = source->m_decodingErrorInfo;
        target->updateDecodingErrorHighlights();
    }
}

static QFrame *createSeparator(const QString &styleSheet)
{
    QFrame* separator = new QFrame();
    separator->setStyleSheet(styleSheet);
    separator->setFrameShape(QFrame::HLine);
    QSizePolicy sizePolicy = separator->sizePolicy();
    sizePolicy.setHorizontalPolicy(QSizePolicy::MinimumExpanding);
    separator->setSizePolicy(sizePolicy);

    return separator;
}

static QLayout *createSeparatorLayout()
{
    QString styleSheet = "color: gray";

    QFrame* separator1 = createSeparator(styleSheet);
    QFrame* separator2 = createSeparator(styleSheet);
    auto label = new QLabel(Tr::tr("Other annotations"));
    label->setStyleSheet(styleSheet);

    auto layout = new QHBoxLayout;
    layout->addWidget(separator1);
    layout->addWidget(label);
    layout->addWidget(separator2);

    return layout;
}

static QLabel *createAnnotationSettingsLink()
{
    auto label = new QLabel("<small><i><a href>Annotation Settings</a></i></small>");
    QObject::connect(label, &QLabel::linkActivated, []() {
        Utils::ToolTip::hideImmediately();
        Core::ICore::showSettings(Constants::TEXT_EDITOR_DISPLAY_SETTINGS);
    });
    return label;
}

void TextEditorWidgetPrivate::showTextMarksToolTip(const QPoint &pos,
                                                   const TextMarks &marks,
                                                   const TextMark *mainTextMark) const
{
    if (!mainTextMark && marks.isEmpty())
        return; // Nothing to show

    TextMarks allMarks = marks;

    auto layout = new QGridLayout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);

    if (mainTextMark) {
        mainTextMark->addToToolTipLayout(layout);
        if (allMarks.size() > 1)
            layout->addLayout(createSeparatorLayout(), layout->rowCount(), 0, 1, -1);
    }

    Utils::sort(allMarks, [](const TextMark *mark1, const TextMark *mark2) {
        return mark1->priority() > mark2->priority();
    });

    for (const TextMark *mark : std::as_const(allMarks)) {
        if (mark != mainTextMark)
            mark->addToToolTipLayout(layout);
    }

    layout->addWidget(createAnnotationSettingsLink(),
                      layout->rowCount(), 0, 1, -1, Qt::AlignRight);
    ToolTip::show(pos, layout, q);
}

} // namespace Internal

QString TextEditorWidget::plainTextFromSelection(const QTextCursor &cursor) const
{
    // Copy the selected text as plain text
    QString text = cursor.selectedText();
    return TextDocument::convertToPlainText(text);
}

QString TextEditorWidget::plainTextFromSelection(const Utils::MultiTextCursor &cursor) const
{
    return TextDocument::convertToPlainText(cursor.selectedText());
}

static const char kTextBlockMimeType[] = "application/vnd.qtcreator.blocktext";

Id TextEditorWidget::SnippetPlaceholderSelection("TextEdit.SnippetPlaceHolderSelection");
Id TextEditorWidget::CurrentLineSelection("TextEdit.CurrentLineSelection");
Id TextEditorWidget::ParenthesesMatchingSelection("TextEdit.ParenthesesMatchingSelection");
Id TextEditorWidget::AutoCompleteSelection("TextEdit.AutoCompleteSelection");
Id TextEditorWidget::CodeWarningsSelection("TextEdit.CodeWarningsSelection");
Id TextEditorWidget::CodeSemanticsSelection("TextEdit.CodeSemanticsSelection");
Id TextEditorWidget::CursorSelection("TextEdit.CursorSelection");
Id TextEditorWidget::UndefinedSymbolSelection("TextEdit.UndefinedSymbolSelection");
Id TextEditorWidget::UnusedSymbolSelection("TextEdit.UnusedSymbolSelection");
Id TextEditorWidget::OtherSelection("TextEdit.OtherSelection");
Id TextEditorWidget::DecodingErrorSelection("TextEdit.DecodingErrorSelection");
Id TextEditorWidget::ObjCSelection("TextEdit.ObjCSelection");
Id TextEditorWidget::DebuggerExceptionSelection("TextEdit.DebuggerExceptionSelection");
Id TextEditorWidget::FakeVimSelection("TextEdit.FakeVimSelection");

TextEditorWidget::TextEditorWidget(QWidget *parent)
    : PlainTextEdit(parent)
{
    // "Needed", as the creation below triggers ChildEvents that are
    // passed to this object's event() which uses 'd'.
    d = std::make_unique<Internal::TextEditorWidgetPrivate>(this);
    d->setupToolBar();
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setLayoutDirection(Qt::LeftToRight);
    viewport()->setMouseTracking(true);
    setFrameStyle(QFrame::NoFrame);
}

TextEditorWidget::~TextEditorWidget()
{
    abortAssist();
    unregisterTextEditorWidget(this, textDocument());
}

void TextEditorWidget::setTextDocument(const QSharedPointer<TextDocument> &doc)
{
    d->setDocument(doc);
    emit textDocumentChanged();
}

void TextEditorWidgetPrivate::updateMergeConflictController()
{
    if (m_mergeConflictController)
        m_mergeConflictController->detach();
    delete m_mergeConflictController;
    m_mergeConflictController = nullptr;
    if (m_mergeConflictResolutionEnabled && m_document)
        m_mergeConflictController = new MergeConflictController(q);
}

void TextEditorWidget::setMergeConflictResolutionEnabled(bool enabled)
{
    if (d->m_mergeConflictResolutionEnabled == enabled)
        return;
    d->m_mergeConflictResolutionEnabled = enabled;
    d->updateMergeConflictController();
}

void TextEditorWidgetPrivate::setupScrollBar()
{
    if (m_displaySettings.m_scrollBarHighlights) {
        if (!m_highlightScrollBarController)
            m_highlightScrollBarController = new HighlightScrollBarController();

        m_highlightScrollBarController->setScrollArea(q);
        highlightSearchResultsInScrollBar();
        scheduleUpdateHighlightScrollBar();
    } else if (m_highlightScrollBarController) {
        delete m_highlightScrollBarController;
        m_highlightScrollBarController = nullptr;
    }

    if (q->minimapVisible()) {
        if (!m_minimapController) {
            m_minimapController = new MinimapController();
            m_minimapController->setOverrideBlockColorFunction(
                [this](const QTextBlock &block) -> std::optional<QColor> {
                    if (TextBlockUserData::ifdefedOut(block)) {
                        return m_document->fontSettings()
                            .toTextCharFormat(C_DISABLED_CODE)
                            .foreground()
                            .color();
                    }
                    return std::nullopt;
                });
        }

        m_minimapController->setScrollArea(q);
    } else if (m_minimapController) {
        delete m_minimapController;
        m_minimapController = nullptr;
    }
}

void TextEditorWidgetPrivate::setDocument(const QSharedPointer<TextDocument> &doc)
{
    QSharedPointer<TextDocument> previousDocument = m_document;
    if (previousDocument == doc)
        return;
    if (previousDocument) {
        if (SyntaxHighlighter *highlighter = previousDocument->syntaxHighlighter())
            highlighter->removeViewer(q);
        handOffDecodingErrorInfo(previousDocument.data());
    }
    for (const QMetaObject::Connection &connection : std::as_const(m_documentConnections))
        disconnect(connection);
    m_documentConnections.clear();

    clearManualDecodingErrors();
    m_ownsDecodingErrorInfo = false;
    unregisterTextEditorWidget(q, m_document.data());
    m_document = doc;
    registerTextEditorWidget(q, m_document.data());
    for (TextEditorWidget *textEditorWidget : registeredTextEditorWidgetsForDocument(
             m_document.data())) {
        TextEditorWidgetPrivate *other = textEditorWidget->d.get();
        if (other == this || other->m_decodingErrorInfo.markers.isEmpty())
            continue;
        m_decodingErrorInfo = other->m_decodingErrorInfo;
        break;
    }
    q->PlainTextEdit::setDocument(doc->document());
    m_undoCursors.clear();
    m_redoCursors.clear();
    m_cursorsBeforeEdit.clear();
    m_conditionalStartCache.clear();
    rememberDocumentState();
    q->editorLayout()->setTabStopOffset(m_visualIndentOffset);
    m_tabSettingsButton->setDocument(q->textDocument());
    previousDocument.clear();
    q->setCursorWidth(2); // Applies to the document layout

    auto documentLayout = qobject_cast<TextDocumentLayout *>(
        m_document->document()->documentLayout());
    QTC_CHECK(documentLayout);

    m_documentConnections << connect(documentLayout,
                                     &TextDocumentLayout::updateBlock,
                                     this,
                                     &TextEditorWidgetPrivate::slotUpdateBlockNotify);

    m_documentConnections << connect(documentLayout,
                                     &TextDocumentLayout::updateExtraArea,
                                     m_extraArea,
                                     QOverload<>::of(&QWidget::update));

    m_documentConnections << connect(documentLayout,
                                     &TextDocumentLayout::foldChanged,
                                     this,
                                     &TextEditorWidgetPrivate::slotFoldChanged);

    m_documentConnections << connect(q,
                                     &TextEditorWidget::requestBlockUpdate,
                                     documentLayout,
                                     &TextDocumentLayout::updateBlock);

    m_documentConnections << connect(documentLayout,
                                     &TextDocumentLayout::updateExtraArea,
                                     this,
                                     &TextEditorWidgetPrivate::scheduleUpdateHighlightScrollBar);

    m_documentConnections << connect(documentLayout,
                                     &TextDocumentLayout::parenthesesChanged,
                                     &m_parenthesesMatchingTimer,
                                     QOverload<>::of(&QTimer::start));

    // Edits, and the highlighter changing the formats, which follow its state.
    m_documentConnections << connect(documentLayout,
                                     &PlainTextDocumentLayout::documentContentsChanged,
                                     this,
                                     [this] { m_conditionalStartCache.clear(); });

    m_documentConnections << connect(documentLayout,
                                     &QAbstractTextDocumentLayout::documentSizeChanged,
                                     this,
                                     &TextEditorWidgetPrivate::scheduleUpdateHighlightScrollBar);

    q->editorLayout()->setCursorOffset([this](const QTextBlock &block, int positionInBlock) {
        const QTextLayout *layout = q->editorLayout()->blockLayout(block);
        return layout ? inlayHintWidthAfterCursorAt(block, *layout, positionInBlock) : 0.0;
    });

    m_documentConnections << connect(q->editorLayout(),
                                     &QAbstractTextDocumentLayout::documentSizeChanged,
                                     this,
                                     &TextEditorWidgetPrivate::scheduleUpdateHighlightScrollBar);

    m_documentConnections << connect(documentLayout,
                                     &QAbstractTextDocumentLayout::update,
                                     this,
                                     &TextEditorWidgetPrivate::scheduleUpdateHighlightScrollBar);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::contentsChange,
                                     this,
                                     &TextEditorWidgetPrivate::editorContentsChange);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::undoCommandAdded,
                                     this,
                                     &TextEditorWidgetPrivate::addUndoCursors);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::contentsChanged,
                                     this,
                                     &TextEditorWidgetPrivate::documentContentsChanged);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::undoAvailable,
                                     this,
                                     &TextEditorWidgetPrivate::trimUndoCursors);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::redoAvailable,
                                     this,
                                     &TextEditorWidgetPrivate::trimUndoCursors);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::modificationChanged,
                                     q,
                                     &TextEditorWidget::updateTextCodecLabel);

    m_documentConnections << connect(m_document->document(),
                                     &QTextDocument::modificationChanged,
                                     q,
                                     &TextEditorWidget::updateTextLineEndingLabel);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::aboutToReload,
                                     this,
                                     &TextEditorWidgetPrivate::documentAboutToBeReloaded);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::decodingFallbackChanged,
                                     this,
                                     &TextEditorWidgetPrivate::updateCannotDecodeInfo,
                                     Qt::QueuedConnection);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::reloadFinished,
                                     this,
                                     &TextEditorWidgetPrivate::documentReloadFinished);

    m_documentConnections << connect(
        m_document.data(),
        &TextDocument::conflictedChanged,
        this,
        &TextEditorWidgetPrivate::updateReadOnlyState);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::tabSettingsChanged,
                                     this,
                                     &TextEditorWidgetPrivate::applyTabSettings);

    m_documentConnections << connect(m_document.data(), &IDocument::filePathChanged, this, [this] {
        // Leave an explicitly set margin alone unless .editorconfig changes it.
        if (m_document->editorConfig().maxLineLength != m_appliedMaxLineLength)
            q->setConfiguredMarginSettings(m_configuredMarginSettings);
        // Save As may have switched to the encoding and line endings of the new location.
        q->updateTextCodecLabel();
        q->updateTextLineEndingLabel();
    });

    m_documentConnections << connect(m_document.data(), &IDocument::saved, this,
                                     [this](const FilePath &, IDocument::SaveOption option) {
        if (option != IDocument::SaveOption::AutoSave)
            clearDecodingErrorByteDataForDocument(m_document.data());
    });

    m_documentConnections << connect(m_document->infoBar(), &InfoBar::changed, this, [this] {
        if (m_ownsDecodingErrorInfo && !m_updatingDecodingErrorInfo
            && !m_decodingErrorInfo.markers.isEmpty()
            && !m_document->infoBar()->containsInfo(Constants::SELECT_ENCODING)) {
            m_ownsDecodingErrorInfo = false;
            clearDecodingErrorsForDocument(m_document.data());
            clearManualDecodingErrors();
        }
    });

    m_documentConnections << connect(m_document->document(), &QTextDocument::contentsChange,
                                     this, [this](int position, int charsRemoved, int) {
        if (m_decodingErrorInfo.markers.isEmpty())
            return;
        if (!m_decodingErrorInfo.cleanupActive) {
            updateDecodingErrorHighlights();
            return;
        }
        const qsizetype originalCount = m_decodingErrorInfo.markers.size();
        const int originalCurrent = m_decodingErrorInfo.currentError;
        for (qsizetype i = m_decodingErrorInfo.markers.size() - 1; i >= 0; --i) {
            const DecodingErrorMarker &marker = m_decodingErrorInfo.markers.at(i);
            const int start = marker.cursor.selectionStart();
            const int end = marker.cursor.selectionEnd();
            const bool overlapsEdit = !marker.cursor.hasSelection()
                                     || (charsRemoved
                                             ? start < position + charsRemoved && end > position
                                             : position >= start && position <= end);
            if (overlapsEdit && decodingErrorMarkerWasEdited(marker)) {
                m_decodingErrorInfo.markers.removeAt(i);
            }
        }
        if (m_decodingErrorInfo.markers.isEmpty()) {
            if (m_ownsDecodingErrorInfo)
                m_document->infoBar()->removeInfo(Constants::SELECT_ENCODING);
            clearManualDecodingErrors();
        } else {
            m_decodingErrorInfo.currentError = qBound(0, m_decodingErrorInfo.currentError,
                                            int(m_decodingErrorInfo.markers.size()) - 1);
            updateDecodingErrorHighlights();
            if (originalCount != m_decodingErrorInfo.markers.size()
                || originalCurrent != m_decodingErrorInfo.currentError)
                updateCannotDecodeInfo();
        }
    });

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::fontSettingsChanged,
                                     this,
                                     &TextEditorWidgetPrivate::applyFontSettingsDelayed);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::markRemoved,
                                     this,
                                     &TextEditorWidgetPrivate::markRemoved);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::aboutToOpen,
                                     q,
                                     &TextEditorWidget::aboutToOpen);

    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::openFinishedSuccessfully,
                                     q,
                                     &TextEditorWidget::openFinishedSuccessfully);

    // Not scheduled: a highlighter is told what this editor shows before it is handed
    // the document, so that it never checks the prose of one end to end.
    m_documentConnections << connect(m_document.data(),
                                     &TextDocument::syntaxHighlighterChanged,
                                     this,
                                     &TextEditorWidgetPrivate::updateSpellCheckRange);

    slotUpdateExtraAreaWidth();

    updateSpellCheckRange();

    updateMergeConflictController();

    // Apply current settings
    // the document might already have the same settings as we set here in which case we do not
    // get an update, so we have to trigger updates manually here
    const FontSettingsData fontSettings = globalFontSettings().data();
    if (m_document->fontSettings() == fontSettings)
        applyFontSettingsDelayed();
    else
        m_document->setFontSettings(fontSettings);

    if (!m_isCombinedEditor)
        setBackgroundColor();

    const TabSettingsData tabSettings = globalCodeStyle().tabSettings();
    if (m_document->tabSettings() == tabSettings)
        applyTabSettings();
    else
        m_document->setTabSettings(tabSettings); // also set through code style ???

    q->setTypingSettings(globalTypingSettings().data());
    q->setStorageSettings(globalStorageSettings().data());
    q->setBehaviorSettings(globalBehaviorSettings().data());
    q->setConfiguredMarginSettings(marginSettings().data());
    q->setDisplaySettings(displaySettings().data());
    q->setExtraEncodingSettings(globalExtraEncodingSettings().data());
    q->textDocument()->setCodeStyle(codeStyleForLanguage(m_tabSettingsId));
    q->updateCompletionSettings();

    m_blockCount = doc->document()->blockCount();

    // from RESEARCH

    extraAreaSelectionAnchorBlockNumber = -1;
    extraAreaToggleMarkBlockNumber = -1;
    extraAreaHighlightFoldedBlockNumber = -1;
    visibleFoldedBlockNumber = -1;
    suggestedVisibleFoldedBlockNumber = -1;

    if (m_bracketsAnimator)
        m_bracketsAnimator->finish();
    if (m_autocompleteAnimator)
        m_autocompleteAnimator->finish();

    slotUpdateExtraAreaWidth();
    updateHighlights();

    m_moveLineUndoHack = false;

    updateCannotDecodeInfo();

    q->updateTextCodecLabel();
    q->updateTextLineEndingLabel();
    setupFromDefinition(currentDefinition());
}

void TextEditorWidget::print(QPrinter *printer)
{
    const bool oldFullPage = printer->fullPage();
    printer->setFullPage(true);
    // Offer a valid page range in the dialog. Without this the printer reports
    // no range and the dialog shows an invalid "0-1" that prints only the first
    // page.
    if (const int pageCount = d->printPageCount(printer); pageCount > 0)
        printer->setFromTo(1, pageCount);
    auto dlg = new QPrintDialog(printer, this);
    dlg->setWindowTitle(Tr::tr("Print Document"));
    if (textCursor().hasSelection())
        dlg->setOption(QAbstractPrintDialog::PrintSelection);
    if (dlg->exec() == QDialog::Accepted)
        d->print(printer);
    printer->setFullPage(oldFullPage);
    delete dlg;
}

static int foldBoxWidth(const QFontMetrics &fm)
{
    const int lineSpacing = fm.lineSpacing();
    return lineSpacing + lineSpacing % 2 + 1;
}

static int foldBoxWidth()
{
    const int lineSpacing = globalFontSettings().data().lineSpacing();
    return lineSpacing + lineSpacing % 2 + 1;
}

static void printPage(int index, QPainter *painter, const QTextDocument *doc,
                      const QRectF &body, const QRectF &titleBox,
                      const QString &title)
{
    painter->save();

    painter->translate(body.left(), body.top() - (index - 1) * body.height());
    const QRectF view(0, (index - 1) * body.height(), body.width(), body.height());

    QAbstractTextDocumentLayout *layout = doc->documentLayout();
    QAbstractTextDocumentLayout::PaintContext ctx;

    painter->setFont(QFont(doc->defaultFont()));
    const QRectF box = titleBox.translated(0, view.top());
    const int dpix = painter->device()->logicalDpiX();
    const int dpiy = painter->device()->logicalDpiY();
    const int mx = int(5 * dpix / 72.0);
    const int my = int(2 * dpiy / 72.0);
    painter->fillRect(box.adjusted(-mx, -my, mx, my), QColor(210, 210, 210));
    if (!title.isEmpty())
        painter->drawText(box, Qt::AlignCenter, title);
    const QString pageString = QString::number(index);
    painter->drawText(box, Qt::AlignRight, pageString);

    painter->setClipRect(view);
    ctx.clip = view;
    // don't use the system palette text as default text color, on HP/UX
    // for example that's white, and white text on white paper doesn't
    // look that nice
    ctx.palette.setColor(QPalette::Text, Qt::black);

    layout->draw(painter, ctx);

    painter->restore();
}

static Q_LOGGING_CATEGORY(printLog, "qtc.editor.print", QtWarningMsg)

int TextEditorWidgetPrivate::printPageCount(QPrinter *printer) const
{
    const QRectF pageRect(printer->pageLayout().paintRectPixels(printer->resolution()));
    if (pageRect.isEmpty())
        return 0;

    QTextDocument *doc = q->document()->clone();
    const QScopeGuard cleanup([doc] { delete doc; });

    QTextOption opt = doc->defaultTextOption();
    opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    doc->setDefaultTextOption(opt);

    doc->documentLayout()->setPaintDevice(printer);

    const int dpiy = qRound(QGuiApplication::primaryScreen()->logicalDotsPerInchY());
    const int margin = int((2/2.54)*dpiy); // 2 cm margins
    QTextFrameFormat fmt = doc->rootFrame()->frameFormat();
    fmt.setMargin(margin);
    doc->rootFrame()->setFrameFormat(fmt);

    doc->setPageSize(QSizeF(pageRect.width(), pageRect.height()));
    return doc->pageCount();
}

// Drops everything outside the lines the selection touches. The print document is
// a plain clone at this point, so the source positions still apply.
static QTextBlock trimToSelectedLines(QTextDocument *printDocument, const QTextCursor &selection)
{
    const QTextDocument *doc = selection.document();
    const QTextBlock first = doc->findBlock(selection.selectionStart());
    QTextBlock last = doc->findBlock(selection.selectionEnd());
    if (last != first && last.position() == selection.selectionEnd())
        last = last.previous();

    QTextCursor cursor(printDocument);
    cursor.setPosition(last.position() + last.length() - 1);
    cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    cursor.setPosition(first.position());
    cursor.movePosition(QTextCursor::Start, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    return first;
}

QTextDocument *TextEditorWidgetPrivate::createPrintDocument(bool selectionOnly) const
{
    QTextDocument *doc = q->document()->clone(q->document());

    QTextOption opt = doc->defaultTextOption();
    opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    doc->setDefaultTextOption(opt);

    (void)doc->documentLayout(); // make sure that there is a layout

    QTextBlock srcBlock = q->document()->firstBlock();
    if (selectionOnly)
        srcBlock = trimToSelectedLines(doc, q->textCursor());

    QColor background = m_document->fontSettings().toTextCharFormat(C_TEXT).background().color();
    bool backgroundIsDark = background.value() < 128;

    for (QTextBlock dstBlock = doc->firstBlock();
         srcBlock.isValid() && dstBlock.isValid();
         srcBlock = srcBlock.next(), dstBlock = dstBlock.next()) {
        QList<QTextLayout::FormatRange> formatList
            = q->editorLayout()->blockLayout(srcBlock)->formats();
        // only the editor paints the hints into the room reserved for them
        formatList.removeIf(&isInlayHintFormat);
        if (backgroundIsDark) {
            // adjust syntax highlighting colors for better contrast
            for (int i = formatList.count() - 1; i >= 0; --i) {
                QTextCharFormat &format = formatList[i].format;
                if (format.background().color() == background) {
                    QBrush brush = format.foreground();
                    QColor color = brush.color();
                    int h,s,v,a;
                    color.getHsv(&h, &s, &v, &a);
                    color.setHsv(h, s, qMin(128, v), a);
                    brush.setColor(color);
                    format.setForeground(brush);
                }
                format.setBackground(Qt::white);
            }
        }

        dstBlock.layout()->setFormats(formatList);
    }

    return doc;
}

void TextEditorWidgetPrivate::print(QPrinter *printer)
{
    QString title = m_document->displayName();
    if (!title.isEmpty())
        printer->setDocName(title);


    QPainter p(printer);

    // Check that there is a valid device to print to.
    if (!p.isActive())
        return;

    QRectF pageRect(printer->pageLayout().paintRectPixels(printer->resolution()));
    if (pageRect.isEmpty())
        return;

    QTextDocument *doc = createPrintDocument(printer->printRange() == QPrinter::Selection
                                             && q->textCursor().hasSelection());
    const QScopeGuard cleanup([doc] { delete doc; });

    QAbstractTextDocumentLayout *layout = doc->documentLayout();
    layout->setPaintDevice(p.device());

    int dpiy = qRound(QGuiApplication::primaryScreen()->logicalDotsPerInchY());
    int margin = int((2/2.54)*dpiy); // 2 cm margins

    QTextFrameFormat fmt = doc->rootFrame()->frameFormat();
    fmt.setMargin(margin);
    doc->rootFrame()->setFrameFormat(fmt);

    QRectF body = QRectF(0, 0, pageRect.width(), pageRect.height());
    QFontMetrics fontMetrics(doc->defaultFont(), p.device());

    QRectF titleBox(margin,
                    body.top() + margin
                    - fontMetrics.height()
                    - 6 * dpiy / 72.0,
                    body.width() - 2*margin,
                    fontMetrics.height());
    doc->setPageSize(body.size());

    int docCopies;
    int pageCopies;
    if (printer->collateCopies() == true) {
        docCopies = 1;
        pageCopies = printer->copyCount();
    } else {
        docCopies = printer->copyCount();
        pageCopies = 1;
    }

    int fromPage = printer->fromPage();
    int toPage = printer->toPage();
    bool ascending = true;

    if (fromPage == 0 && toPage == 0) {
        fromPage = 1;
        toPage = doc->pageCount();
    }
    // paranoia check
    fromPage = qMax(1, fromPage);
    toPage = qMin(doc->pageCount(), toPage);

    if (printer->pageOrder() == QPrinter::LastPageFirst) {
        int tmp = fromPage;
        fromPage = toPage;
        toPage = tmp;
        ascending = false;
    }

    qCDebug(printLog) << "Printing " << m_document->filePath() << ":\n"
                      << "  number of copies:" << printer->copyCount() << '\n'
                      << "  from page" << fromPage << "to" << toPage << '\n'
                      << "  document page count:" << doc->pageCount() << '\n'
                      << "  page rectangle:" << pageRect << '\n'
                      << "  title box:" << titleBox << '\n';

    for (int i = 0; i < docCopies; ++i) {

        int page = fromPage;
        while (true) {
            for (int j = 0; j < pageCopies; ++j) {
                if (printer->printerState() == QPrinter::Aborted
                    || printer->printerState() == QPrinter::Error)
                    return;
                printPage(page, &p, doc, body, titleBox, title);
                if (j < pageCopies - 1)
                    printer->newPage();
            }

            if (page == toPage)
                break;

            if (ascending)
                ++page;
            else
                --page;

            printer->newPage();
        }

        if ( i < docCopies - 1)
            printer->newPage();
    }
}


int TextEditorWidgetPrivate::visualIndent(const QTextBlock &block) const
{
    if (!block.isValid())
        return 0;
    const QTextDocument *document = block.document();
    int i = 0;
    while (i < block.length()) {
        if (!document->characterAt(block.position() + i).isSpace()) {
            QTextCursor cursor(block);
            cursor.setPosition(block.position() + i);
            return q->cursorRect(cursor).x();
        }
        ++i;
    }

    return 0;
}

void TextEditorWidgetPrivate::updateAutoCompleteHighlight()
{
    const QTextCharFormat matchFormat = m_document->fontSettings().toTextCharFormat(C_AUTOCOMPLETE);
    const QTextEdit::ExtraSelection sel = {m_autoCompleteHighlightPos, matchFormat};
    q->setExtraSelections(TextEditorWidget::AutoCompleteSelection, {sel});
}

int TextEditorWidgetPrivate::visualColumnAt(const QString &text, int position) const
{
    const int offset = qMin(q->editorLayout()->tabStopOffset(text), int(text.size()));
    if (position <= offset)
        return position;
    return offset + m_document->tabSettings().columnAt(text.mid(offset), position - offset);
}

int TextEditorWidgetPrivate::positionAtVisualColumn(const QString &text, int column) const
{
    const int offset = qMin(q->editorLayout()->tabStopOffset(text), int(text.size()));
    if (column <= offset)
        return qMax(0, column);
    return offset + m_document->tabSettings().positionAtColumn(text.mid(offset), column - offset);
}

QList<QTextCursor> TextEditorWidgetPrivate::generateCursorsForBlockSelection(
    const BlockSelection &blockSelection)
{
    QList<QTextCursor> result;
    QTextBlock block = m_document->document()->findBlockByNumber(blockSelection.anchorBlockNumber);
    QTextCursor cursor(block);
    cursor.setPosition(block.position()
                       + positionAtVisualColumn(block.text(), blockSelection.anchorColumn));

    const bool forward = blockSelection.blockNumber > blockSelection.anchorBlockNumber
                         || (blockSelection.blockNumber == blockSelection.anchorBlockNumber
                             && blockSelection.column == blockSelection.anchorColumn);

    while (block.isValid()) {
        const QString &blockText = block.text();
        const int columnCount = visualColumnAt(blockText, blockText.size());
        if (blockSelection.anchorColumn <= columnCount || blockSelection.column <= columnCount) {
            const int anchor = positionAtVisualColumn(blockText, blockSelection.anchorColumn);
            const int position = positionAtVisualColumn(blockText, blockSelection.column);
            cursor.setPosition(block.position() + anchor);
            cursor.setPosition(block.position() + position, QTextCursor::KeepAnchor);
            result.append(cursor);
        }
        if (block.blockNumber() == blockSelection.blockNumber)
            break;
        block = forward ? block.next() : block.previous();
    }
    return result;
}

void TextEditorWidgetPrivate::initBlockSelection()
{
    for (const QTextCursor &cursor : m_cursors) {
        const int column = visualColumnAt(cursor.block().text(), cursor.positionInBlock());
        QTextCursor anchor = cursor;
        anchor.setPosition(anchor.anchor());
        const int anchorColumn = visualColumnAt(anchor.block().text(), anchor.positionInBlock());
        m_blockSelections.append({cursor.blockNumber(), column, anchor.blockNumber(), anchorColumn});
    }
}

void TextEditorWidgetPrivate::clearBlockSelection()
{
    m_blockSelections.clear();
}

void TextEditorWidgetPrivate::handleMoveBlockSelection(QTextCursor::MoveOperation op)
{
    if (m_blockSelections.isEmpty())
        initBlockSelection();
    QList<QTextCursor> cursors;
    for (BlockSelection &blockSelection : m_blockSelections) {
        switch (op) {
        case QTextCursor::Up:
            blockSelection.blockNumber = qMax(0, blockSelection.blockNumber - 1);
            break;
        case QTextCursor::Down:
            blockSelection.blockNumber = qMin(m_document->document()->blockCount() - 1,
                                              blockSelection.blockNumber + 1);
            break;
        case QTextCursor::NextCharacter:
            ++blockSelection.column;
            break;
        case QTextCursor::PreviousCharacter:
            blockSelection.column = qMax(0, blockSelection.column - 1);
            break;
        default:
            return;
        }
        cursors.append(generateCursorsForBlockSelection(blockSelection));
    }
    q->setMultiTextCursor(MultiTextCursor(cursors));
}

void TextEditorWidgetPrivate::insertSuggestion(std::unique_ptr<TextSuggestion> &&suggestion)
{
    clearCurrentSuggestion();

    if (m_suggestionBlocker.use_count() > 1)
        return;

    auto cursor = q->textCursor();
    cursor.setPosition(suggestion->currentPosition());
    QTextOption option = suggestion->replacementDocument()->defaultTextOption();
    option.setTabStopDistance(tabStopDistance());
    suggestion->replacementDocument()->setDefaultTextOption(option);
    auto options = suggestion->replacementDocument()->defaultTextOption();
    m_suggestionBlock = cursor.block();
    TextBlockUserData::insertSuggestion(m_suggestionBlock, std::move(suggestion));
    TextBlockUserData::updateSuggestionFormats(m_suggestionBlock, m_document->fontSettings());
    q->editorLayout()->clearBlockLayout(m_suggestionBlock);
    m_document->updateLayout();

    forceUpdateScrollbarSize();
    updateSuggestionActions();
}

void TextEditorWidgetPrivate::updateSuggestion()
{
    if (!m_suggestionBlock.isValid())
        return;
    const QTextCursor cursor = m_cursors.mainCursor();
    if (cursor.block() == m_suggestionBlock) {
        TextSuggestion *suggestion = TextBlockUserData::suggestion(m_suggestionBlock);
        if (QTC_GUARD(suggestion)) {
            const int pos = cursor.position();
            if (pos >= suggestion->currentPosition()) {
                suggestion->setCurrentPosition(pos);
                if (suggestion->filterSuggestions(q)) {
                    TextBlockUserData::updateSuggestionFormats(
                        m_suggestionBlock, m_document->fontSettings());
                    return;
                }
            }
        }
    }
    clearCurrentSuggestion();
}

void TextEditorWidgetPrivate::clearCurrentSuggestion()
{
    if (!m_suggestionBlock.isValid())
        return;
    TextBlockUserData::clearSuggestion(m_suggestionBlock);
    m_document->updateLayout();
    m_suggestionBlock = QTextBlock();

    updateSuggestionActions();
}

void TextEditorWidgetPrivate::updateSuggestionActions()
{
    const bool hasSuggestion = m_suggestionBlock.isValid();
    for (QAction *action : std::as_const(m_suggestionActions))
        action->setEnabled(hasSuggestion);
}

void TextEditorWidget::selectEncoding()
{
    TextDocument *doc = d->m_document.data();
    const CodecSelectorResult result = Core::askForCodec(doc);
    switch (result.action) {
    case Core::CodecSelectorResult::Reload: {
        QList<qsizetype> decodingErrorOffsets = doc->decodingErrorOffsets();
        QByteArray decodingErrorData = doc->decodingErrorData();
        if (decodingErrorOffsets.isEmpty()) {
            decodingErrorOffsets = d->m_decodingErrorInfo.byteOffsets;
            decodingErrorData = d->m_decodingErrorInfo.data;
        }
        if (Result<> res = doc->reload(result.encoding); !res) {
            d->clearManualDecodingErrors();
            doc->infoBar()->removeInfo(Constants::SELECT_ENCODING);
            d->updateCannotDecodeInfo();
            QMessageBox::critical(this, Tr::tr("File Error"), res.error());
            break;
        }
        updateTextCodecLabel();
        if (doc->hasDecodingError())
            break;

        d->clearManualDecodingErrors();
        d->addDecodingErrorMarkers(decodingErrorOffsets, decodingErrorData);
        if (!d->m_decodingErrorInfo.markers.isEmpty()) {
            d->m_decodingErrorInfo.currentError = 0;
            d->m_decodingErrorInfo.cleanupActive = false;
            TextEditorWidgetPrivate::replicateDecodingErrorInfo(doc, d.get());
            d->updateCannotDecodeInfo();
        }
        break;
    }
    case Core::CodecSelectorResult::Save:
        doc->setEncoding(result.encoding);
        EditorManager::saveDocument(textDocument());
        updateTextCodecLabel();
        break;
    case Core::CodecSelectorResult::Cancel:
        break;
    }
}

void TextEditorWidget::selectLineEnding(TextFileFormat::LineTerminationMode lineEnding)
{
    if (d->m_document->lineTerminationMode() != lineEnding) {
        d->m_document->setLineTerminationMode(lineEnding);
        d->q->document()->setModified(true);
        updateTextLineEndingLabel();
    }
}

void TextEditorWidget::updateTextLineEndingLabel()
{
    const TextFileFormat::LineTerminationMode lineEnding = d->m_document->lineTerminationMode();
    if (lineEnding == TextFileFormat::LFLineTerminator)
        d->m_fileLineEnding->setText(Tr::tr("LF"));
    else if (lineEnding == TextFileFormat::CRLFLineTerminator)
        d->m_fileLineEnding->setText(Tr::tr("CRLF"));
    else
        QTC_ASSERT_STRING("Unsupported line ending mode.");
}

void TextEditorWidget::updateTextCodecLabel()
{
    d->m_fileEncodingButton->setText(d->m_document->encoding().displayName());
}

QString TextEditorWidget::msgTextTooLarge(quint64 size)
{
    return Tr::tr("The text is too large to be displayed (%1 MB).").
           arg(size >> 20);
}

QString TextEditorWidget::selectedText() const
{
    return d->m_cursors.selectedText();
}

void TextEditorWidget::setVisualIndentOffset(int offset)
{
    d->m_visualIndentOffset = qMax(0, offset);
    editorLayout()->setTabStopOffset(d->m_visualIndentOffset);
}

void TextEditorWidget::updateUndoRedoActions()
{
    d->updateUndoAction();
    d->updateRedoAction();
}

void TextEditorWidgetPrivate::handOffDecodingErrorInfo(TextDocument *document)
{
    if (!m_ownsDecodingErrorInfo || !document)
        return;

    m_ownsDecodingErrorInfo = false;
    for (TextEditorWidget *widget : registeredTextEditorWidgetsForDocument(document)) {
        TextEditorWidgetPrivate *other = widget->d.get();
        if (other == this)
            continue;
        other->m_ownsDecodingErrorInfo = true;
        other->updateCannotDecodeInfo();
        return;
    }
    document->infoBar()->removeInfo(Id(Constants::SELECT_ENCODING));
}

void TextEditorWidgetPrivate::updateCannotDecodeInfo()
{
    updateReadOnlyState();
    InfoBar *infoBar = m_document->infoBar();
    Id selectEncodingId(Constants::SELECT_ENCODING);
    const Id fallbackEncodingId(Constants::FALLBACK_ENCODING);
    infoBar->removeInfo(fallbackEncodingId);
    if (m_document->decodedWithFallback() && infoBar->canInfoBeAdded(fallbackEncodingId)) {
        InfoBarEntry info(fallbackEncodingId,
            Tr::tr("Could not decode \"%1\" with \"%2\". Opened with fallback encoding \"%3\".")
                .arg(m_document->displayName(), m_document->failedPrimaryEncoding().displayName(),
                     m_document->encoding().displayName()));
        info.addCustomButton(Tr::tr("Select Encoding"),
                             [document = QPointer<TextDocument>(m_document.data())] {
            if (!document)
                return;
            for (IEditor *editor : DocumentModel::editorsForDocument(document)) {
                if (auto *textEditor = qobject_cast<BaseTextEditor *>(editor)) {
                    textEditor->editorWidget()->selectEncoding();
                    return;
                }
            }
        });
        infoBar->addInfo(info);
    }
    if (m_document->hasDecodingError() && m_decodingErrorInfo.markers.isEmpty()
        && !infoBar->containsInfo(selectEncodingId)
        && !infoBar->canInfoBeAdded(selectEncodingId)) {
        m_ownsDecodingErrorInfo = false;
        return;
    }
    if (!m_documentReloading && m_document->hasDecodingError()
        && m_decodingErrorInfo.markers.isEmpty()) {
        addDecodingErrorMarkers(m_document->decodingErrorOffsets(),
                                m_document->decodingErrorData());
    }
    if (infoBar->containsInfo(selectEncodingId) && !m_ownsDecodingErrorInfo) {
        updateDecodingErrorHighlights();
        if (TextEditorWidgetPrivate *owner = forDocument(m_document.data());
            owner && owner != this && owner->m_ownsDecodingErrorInfo) {
            owner->updateCannotDecodeInfo();
        }
        return;
    }
    const QPointer<TextDocument> document = m_document.data();
    const auto withDocumentWidget = [document, self = QPointer<TextEditorWidget>(q)](auto callback) {
        if (!document)
            return;
        auto *currentEditor = qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
        if (currentEditor && currentEditor->textDocument() == document) {
            if (TextEditorWidget *widget = TextEditorWidget::fromEditor(currentEditor))
                callback(widget->d.get());
            return;
        }
        if (TextEditorWidgetPrivate *widget = TextEditorWidgetPrivate::forDocument(document.data()))
            callback(widget);
        else if (self && self->textDocument() == document)
            callback(self->d.get());
    };
    const auto finishDecodingErrorCleanup = [selectEncodingId](TextEditorWidgetPrivate *widget) {
        TextEditorWidgetPrivate::clearDecodingErrorsForDocument(widget->m_document.data());
        widget->m_ownsDecodingErrorInfo = false;
        widget->clearManualDecodingErrors();
        widget->m_document->infoBar()->removeInfo(selectEncodingId);
    };
    const auto addNavigationButtons = [withDocumentWidget](InfoBarEntry &info) {
        info.addCustomButton(Tr::tr("Previous Error"), [withDocumentWidget] {
            withDocumentWidget([](TextEditorWidgetPrivate *widget) {
                widget->navigateDecodingError(-1);
            });
        });
        info.addCustomButton(Tr::tr("Next Error"), [withDocumentWidget] {
            withDocumentWidget([](TextEditorWidgetPrivate *widget) {
                widget->navigateDecodingError(1);
            });
        });
    };
    if (!m_decodingErrorInfo.markers.isEmpty() && !m_document->hasDecodingError()) {
        const int count = m_decodingErrorInfo.markers.size();
        InfoBarEntry info;
        if (m_decodingErrorInfo.cleanupActive) {
            const int current = m_decodingErrorInfo.currentError + 1;
            const QString infoText = m_decodingErrorInfo.markersTruncated
                ? Tr::tr("Possible decoding error %1 of at least %2").arg(current).arg(count)
                : Tr::tr("Possible decoding error %1 of %2").arg(current).arg(count);
            info = InfoBarEntry(selectEncodingId, infoText);
            info.addCustomButton(Tr::tr("Select Encoding"), [withDocumentWidget] {
                withDocumentWidget([](TextEditorWidgetPrivate *widget) {
                    widget->q->selectEncoding();
                });
            });
            addNavigationButtons(info);
            info.addCustomButton(Tr::tr("Finish Cleanup"), [withDocumentWidget,
                                                              finishDecodingErrorCleanup] {
                withDocumentWidget([finishDecodingErrorCleanup](TextEditorWidgetPrivate *widget) {
                    finishDecodingErrorCleanup(widget);
                });
            });
        } else {
            const QString infoText = m_decodingErrorInfo.markersTruncated
                ? Tr::tr("The file was loaded with %1. Found at least %n possible decoding errors. You can keep this encoding or clean them up.",
                         nullptr, count).arg(m_document->encoding().displayName())
                : Tr::tr("The file was loaded with %1. Found %n possible decoding errors. You can keep this encoding or clean them up.",
                         nullptr, count).arg(m_document->encoding().displayName());
            info = InfoBarEntry(selectEncodingId, infoText);
            info.addCustomButton(Tr::tr("Keep Encoding"), [withDocumentWidget,
                                                              finishDecodingErrorCleanup] {
                withDocumentWidget([finishDecodingErrorCleanup](TextEditorWidgetPrivate *widget) {
                    finishDecodingErrorCleanup(widget);
                });
            });
            info.addCustomButton(Tr::tr("Select Encoding"), [withDocumentWidget] {
                withDocumentWidget([](TextEditorWidgetPrivate *widget) {
                    widget->q->selectEncoding();
                });
            });
            info.addCustomButton(Tr::tr("Save as UTF-8"), [withDocumentWidget,
                                                            finishDecodingErrorCleanup] {
                withDocumentWidget([finishDecodingErrorCleanup](TextEditorWidgetPrivate *widget) {
                    const TextEncoding previousEncoding = widget->m_document->encoding();
                    const bool wasModified = widget->m_document->document()->isModified();
                    widget->m_document->setEncoding(TextEncoding(TextEncoding::Utf8));
                    widget->m_document->document()->setModified(true);
                    if (EditorManager::saveDocument(widget->m_document.data())) {
                        widget->q->updateTextCodecLabel();
                        finishDecodingErrorCleanup(widget);
                    } else {
                        widget->m_document->setEncoding(previousEncoding);
                        widget->m_document->document()->setModified(wasModified);
                        widget->q->updateTextCodecLabel();
                    }
                });
            });
            info.addCustomButton(Tr::tr("Clean Up"), [withDocumentWidget,
                                                       finishDecodingErrorCleanup] {
                withDocumentWidget([finishDecodingErrorCleanup](TextEditorWidgetPrivate *widget) {
                for (qsizetype i = widget->m_decodingErrorInfo.markers.size() - 1; i >= 0; --i) {
                    const DecodingErrorMarker &marker = widget->m_decodingErrorInfo.markers.at(i);
                    if (TextEditorWidgetPrivate::decodingErrorMarkerWasEdited(marker)) {
                        widget->m_decodingErrorInfo.markers.removeAt(i);
                    }
                }
                if (widget->m_decodingErrorInfo.markers.isEmpty()) {
                    finishDecodingErrorCleanup(widget);
                    return;
                }
                widget->m_decodingErrorInfo.cleanupActive = true;
                TextEditorWidgetPrivate::replicateDecodingErrorInfo(
                    widget->m_document.data(), widget);
                widget->updateCannotDecodeInfo();
                widget->navigateDecodingError(0);
                });
            });
        }
        m_updatingDecodingErrorInfo = true;
        m_document->infoBar()->removeInfo(selectEncodingId);
        m_document->infoBar()->addInfo(info);
        m_updatingDecodingErrorInfo = false;
        m_ownsDecodingErrorInfo = true;
        updateDecodingErrorHighlights();
        return;
    }
    if (m_document->hasDecodingError()) {
        m_updatingDecodingErrorInfo = true;
        infoBar->removeInfo(selectEncodingId);
        m_updatingDecodingErrorInfo = false;
        QString errorDetails;
        const qsizetype errorOffset = m_document->decodingErrorOffset();
        if (errorOffset >= 0) {
            errorDetails += Tr::tr("First invalid byte at offset %1.").arg(errorOffset);
        }

        const qsizetype errorPosition = m_document->decodingErrorPosition();
        int errorLine = 0;
        int errorColumn = 0;
        if (errorPosition >= 0) {
            q->convertPosition(int(errorPosition), &errorLine, &errorColumn);
            if (errorLine > 0) {
                if (!errorDetails.isEmpty())
                    errorDetails += QLatin1Char(' ');
                errorDetails += Tr::tr("The decoded position is line %1, column %2.")
                                    .arg(errorLine)
                                    .arg(errorColumn + 1);
            }
        }

        QString infoText
            = Tr::tr("<b>Error:</b> Could not decode \"%1\" with \"%2\"-encoding. Editing not possible.")
                  .arg(m_document->displayName(), m_document->encoding().displayName());
        if (!m_decodingErrorInfo.markers.isEmpty()) {
            infoText += m_decodingErrorInfo.markersTruncated
                            ? Tr::tr("<br>Found at least %n possible decoding errors.",
                                     nullptr, m_decodingErrorInfo.markers.size())
                            : Tr::tr("<br>Found %n possible decoding errors.",
                                     nullptr, m_decodingErrorInfo.markers.size());
        }
        if (!errorDetails.isEmpty())
            infoText += QLatin1String("<br>") + errorDetails;
        InfoBarEntry info(selectEncodingId, infoText);
        info.addCustomButton(Tr::tr("Select Encoding"), [withDocumentWidget] {
            withDocumentWidget([](TextEditorWidgetPrivate *widget) {
                widget->q->selectEncoding();
            });
        });
        if (!m_decodingErrorInfo.markers.isEmpty())
            addNavigationButtons(info);
        m_updatingDecodingErrorInfo = true;
        infoBar->addInfo(info);
        m_updatingDecodingErrorInfo = false;
        m_ownsDecodingErrorInfo = true;
        updateDecodingErrorHighlights();
    } else {
        infoBar->removeInfo(selectEncodingId);
        m_ownsDecodingErrorInfo = false;
    }
}

void TextEditorWidgetPrivate::addDecodingErrorMarkers(const QList<qsizetype> &byteOffsets,
                                                       const QByteArray &data)
{
    if (!byteOffsets.isEmpty()) {
        m_decodingErrorInfo.byteOffsets = byteOffsets;
        m_decodingErrorInfo.data = data;
    }
    m_decodingErrorInfo.markersTruncated = false;

    if (m_document->hasDecodingError() && byteOffsets.isEmpty()) {
        QTextDocument *document = m_document->document();
        for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
            const QString text = block.text();
            int from = 0;
            while (true) {
                const int position = text.indexOf(QChar::ReplacementCharacter, from);
                if (position < 0)
                    break;
                if (m_decodingErrorInfo.markers.size() == maximumDecodingErrorMarkers) {
                    m_decodingErrorInfo.markersTruncated = true;
                    break;
                }
                QTextCursor cursor(document);
                cursor.setPosition(block.position() + position);
                cursor.setPosition(block.position() + position + 1, QTextCursor::KeepAnchor);
                cursor.setKeepPositionOnInsert(true);
                m_decodingErrorInfo.markers.append({cursor, cursor.selectedText()});
                from = position + 1;
            }
            if (m_decodingErrorInfo.markersTruncated)
                break;
        }
        if (!m_decodingErrorInfo.markers.isEmpty()) {
            m_decodingErrorInfo.markersTruncated = m_decodingErrorInfo.markersTruncated
                                              || m_decodingErrorInfo.byteOffsets.size()
                                                     > maximumDecodingErrorMarkers;
            return;
        }
    }

    if (byteOffsets.isEmpty())
        return;
    if (data.isEmpty())
        return;

    const QList<qsizetype> offsets = byteOffsets.sliced(
        0, qMin(byteOffsets.size(), maximumDecodingErrorMarkers));
    TextFileFormat detectedFormat;
    detectedFormat.detectFromData(data);
    const QList<qsizetype> positions = TextFileFormat::decodedPositionsForByteOffsets(
        data, m_document->encoding(), offsets, detectedFormat.lineTerminationMode);
    QSet<int> addedPositions;
    const int documentEnd = m_document->document()->characterCount() - 1;
    for (qsizetype position : positions) {
        const int start = qBound(0, int(position), documentEnd);
        if (addedPositions.contains(start))
            continue;
        const int end = start < documentEnd
                            && m_document->document()->characterAt(start).isHighSurrogate()
                        ? start + 2 : start + 1;
        QTextCursor cursor(m_document->document());
        cursor.setPosition(start);
        cursor.setPosition(qMin(end, documentEnd), QTextCursor::KeepAnchor);
        cursor.setKeepPositionOnInsert(true);
        if (cursor.hasSelection()) {
            if (m_document->hasDecodingError()
                && m_document->document()->characterAt(start) != QChar::ReplacementCharacter)
                continue;
            addedPositions.insert(start);
            m_decodingErrorInfo.markers.append({cursor, cursor.selectedText()});
        }
    }
    m_decodingErrorInfo.markersTruncated = byteOffsets.size() > maximumDecodingErrorMarkers;
}

void TextEditorWidgetPrivate::updateDecodingErrorHighlights()
{
    QList<QTextEdit::ExtraSelection> selections;
    QList<SearchResult> results;
    for (const DecodingErrorMarker &marker : std::as_const(m_decodingErrorInfo.markers)) {
        if (!marker.cursor.hasSelection())
            continue;
        if (!selections.isEmpty()
            && selections.last().cursor.selectionEnd() == marker.cursor.selectionStart()) {
            selections.last().cursor.setPosition(marker.cursor.selectionEnd(),
                                                 QTextCursor::KeepAnchor);
        } else {
            QTextEdit::ExtraSelection selection;
            selection.cursor = marker.cursor;
            selection.format.setForeground(creatorColor(Theme::TextColorError));
            selection.format.setUnderlineStyle(QTextCharFormat::SingleUnderline);
            selection.format.setUnderlineColor(creatorColor(Theme::TextColorError));
            selections.append(selection);
        }
        results.append({marker.cursor.selectionStart(),
                        marker.cursor.selectionEnd() - marker.cursor.selectionStart()});
    }
    q->setExtraSelections(TextEditorWidget::DecodingErrorSelection, selections);
    m_decodingErrorResults = results;
    scheduleUpdateHighlightScrollBar();
}

void TextEditorWidgetPrivate::clearManualDecodingErrors()
{
    m_decodingErrorInfo.markers.clear();
    m_decodingErrorInfo.byteOffsets.clear();
    m_decodingErrorInfo.data.clear();
    m_decodingErrorResults.clear();
    m_decodingErrorInfo.currentError = -1;
    m_decodingErrorInfo.cleanupActive = false;
    m_decodingErrorInfo.markersTruncated = false;
    q->setExtraSelections(TextEditorWidget::DecodingErrorSelection, {});
    if (m_highlightScrollBarController)
        m_highlightScrollBarController->removeHighlights(decodingErrorScrollBarHighlight);
}

void TextEditorWidgetPrivate::navigateDecodingError(int direction)
{
    if (m_decodingErrorInfo.markers.isEmpty())
        return;
    if (m_decodingErrorInfo.currentError < 0) {
        m_decodingErrorInfo.currentError = direction < 0 ? int(m_decodingErrorInfo.markers.size()) - 1 : 0;
    } else if (direction) {
        m_decodingErrorInfo.currentError = (m_decodingErrorInfo.currentError + direction
                                  + m_decodingErrorInfo.markers.size())
                                 % m_decodingErrorInfo.markers.size();
    }
    QTextCursor cursor = m_decodingErrorInfo.markers.at(m_decodingErrorInfo.currentError).cursor;
    cursor.setKeepPositionOnInsert(false);
    replicateDecodingErrorInfo(m_document.data(), this);
    q->setTextCursor(cursor);
    q->setFocus();
    q->ensureCursorVisible();
    updateCannotDecodeInfo();
}

// Skip over shebang to license header (Python, Perl, sh)
// '#!/bin/sh'
// ''
// '###############'

static QTextBlock skipShebang(const QTextBlock &block)
{
    if (!block.isValid() || !block.text().startsWith("#!"))
        return block;
    const QTextBlock nextBlock1 = block.next();
    if (!nextBlock1.isValid() || !nextBlock1.text().isEmpty())
        return block;
    const QTextBlock nextBlock2 = nextBlock1.next();
    return nextBlock2.isValid() && nextBlock2.text().startsWith('#') ? nextBlock2 : block;
}

/*
  Collapses the first comment in a file, if there is only whitespace/shebang line
  above
  */
void TextEditorWidgetPrivate::foldLicenseHeader()
{
    QTextDocument *doc = q->document();
    auto documentLayout = qobject_cast<TextDocumentLayout*>(doc->documentLayout());
    QTC_ASSERT(documentLayout, return);
    QTextBlock block = skipShebang(doc->firstBlock());
    while (block.isValid() && block.isVisible()) {
        QString text = block.text();
        if (TextBlockUserData::canFold(block) && block.next().isVisible()) {
            const QString trimmedText = text.trimmed();
            QStringList commentMarker;
            QStringList docMarker;
            HighlighterHelper::Definition def;
            if (auto highlighter = qobject_cast<Highlighter *>(q->textDocument()->syntaxHighlighter()))
                def = highlighter->definition();

            if (def.isValid()) {
                for (const QString &marker :
                     {def.singleLineCommentMarker(), def.multiLineCommentMarker().first}) {
                    if (!marker.isEmpty())
                        commentMarker << marker;
                }
            } else {
                commentMarker = QStringList({"/*", "#"});
                docMarker = QStringList({"/*!", "/**"});
            }

            if (Utils::anyOf(commentMarker, [&](const QString &marker) {
                    return trimmedText.startsWith(marker);
                })) {
                if (Utils::anyOf(docMarker, [&](const QString &marker) {
                        return trimmedText.startsWith(marker)
                               && (trimmedText.size() == marker.size()
                                   || trimmedText.at(marker.size()).isSpace());
                    })) {
                    break;
                }
                TextBlockUserData::doFoldOrUnfold(block, false);
                moveCursorVisible();
                documentLayout->requestUpdate();
                documentLayout->emitDocumentSizeChanged();
                break;
            }
        }
        if (TabSettingsData::firstNonSpace(text) < text.size())
            break;
        block = block.next();
    }
}

TextDocument *TextEditorWidget::textDocument() const
{
    return d->m_document.data();
}

void TextEditorWidget::aboutToOpen(const Utils::FilePath &filePath, const Utils::FilePath &realFilePath)
{
    Q_UNUSED(filePath)
    Q_UNUSED(realFilePath)
}

void TextEditorWidget::openFinishedSuccessfully()
{
    d->moveCursor(QTextCursor::Start);
    d->updateCannotDecodeInfo();
    updateTextCodecLabel();
    MarginSettingsData marginSettings = d->m_marginSettings;
    textDocument()->editorConfig().applyTo(marginSettings);
    d->m_appliedMaxLineLength = textDocument()->editorConfig().maxLineLength;
    setMarginSettings(marginSettings);
}

TextDocumentPtr TextEditorWidget::textDocumentPtr() const
{
    return d->m_document;
}

TextEditorWidget *TextEditorWidget::currentTextEditorWidget()
{
    return fromEditor(EditorManager::currentEditor());
}

TextEditorWidget *TextEditorWidget::fromEditor(const IEditor *editor)
{
    if (editor)
        return Aggregation::query<TextEditorWidget>(editor->widget());
    return nullptr;
}

QList<TextEditorWidget *> TextEditorWidget::textEditorWidgetsForDocument(TextDocument *document)
{
    QList<TextEditorWidget *> result;
    for (IEditor *editor : DocumentModel::editorsForDocument(document)) {
        if (TextEditorWidget *widget = fromEditor(editor))
            result << widget;
    }
    return result;
}

void TextEditorWidgetPrivate::editorContentsChange(int position, int charsRemoved, int charsAdded)
{
    updateSuggestion();

    if (m_bracketsAnimator)
        m_bracketsAnimator->finish();

    m_contentsChanged = true;
    // The word being written is not marked as misspelled while it is half-written. An edit
    // that does not reach the cursor, made elsewhere or in another split, writes no word
    // at it.
    const int cursorPosition = q->textCursor().position();
    m_contentsChangedAtCursor = cursorPosition >= position
                                && cursorPosition <= position + charsAdded;
    if (m_contentsChangedAtCursor) {
        if (SyntaxHighlighter *highlighter = q->textDocument()->syntaxHighlighter())
            highlighter->setSpellCheckSuppressionCursorPosition(cursorPosition);
    }
    QTextDocument *doc = q->document();
    auto documentLayout = static_cast<TextDocumentLayout*>(doc->documentLayout());
    const QTextBlock posBlock = doc->findBlock(position);

    // Keep the line numbers and the block information for the text marks updated
    if (charsRemoved != 0) {
        documentLayout->updateMarksLineNumber();
        documentLayout->updateMarksBlock(posBlock);
    } else {
        const QTextBlock nextBlock = doc->findBlock(position + charsAdded);
        if (posBlock != nextBlock) {
            documentLayout->updateMarksLineNumber();
            documentLayout->updateMarksBlock(posBlock);
            documentLayout->updateMarksBlock(nextBlock);
        } else {
            documentLayout->updateMarksBlock(posBlock);
        }
    }

    if (m_snippetOverlay.isVisible()) {
        // A change outside the snippet ends snippet mode only if the user made it there.
        QTextCursor cursor = q->textCursor();
        if (!m_snippetOverlay.followChangeOutsideSelections(position, charsRemoved, charsAdded))
            cursor.setPosition(position);
        snippetCheckCursor(cursor);
    }

    if ((charsAdded != 0 && q->document()->characterAt(position + charsAdded - 1).isPrint()) || charsRemoved != 0)
        m_codeAssistant.notifyChange();

    int newBlockCount = doc->blockCount();
    if (!q->hasFocus() && newBlockCount != m_blockCount) {
        // lines were inserted or removed from outside, keep viewport on same part of text
        if (q->firstVisibleBlock().blockNumber() > posBlock.blockNumber())
            q->verticalScrollBar()->setValue(q->verticalScrollBar()->value() + newBlockCount - m_blockCount);
    }
    m_blockCount = newBlockCount;
    m_scrollBarUpdateTimer.start(500);
    m_visualIndentCache.clear();
    // A scope label depends on the start of its scope, which may be on another line.
    if (m_displaySettings.m_displayScopeEnds) {
        if (m_displaySettings.m_scopeEndDisplay == ScopeEndDisplay::Annotation)
            q->viewport()->update();
        else if (m_displaySettings.m_scopeEndDisplay == ScopeEndDisplay::OnHover)
            updateBlockRow(m_hoveredBlockNumber);
    }
}

void TextEditorWidgetPrivate::slotSelectionChanged()
{
    if (!q->textCursor().hasSelection() && !m_selectBlockAnchor.isNull())
        m_selectBlockAnchor = QTextCursor();
    // Clear any link which might be showing when the selection changes
    clearLink();
    setClipboardSelection();
}

void TextEditorWidget::gotoBlockStart()
{
    if (multiTextCursor().hasMultipleCursors())
        return;

    QTextCursor cursor = textCursor();
    if (TextBlockUserData::findPreviousOpenParenthesis(&cursor, false)) {
        setTextCursor(cursor);
        d->_q_matchParentheses();
    }
}

void TextEditorWidget::gotoBlockEnd()
{
    if (multiTextCursor().hasMultipleCursors())
        return;

    QTextCursor cursor = textCursor();
    if (TextBlockUserData::findNextClosingParenthesis(&cursor, false)) {
        setTextCursor(cursor);
        d->_q_matchParentheses();
    }
}

void TextEditorWidget::gotoBlockStartWithSelection()
{
    if (multiTextCursor().hasMultipleCursors())
        return;

    QTextCursor cursor = textCursor();
    if (TextBlockUserData::findPreviousOpenParenthesis(&cursor, true)) {
        setTextCursor(cursor);
        d->_q_matchParentheses();
    }
}

void TextEditorWidget::gotoBlockEndWithSelection()
{
    if (multiTextCursor().hasMultipleCursors())
        return;

    QTextCursor cursor = textCursor();
    if (TextBlockUserData::findNextClosingParenthesis(&cursor, true)) {
        setTextCursor(cursor);
        d->_q_matchParentheses();
    }
}

void TextEditorWidget::gotoDocumentStart()
{
    d->moveCursor(QTextCursor::Start);
}

void TextEditorWidget::gotoDocumentEnd()
{
    d->moveCursor(QTextCursor::End);
}

void TextEditorWidget::gotoLineStart()
{
    d->handleHomeKey(false, true);
}

void TextEditorWidget::gotoLineStartWithSelection()
{
    d->handleHomeKey(true, true);
}

void TextEditorWidget::gotoLineEnd()
{
    d->moveCursor(QTextCursor::EndOfLine);
}

void TextEditorWidget::gotoLineEndWithSelection()
{
    d->moveCursor(QTextCursor::EndOfLine, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoNextLine()
{
    d->moveCursor(QTextCursor::Down);
}

void TextEditorWidget::gotoNextLineWithSelection()
{
    d->moveCursor(QTextCursor::Down, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoPreviousLine()
{
    d->moveCursor(QTextCursor::Up);
}

void TextEditorWidget::gotoPreviousLineWithSelection()
{
    d->moveCursor(QTextCursor::Up, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoPreviousCharacter()
{
    d->moveCursor(QTextCursor::PreviousCharacter);
}

void TextEditorWidget::gotoPreviousCharacterWithSelection()
{
    d->moveCursor(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoNextCharacter()
{
    d->moveCursor(QTextCursor::NextCharacter);
}

void TextEditorWidget::gotoNextCharacterWithSelection()
{
    d->moveCursor(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoPreviousWord()
{
    d->moveCursor(QTextCursor::PreviousWord);
}

void TextEditorWidget::gotoPreviousWordWithSelection()
{
    d->moveCursor(QTextCursor::PreviousWord, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoNextWord()
{
    d->moveCursor(QTextCursor::NextWord);
}

void TextEditorWidget::gotoNextWordWithSelection()
{
    d->moveCursor(QTextCursor::NextWord, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoPreviousWordCamelCase()
{
    MultiTextCursor cursor = multiTextCursor();
    CamelCaseCursor::left(&cursor, QTextCursor::MoveAnchor);
    setMultiTextCursor(cursor);
}

void TextEditorWidget::gotoPreviousWordCamelCaseWithSelection()
{
    MultiTextCursor cursor = multiTextCursor();
    CamelCaseCursor::left(&cursor, QTextCursor::KeepAnchor);
    setMultiTextCursor(cursor);
}

void TextEditorWidget::gotoNextWordCamelCase()
{
    MultiTextCursor cursor = multiTextCursor();
    CamelCaseCursor::right(&cursor, QTextCursor::MoveAnchor);
    setMultiTextCursor(cursor);
}

void TextEditorWidget::gotoNextWordCamelCaseWithSelection()
{
    MultiTextCursor cursor = multiTextCursor();
    CamelCaseCursor::right(&cursor, QTextCursor::KeepAnchor);
    setMultiTextCursor(cursor);
}

// Blocks hidden by a fold belong to the paragraph of their fold header, so
// the motions never stop on or inside a collapsed fold.
static bool isBlankBlock(const QTextBlock &block)
{
    return block.isVisible() && block.text().trimmed().isEmpty();
}

static QTextBlock firstBlockOfParagraph(QTextBlock block)
{
    while (block.previous().isValid() && !isBlankBlock(block.previous()))
        block = block.previous();
    return block;
}

// Moves the cursor to the start of the next or previous paragraph, skipping the
// blank lines in between. Moving backwards from within a paragraph goes to its
// own start first. Clamps to the document boundary when there is no further
// paragraph.
static void moveCursorToParagraph(QTextCursor &cursor, QTextCursor::MoveOperation direction,
                                  QTextCursor::MoveMode mode)
{
    const bool next = direction == QTextCursor::NextBlock;
    QTextBlock block = cursor.block();
    if (next) {
        while (block.isValid() && !isBlankBlock(block))
            block = block.next();
        while (block.isValid() && isBlankBlock(block))
            block = block.next();
    } else {
        if (cursor.position() == block.position())
            block = block.previous();
        while (block.isValid() && isBlankBlock(block))
            block = block.previous();
        if (block.isValid())
            block = firstBlockOfParagraph(block);
    }
    const int position = block.isValid() ? block.position()
                                         : (next ? cursor.document()->characterCount() - 1 : 0);
    cursor.setPosition(position, mode);
}

static void moveToParagraph(TextEditorWidget *widget, QTextCursor::MoveOperation direction,
                            QTextCursor::MoveMode mode)
{
    MultiTextCursor multi = widget->multiTextCursor();
    QList<QTextCursor> cursors = multi.cursors();
    for (QTextCursor &cursor : cursors)
        moveCursorToParagraph(cursor, direction, mode);
    multi.setCursors(cursors);
    widget->setMultiTextCursor(multi);
}

void TextEditorWidget::gotoPreviousParagraph()
{
    moveToParagraph(this, QTextCursor::PreviousBlock, QTextCursor::MoveAnchor);
}

void TextEditorWidget::gotoPreviousParagraphWithSelection()
{
    moveToParagraph(this, QTextCursor::PreviousBlock, QTextCursor::KeepAnchor);
}

void TextEditorWidget::gotoNextParagraph()
{
    moveToParagraph(this, QTextCursor::NextBlock, QTextCursor::MoveAnchor);
}

void TextEditorWidget::gotoNextParagraphWithSelection()
{
    moveToParagraph(this, QTextCursor::NextBlock, QTextCursor::KeepAnchor);
}

bool TextEditorWidget::selectBlockUp()
{
    if (multiTextCursor().hasMultipleCursors())
        return false;

    QTextCursor cursor = textCursor();
    if (!cursor.hasSelection())
        d->m_selectBlockAnchor = cursor;
    else
        cursor.setPosition(cursor.selectionStart());

    if (!TextBlockUserData::findPreviousOpenParenthesis(&cursor, false))
        return false;
    if (!TextBlockUserData::findNextClosingParenthesis(&cursor, true))
        return false;

    setTextCursor(Text::flippedCursor(cursor));
    d->_q_matchParentheses();
    return true;
}

bool TextEditorWidget::selectBlockDown()
{
    if (multiTextCursor().hasMultipleCursors())
        return false;

    QTextCursor tc = textCursor();
    QTextCursor cursor = d->m_selectBlockAnchor;

    if (!tc.hasSelection() || cursor.isNull())
        return false;
    tc.setPosition(tc.selectionStart());

    forever {
        QTextCursor ahead = cursor;
        if (!TextBlockUserData::findPreviousOpenParenthesis(&ahead, false))
            break;
        if (ahead.position() <= tc.position())
            break;
        cursor = ahead;
    }
    if ( cursor != d->m_selectBlockAnchor)
        TextBlockUserData::findNextClosingParenthesis(&cursor, true);

    setTextCursor(Text::flippedCursor(cursor));
    d->_q_matchParentheses();
    return true;
}

void TextEditorWidget::selectWordUnderCursor()
{
    MultiTextCursor cursor = multiTextCursor();
    for (QTextCursor &c : cursor) {
        if (!c.hasSelection())
            c.select(QTextCursor::WordUnderCursor);
    }
    setMultiTextCursor(cursor);
}

void TextEditorWidget::clearSelection()
{
    MultiTextCursor cursor = multiTextCursor();
    cursor.clearSelection();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::showContextMenu()
{
    QTextCursor tc = textCursor();
    const QPoint cursorPos = mapToGlobal(cursorRect(tc).bottomRight() + QPoint(1,1));
    qGuiApp->postEvent(
        this, new QContextMenuEvent(QContextMenuEvent::Keyboard, cursorPos, QCursor::pos()));
}

void TextEditorWidget::copyLineUp()
{
    d->copyLineUpDown(true);
}

void TextEditorWidget::copyLineDown()
{
    d->copyLineUpDown(false);
}

// @todo: Potential reuse of some code around the following functions...
void TextEditorWidgetPrivate::copyLineUpDown(bool up)
{
    if (q->multiTextCursor().hasMultipleCursors())
        return;
    QTextCursor cursor = q->textCursor();
    QTextCursor move = cursor;
    move.beginEditBlock();

    bool hasSelection = cursor.hasSelection();

    if (hasSelection) {
        move.setPosition(cursor.selectionStart());
        move.movePosition(QTextCursor::StartOfBlock);
        move.setPosition(cursor.selectionEnd(), QTextCursor::KeepAnchor);
        move.movePosition(move.atBlockStart() ? QTextCursor::Left: QTextCursor::EndOfBlock,
                          QTextCursor::KeepAnchor);
    } else {
        move.movePosition(QTextCursor::StartOfBlock);
        move.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    }

    QString text = move.selectedText();

    if (up) {
        move.setPosition(cursor.selectionStart());
        move.movePosition(QTextCursor::StartOfBlock);
        move.insertBlock();
        move.movePosition(QTextCursor::Left);
    } else {
        move.movePosition(QTextCursor::EndOfBlock);
        if (move.atBlockStart()) {
            move.movePosition(QTextCursor::NextBlock);
            move.insertBlock();
            move.movePosition(QTextCursor::Left);
        } else {
            move.insertBlock();
        }
    }

    int start = move.position();
    move.clearSelection();
    move.insertText(text);
    int end = move.position();

    move.setPosition(start);
    move.setPosition(end, QTextCursor::KeepAnchor);

    m_document->autoIndent(move);
    move.endEditBlock();

    q->setTextCursor(move);
}

void TextEditorWidget::joinLines()
{
    MultiTextCursor cursor = multiTextCursor();
    cursor.beginEditBlock();
    for (QTextCursor &c : cursor) {
        QTextCursor start = c;
        QTextCursor end = c;

        start.setPosition(c.selectionStart());
        end.setPosition(c.selectionEnd() - 1);

        int lineCount = qMax(1, end.blockNumber() - start.blockNumber());

        c.setPosition(c.selectionStart());
        while (lineCount--) {
            c.movePosition(QTextCursor::NextBlock);
            c.movePosition(QTextCursor::StartOfBlock);
            c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            QString cutLine = c.selectedText();

            // Collapse leading whitespaces to one or insert whitespace
            static const QRegularExpression regexp("^\\s*");
            cutLine.replace(regexp, QLatin1String(" "));
            c.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor);
            c.removeSelectedText();

            c.movePosition(QTextCursor::PreviousBlock);
            c.movePosition(QTextCursor::EndOfBlock);

            c.insertText(cutLine);
        }
    }
    cursor.endEditBlock();
    cursor.mergeCursors();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::insertLineAbove()
{
    MultiTextCursor cursor = multiTextCursor();
    cursor.beginEditBlock();
    for (QTextCursor &c : cursor) {
        // If the cursor is at the beginning of the document,
        // it should still insert a line above the current line.
        c.movePosition(QTextCursor::StartOfBlock, QTextCursor::MoveAnchor);
        c.insertBlock();
        c.movePosition(QTextCursor::PreviousBlock, QTextCursor::MoveAnchor);
        d->m_document->autoIndent(c);
    }
    cursor.endEditBlock();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::insertLineBelow()
{
    MultiTextCursor cursor = multiTextCursor();
    cursor.beginEditBlock();
    for (QTextCursor &c : cursor) {
        c.movePosition(QTextCursor::EndOfBlock, QTextCursor::MoveAnchor);
        c.insertBlock();
        d->m_document->autoIndent(c);
    }
    cursor.endEditBlock();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::moveLineUp()
{
    d->moveLineUpDown(true);
}

void TextEditorWidget::moveLineDown()
{
    d->moveLineUpDown(false);
}

void TextEditorWidget::uppercaseSelection()
{
    d->transformSelection([](const QString &str) { return str.toUpper(); });
}

void TextEditorWidget::lowercaseSelection()
{
    d->transformSelection([](const QString &str) { return str.toLower(); });
}

void TextEditorWidget::sortLines()
{
    if (d->m_cursors.hasMultipleCursors())
        return;

    QTextCursor cursor = textCursor();
    if (!cursor.hasSelection()) {
        // try to get a sensible scope for the sort
        const QTextBlock currentBlock = cursor.block();
        QString text = currentBlock.text();
        if (text.simplified().isEmpty())
            return;
        const TabSettingsData ts = textDocument()->tabSettings();
        const int currentIndent = ts.columnAt(text, TabSettingsData::firstNonSpace(text));

        int anchor = currentBlock.position();
        for (auto block = currentBlock.previous(); block.isValid(); block = block.previous()) {
            text = block.text();
            if (text.simplified().isEmpty()
                || ts.columnAt(text, TabSettingsData::firstNonSpace(text)) != currentIndent) {
                break;
            }
            anchor = block.position();
        }

        int pos = currentBlock.position();
        for (auto block = currentBlock.next(); block.isValid(); block = block.next()) {
            text = block.text();
            if (text.simplified().isEmpty()
                || ts.columnAt(text, TabSettingsData::firstNonSpace(text)) != currentIndent) {
                break;
            }
            pos = block.position();
        }
        if (anchor == pos)
            return;

        cursor.setPosition(anchor);
        cursor.setPosition(pos, QTextCursor::KeepAnchor);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    }

    const bool downwardDirection = cursor.anchor() < cursor.position();
    int startPosition = cursor.selectionStart();
    int endPosition = cursor.selectionEnd();

    cursor.setPosition(startPosition);
    cursor.movePosition(QTextCursor::StartOfBlock);
    startPosition = cursor.position();

    cursor.setPosition(endPosition, QTextCursor::KeepAnchor);
    if (cursor.positionInBlock() == 0)
        cursor.movePosition(QTextCursor::PreviousBlock, QTextCursor::KeepAnchor);
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    endPosition = qMax(cursor.position(), endPosition);

    const QString text = cursor.selectedText();
    QStringList lines = text.split(QChar::ParagraphSeparator);
    lines.sort();
    cursor.insertText(lines.join(QChar::ParagraphSeparator));

    // (re)select the changed lines
    // Note: this assumes the transformation did not change the length
    cursor.setPosition(downwardDirection ? startPosition : endPosition);
    cursor.setPosition(downwardDirection ? endPosition : startPosition, QTextCursor::KeepAnchor);
    setTextCursor(cursor);
}

void TextEditorWidget::indent()
{
    setMultiTextCursor(textDocument()->indent(multiTextCursor()));
}

void TextEditorWidget::unindent()
{
    setMultiTextCursor(textDocument()->unindent(multiTextCursor()));
}

TextEditorWidgetPrivate::UndoMultiCursor TextEditorWidgetPrivate::currentCursors() const
{
    UndoMultiCursor cursors;
    for (const QTextCursor &cursor : m_cursors.cursors())
        cursors.append({cursor.position(), cursor.anchor()});
    return cursors;
}

void TextEditorWidgetPrivate::rememberCursorsBeforeEdit()
{
    // Beginning an edit block changes the revision, cursors set during the edit do not count.
    if (q->document()->revision() == m_revisionAfterEdit)
        m_cursorsBeforeEdit = currentCursors();
}

/*
    The cursors are keyed by QTextDocument::availableUndoSteps() after the undo command was
    added. That number grows monotonically within one undo history and does not depend on which
    view or code path does the undo and redo. Joining a previous edit block adds another entry
    for the same undo step, the one with the lowest key holds the cursors from before the step.
*/
void TextEditorWidgetPrivate::addUndoCursors()
{
    // An edit made in another view, or applied to this one while it neither has focus nor is
    // part of the current editor, is shown by moving to it on undo.
    if (Core::IEditor *current = Core::EditorManager::currentEditor();
        current && !q->hasFocus() && TextEditorWidget::fromEditor(current) != q
        && !(current->widget() && current->widget()->isAncestorOf(q))) {
        return;
    }
    const int steps = q->document()->availableUndoSteps();
    if (!m_undoCursors.contains(steps))
        m_undoCursors.insert(steps, m_cursorsBeforeEdit);
}

void TextEditorWidgetPrivate::rememberDocumentState()
{
    m_undoStepsBeforeEdit = q->document()->availableUndoSteps();
    m_revisionAfterEdit = q->document()->revision();
}

void TextEditorWidgetPrivate::documentContentsChanged()
{
    rememberDocumentState();
    m_cursorsBeforeEdit = currentCursors();
}

/*
    A new edit drops the redo history without notification and reports it only after its first
    command was added, so the entries are trimmed at the undo position from before the edit.
*/
void TextEditorWidgetPrivate::trimUndoCursors()
{
    const QTextDocument *doc = q->document();
    const int steps = doc->availableUndoSteps();
    if (!doc->isRedoAvailable()) {
        const int lastValid = qMin(m_undoStepsBeforeEdit, steps);
        m_undoCursors.erase(m_undoCursors.upperBound(lastValid), m_undoCursors.end());
        m_redoCursors.erase(m_redoCursors.upperBound(lastValid), m_redoCursors.end());
    }
    m_undoStepsBeforeEdit = steps;
}

void TextEditorWidgetPrivate::restoreCursors(const UndoMultiCursor &cursors)
{
    const int lastPosition = q->document()->characterCount() - 1;
    QList<QTextCursor> restored;
    for (const UndoCursor &cursor : cursors) {
        QTextCursor c(q->document());
        c.setPosition(qMin(cursor.anchor, lastPosition));
        c.setPosition(qMin(cursor.position, lastPosition), QTextCursor::KeepAnchor);
        restored.append(c);
    }
    if (restored.isEmpty())
        return;
    q->setMultiTextCursor(MultiTextCursor(restored));
    q->ensureCursorVisible();
}

void TextEditorWidgetPrivate::undoRedo(bool undo)
{
    const QTextDocument *doc = q->document();
    const UndoMultiCursor cursorsBefore = currentCursors();
    const int stepsBefore = doc->availableUndoSteps();
    q->doSetTextCursor(m_cursors.mainCursor());

    if (undo)
        q->PlainTextEdit::undo();
    else
        q->PlainTextEdit::redo();

    const int stepsAfter = doc->availableUndoSteps();
    if (undo && stepsAfter < stepsBefore) {
        m_redoCursors.insert(stepsBefore, cursorsBefore);
        const auto it = m_undoCursors.upperBound(stepsAfter);
        if (it != m_undoCursors.end() && it.key() <= stepsBefore)
            restoreCursors(it.value());
    } else if (!undo && stepsAfter > stepsBefore) {
        const auto it = m_redoCursors.find(stepsAfter);
        if (it != m_redoCursors.end())
            restoreCursors(it.value());
    }
}

void TextEditorWidget::undo()
{
    d->undoRedo(true);
}

void TextEditorWidget::redo()
{
    d->undoRedo(false);
}

bool TextEditorWidget::isUndoAvailable() const
{
    return document()->isUndoAvailable();
}

bool TextEditorWidget::isRedoAvailable() const
{
    return document()->isRedoAvailable();
}

void TextEditorWidget::openLinkUnderCursor()
{
    d->openLinkUnderCursor(alwaysOpenLinksInNextSplit());
}

/*!
    Follows the link under the cursor and reports to \a answer whether anything
    was opened, the lookup being asynchronous. A document with no one to look a
    symbol up answers false. Nothing is reported where the editor is gone by the
    time the lookup is over.
*/
void TextEditorWidget::openLinkUnderCursor(const std::function<void(bool opened)> &answer)
{
    d->openLinkUnderCursor(alwaysOpenLinksInNextSplit(), answer);
}

void TextEditorWidget::openLinkUnderCursorInNextSplit()
{
    d->openLinkUnderCursor(!alwaysOpenLinksInNextSplit());
}

void TextEditorWidget::openTypeUnderCursor()
{
    d->openTypeUnderCursor(alwaysOpenLinksInNextSplit());
}

void TextEditorWidget::openTypeUnderCursorInNextSplit()
{
    d->openTypeUnderCursor(!alwaysOpenLinksInNextSplit());
}

void TextEditorWidget::findUsages()
{
    emit requestUsages(textCursor());
}

void TextEditorWidget::renameSymbolUnderCursor()
{
    emit requestRename(textCursor());
}

void TextEditorWidget::openCallHierarchy()
{
    emit requestCallHierarchy(textCursor());
}

void TextEditorWidget::abortAssist()
{
    d->m_codeAssistant.destroyContext();
}

/*!
    Returns whether the code assistant waits for or shows a proposal.
*/
bool TextEditorWidget::isAssistRunning() const
{
    return d->m_codeAssistant.hasContext();
}

/*!
    Closes the running code assist proposal, or cancels the request for one,
    so that resumeAssist() can request it again.
*/
void TextEditorWidget::suspendAssist()
{
    d->m_codeAssistant.suspend();
}

/*!
    Requests the code assist proposal closed by suspendAssist() again.
*/
void TextEditorWidget::resumeAssist()
{
    d->m_codeAssistant.resume();
}

void TextEditorWidgetPrivate::moveLineUpDown(bool up)
{
    if (m_cursors.hasMultipleCursors())
        return;
    QTextCursor cursor = q->textCursor();
    QTextCursor move = cursor;

    move.setVisualNavigation(false); // this opens folded items instead of destroying them

    if (m_moveLineUndoHack)
        move.joinPreviousEditBlock();
    else
        move.beginEditBlock();

    bool hasSelection = cursor.hasSelection();
    bool selectsWholeLines = false;

    if (hasSelection) {
        move.setPosition(cursor.selectionStart());
        move.movePosition(QTextCursor::StartOfBlock);
        move.setPosition(cursor.selectionEnd(), QTextCursor::KeepAnchor);
        selectsWholeLines = move.atBlockStart();
        move.movePosition(selectsWholeLines ? QTextCursor::PreviousCharacter : QTextCursor::EndOfBlock,
                          QTextCursor::KeepAnchor);
    } else {
        move.movePosition(QTextCursor::StartOfBlock);
        move.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    }
    QString text = move.selectedText();

    RefactorMarkers affectedMarkers;
    RefactorMarkers nonAffectedMarkers;
    QList<int> markerOffsets;

    const QList<RefactorMarker> markers = m_refactorOverlay.markers();
    for (const RefactorMarker &marker : markers) {
        //test if marker is part of the selection to be moved
        if ((move.selectionStart() <= marker.cursor.position())
                && (move.selectionEnd() >= marker.cursor.position())) {
            affectedMarkers.append(marker);
            //remember the offset of markers in text
            int offset = marker.cursor.position() - move.selectionStart();
            markerOffsets.append(offset);
        } else {
            nonAffectedMarkers.append(marker);
        }
    }

    move.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    move.removeSelectedText();

    if (up) {
        move.movePosition(QTextCursor::PreviousBlock);
        move.insertBlock();
        move.movePosition(QTextCursor::PreviousCharacter);
    } else {
        move.movePosition(QTextCursor::EndOfBlock);
        if (move.atBlockStart()) { // empty block
            move.movePosition(QTextCursor::NextBlock);
            move.insertBlock();
            move.movePosition(QTextCursor::PreviousCharacter);
        } else {
            move.insertBlock();
        }
    }

    int start = move.position();
    move.clearSelection();
    move.insertText(text);
    int end = move.position();

    if (hasSelection) {
        move.setPosition(end);
        move.setPosition(start, QTextCursor::KeepAnchor);
    } else {
        move.setPosition(start);
    }

    //update positions of affectedMarkers
    for (int i=0;i < affectedMarkers.count(); i++) {
        int newPosition = start + markerOffsets.at(i);
        affectedMarkers[i].cursor.setPosition(newPosition);
    }
    m_refactorOverlay.setMarkers(nonAffectedMarkers + affectedMarkers);

    bool shouldReindent = true;
    if (m_commentDefinition.isValid()) {
        if (m_commentDefinition.hasMultiLineStyle()) {
            // Don't have any single line comments; try multi line.
            if (text.startsWith(m_commentDefinition.multiLineStart)
                && text.endsWith(m_commentDefinition.multiLineEnd)) {
                shouldReindent = false;
            }
        }
        if (shouldReindent && m_commentDefinition.hasSingleLineStyle()) {
            shouldReindent = false;
            QTextBlock block = move.block();
            while (block.isValid() && block.position() < end) {
                if (!block.text().startsWith(m_commentDefinition.singleLine))
                    shouldReindent = true;
                block = block.next();
            }
        }
    }

    if (shouldReindent) {
        // The text was not commented at all; re-indent.
        m_document->autoReindent(move);
    }
    move.endEditBlock();

    if (selectsWholeLines) {
        // Keep ending the selection at the start of the next line. Ending it at the end of
        // the last moved line would leave that line out of the next move if it is empty.
        const QTextBlock next = q->document()->findBlock(move.selectionEnd()).next();
        if (next.isValid()) {
            const int start = move.selectionStart();
            move.setPosition(next.position());
            move.setPosition(start, QTextCursor::KeepAnchor);
        }
    }

    q->setTextCursor(move);
    m_moveLineUndoHack = true;
}

void TextEditorWidget::cleanWhitespace()
{
    d->m_document->cleanWhitespace(textCursor());
}

bool TextEditorWidgetPrivate::cursorMoveKeyEvent(QKeyEvent *e)
{
    MultiTextCursor cursor = m_cursors;
    if (cursor.handleMoveKeyEvent(e, q->camelCaseNavigationEnabled(), q->editorLayout())) {
        resetCursorFlashTimer();
        q->setMultiTextCursor(cursor);
        q->ensureCursorVisible();
        updateCurrentLineHighlight();
        return true;
    }
    return false;
}

void TextEditorWidget::viewPageUp()
{
    verticalScrollBar()->triggerAction(QAbstractSlider::SliderPageStepSub);
}

void TextEditorWidget::viewPageDown()
{
    verticalScrollBar()->triggerAction(QAbstractSlider::SliderPageStepAdd);
}

void TextEditorWidget::viewLineUp()
{
    verticalScrollBar()->triggerAction(QAbstractSlider::SliderSingleStepSub);
}

void TextEditorWidget::viewLineDown()
{
    verticalScrollBar()->triggerAction(QAbstractSlider::SliderSingleStepAdd);
}

static inline bool isModifier(QKeyEvent *e)
{
    if (!e)
        return false;
    switch (e->key()) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Meta:
    case Qt::Key_Alt:
        return true;
    default:
        return false;
    }
}

static inline bool isPrintableText(const QString &text)
{
    return !text.isEmpty() && (text.at(0).isPrint() || text.at(0) == QLatin1Char('\t'));
}

static void insertTextAtCursors(MultiTextCursor &cursors, const QString &text, bool overwrite)
{
    if (!overwrite) {
        cursors.insertText(text);
        return;
    }
    cursors.beginEditBlock();
    for (QTextCursor &c : cursors) {
        QTextBlock block = c.block();
        int eolPos = block.position() + block.length() - 1;
        int selEndPos = qMin(c.position() + text.size(), eolPos);
        c.setPosition(selEndPos, QTextCursor::KeepAnchor);
        c.insertText(text);
    }
    cursors.endEditBlock();
}

static QList<int> cursorPositions(const MultiTextCursor &cursors)
{
    QList<int> positions;
    for (const QTextCursor &c : cursors)
        positions.append(c.position());
    return positions;
}

// QTextDocument merges consecutive insertions of a single cursor into one undo step, but not
// those made in an edit block, which every insertion at multiple cursors needs.
void TextEditorWidgetPrivate::insertTypedText(MultiTextCursor &cursors,
                                              const QString &text,
                                              bool overwrite)
{
    const bool continuesTyping = !overwrite && !cursors.hasSelection();
    const bool joinUndoStep = continuesTyping
                              && m_document->document()->revision() == m_typingRevision
                              && cursorPositions(cursors) == m_typingPositions;
    QTextCursor undoStep = cursors.mainCursor();
    if (joinUndoStep)
        undoStep.joinPreviousEditBlock();
    insertTextAtCursors(cursors, text, overwrite);
    if (joinUndoStep)
        undoStep.endEditBlock();

    if (continuesTyping) {
        m_typingRevision = m_document->document()->revision();
        m_typingPositions = cursorPositions(cursors);
    } else {
        m_typingRevision = -1;
    }
}

void TextEditorWidget::inputMethodEvent(QInputMethodEvent *e)
{
    MultiTextCursor cursor = multiTextCursor();
    if (!isReadOnly() && cursor.hasMultipleCursors()) {
        const bool preeditActive = !textCursor().block().layout()->preeditAreaText().isEmpty();
        if (!e->commitString().isEmpty() && e->replacementLength() == 0
            && e->replacementStart() == 0) {
            if (preeditActive) {
                QInputMethodEvent clearPreedit;
                PlainTextEdit::inputMethodEvent(&clearPreedit);
            }
            d->insertTypedText(cursor, e->commitString(), overwriteMode());
            setMultiTextCursor(cursor);
            d->clearBlockSelection();
            if (!e->preeditString().isEmpty()) {
                QInputMethodEvent preedit(e->preeditString(), e->attributes());
                PlainTextEdit::inputMethodEvent(&preedit);
            }
            e->accept();
            return;
        }
        // A dead key is a lone spacing accent below U+0300 (Symbol_Modifier or Spacing Modifier
        // Letters). This excludes the fullwidth forms an IME composes.
        const QString preedit = e->preeditString();
        const QChar ch = preedit.isEmpty() ? QChar() : preedit.at(0);
        const bool deadKeyAccent = ch.unicode() < 0x0300
                                   && (ch.category() == QChar::Symbol_Modifier
                                       || ch.unicode() >= 0x02B0);
        if (!preeditActive && e->commitString().isEmpty() && preedit.size() == 1
            && deadKeyAccent) {
            e->accept();
            return;
        }
    }
    PlainTextEdit::inputMethodEvent(e);
}

void TextEditorWidget::keyPressEvent(QKeyEvent *e)
{
    ICore::restartTrimmer();

    QScopeGuard cleanup([&] { d->clearBlockSelection(); });

    if (!isModifier(e) && mouseHidingEnabled())
        viewport()->setCursor(Qt::BlankCursor);
    ToolTip::hide();

    d->m_moveLineUndoHack = false;
    d->clearVisibleFoldedBlock();

    MultiTextCursor cursor = multiTextCursor();

    if (e->key() == Qt::Key_Alt
            && d->m_behaviorSettings.m_keyboardTooltips) {
        d->m_maybeFakeTooltipEvent = true;
    } else {
        d->m_maybeFakeTooltipEvent = false;
        if (e->key() == Qt::Key_Escape ) {
            d->m_find->cancelCurrentSelectAll();
            if (d->m_suggestionBlock.isValid()) {
                d->clearCurrentSuggestion();
                e->accept();
                return;
            }
            if (d->m_snippetOverlay.isVisible()) {
                e->accept();
                d->m_snippetOverlay.accept();
                QTextCursor cursor = textCursor();
                cursor.clearSelection();
                setTextCursor(cursor);
                return;
            }
            if (cursor.hasMultipleCursors()) {
                QTextCursor c = cursor.mainCursor();
                c.setPosition(c.position(), QTextCursor::MoveAnchor);
                doSetTextCursor(c);
                return;
            }
        }
    }

    const bool ro = isReadOnly();
    const bool inOverwriteMode = overwriteMode();
    const bool hasMultipleCursors = cursor.hasMultipleCursors();

    if (!ro
        && (e == QKeySequence::InsertParagraphSeparator
            || (!d->m_lineSeparatorsAllowed && e == QKeySequence::InsertLineSeparator))) {
        if (d->m_snippetOverlay.isVisible()) {
            e->accept();
            d->m_snippetOverlay.accept();
            QTextCursor cursor = textCursor();
            cursor.movePosition(QTextCursor::EndOfBlock);
            setTextCursor(cursor);
            return;
        }

        e->accept();
        const bool animateOrHighlight = globalCompletionSettings().animateAutoComplete()
                                     || globalCompletionSettings().highlightAutoComplete();
        cursor.beginEditBlock();
        for (QTextCursor &cursor : cursor) {
            const TabSettingsData ts = d->m_document->tabSettings();
            const TypingSettingsData &tps = d->m_document->typingSettings();

            int extraBlocks = d->m_autoCompleter->paragraphSeparatorAboutToBeInserted(cursor);

            QString previousIndentationString;
            if (tps.m_autoIndent) {
                cursor.insertBlock();
                d->m_document->autoIndent(cursor);
            } else {
                cursor.insertBlock();

                // After inserting the block, to avoid duplicating whitespace on the same line
                const QString &previousBlockText = cursor.block().previous().text();
                previousIndentationString = ts.indentationString(previousBlockText);
                if (!previousIndentationString.isEmpty())
                    cursor.insertText(previousIndentationString);
            }

            if (extraBlocks > 0) {
                const int cursorPosition = cursor.position();
                QTextCursor ensureVisible = cursor;
                while (extraBlocks > 0) {
                    --extraBlocks;
                    ensureVisible.movePosition(QTextCursor::NextBlock);
                    if (tps.m_autoIndent)
                        d->m_document->autoIndent(ensureVisible, QChar::Null, cursorPosition);
                    else if (!previousIndentationString.isEmpty())
                        ensureVisible.insertText(previousIndentationString);
                    if (animateOrHighlight) {
                        QTextCursor tc = ensureVisible;
                        tc.movePosition(QTextCursor::EndOfBlock);
                        tc.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
                        tc.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
                        d->autocompleterHighlight(tc);
                    }
                }
                cursor.setPosition(cursorPosition);
            }
        }
        cursor.endEditBlock();
        setMultiTextCursor(cursor);
        ensureCursorVisible();
        return;
    } else if (!ro
               && (e == QKeySequence::MoveToStartOfBlock || e == QKeySequence::SelectStartOfBlock
                   || e == QKeySequence::MoveToStartOfLine
                   || e == QKeySequence::SelectStartOfLine)) {
        const bool blockOp = e == QKeySequence::MoveToStartOfBlock || e == QKeySequence::SelectStartOfBlock;
        const bool select = e == QKeySequence::SelectStartOfLine || e == QKeySequence::SelectStartOfBlock;
        d->handleHomeKey(select, blockOp);
        e->accept();
        return;
    } else if (!ro && e == QKeySequence::DeleteStartOfWord) {
        e->accept();
        if (!cursor.hasSelection()) {
            if (camelCaseNavigationEnabled())
                CamelCaseCursor::left(&cursor, QTextCursor::KeepAnchor);
            else
                cursor.movePosition(QTextCursor::PreviousWord, QTextCursor::KeepAnchor);
        }
        cursor.removeSelectedText();
        setMultiTextCursor(cursor);
        return;
    } else if (!ro && e == QKeySequence::DeleteEndOfWord) {
        e->accept();
        if (!cursor.hasSelection()) {
            if (camelCaseNavigationEnabled())
                CamelCaseCursor::right(&cursor, QTextCursor::KeepAnchor);
            else
                cursor.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
        }
        cursor.removeSelectedText();
        setMultiTextCursor(cursor);
        return;
    } else if (!ro && e == QKeySequence::DeleteCompleteLine) {
        e->accept();
        for (QTextCursor &c : cursor)
            c.select(QTextCursor::BlockUnderCursor);
        cursor.mergeCursors();
        cursor.removeSelectedText();
        setMultiTextCursor(cursor);
        return;
    } else
        switch (e->key()) {
#if 0
    case Qt::Key_Dollar: {
            d->m_overlay->setVisible(!d->m_overlay->isVisible());
            d->m_overlay->setCursor(textCursor());
            e->accept();
        return;

    } break;
#endif
    case Qt::Key_Tab:
    case Qt::Key_Backtab: {
        if (ro) break;
        if (d->m_snippetOverlay.isVisible() && !d->m_snippetOverlay.isEmpty()) {
            d->snippetTabOrBacktab(e->key() == Qt::Key_Tab);
            e->accept();
            return;
        }
        QTextCursor cursor = textCursor();
        if (e->key() == Qt::Key_Tab && globalCompletionSettings().skipAutoCompletedText()) {
            bool skippedAutoCompletedText = false;
            while (!d->m_autoCompleteHighlightPos.isNull()
                   && d->m_autoCompleteHighlightPos.selectionStart() == cursor.position()) {
                skippedAutoCompletedText = true;
                cursor.setPosition(d->m_autoCompleteHighlightPos.selectionEnd());
                d->m_autoCompleteHighlightPos = QTextCursor();
            }
            if (skippedAutoCompletedText) {
                setTextCursor(cursor);
                e->accept();
                d->updateAutoCompleteHighlight();
                return;
            }
        }
        if (e->key() == Qt::Key_Tab && globalCompletionSettings().expandSnippetsWithTab()
            && d->expandSnippetTrigger()) {
            e->accept();
            return;
        }
        int newPosition;
        if (!hasMultipleCursors
            && d->m_document->typingSettings().tabShouldIndent(document(), cursor, &newPosition)) {
            if (newPosition != cursor.position() && !cursor.hasSelection()) {
                cursor.setPosition(newPosition);
                setTextCursor(cursor);
            }
            d->m_document->autoIndent(cursor);
        } else {
            if (e->key() == Qt::Key_Tab)
                indent();
            else
                unindent();
        }
        e->accept();
        return;
    } break;
    case Qt::Key_Backspace:
        if (ro) break;
        if ((e->modifiers() & (Qt::ControlModifier
                               | Qt::AltModifier
                               | Qt::MetaModifier)) == Qt::NoModifier) {
            e->accept();
            d->clearCurrentSuggestion();
            if (cursor.hasSelection()) {
                cursor.removeSelectedText();
                setMultiTextCursor(cursor);
            } else {
                d->handleBackspaceKey();
            }
            ensureCursorVisible();
            return;
        }
        break;
    case Qt::Key_Insert:
        if (ro) break;
        if (e->modifiers() == Qt::NoModifier || e->modifiers() == Qt::KeypadModifier) {
            setOverwriteMode(!inOverwriteMode);
            if (inOverwriteMode) {
                for (const QTextCursor &cursor : multiTextCursor()) {
                    const QRectF oldBlockRect = d->cursorBlockRect(document(),
                                                                   cursor.block(),
                                                                   cursor.position());
                    viewport()->update(oldBlockRect.toAlignedRect());
                }
            }
            e->accept();
            return;
        }
        break;
    case Qt::Key_Delete:
        if (!ro && (e->modifiers() == Qt::NoModifier || e->modifiers() == Qt::KeypadModifier)) {
            if (cursor.hasSelection()) {
                cursor.removeSelectedText();
            } else {
                cursor.beginEditBlock();
                for (QTextCursor c : cursor)
                    c.deleteChar();
                cursor.mergeCursors();
                cursor.endEditBlock();
            }
            setMultiTextCursor(cursor);
            e->accept();
            return;
        }
        break;
    default:
        break;
    }

    const QString eventText = e->text();

    if (e->key() == Qt::Key_H
            && e->modifiers() == Qt::KeyboardModifiers(HostOsInfo::controlModifier())) {
        d->universalHelper();
        e->accept();
        return;
    }

    if (ro || !isPrintableText(eventText)) {
        QTextCursor::MoveOperation blockSelectionOperation = QTextCursor::NoMove;
        if (e->modifiers() == (Qt::AltModifier | Qt::ShiftModifier)
            && !Utils::HostOsInfo::isMacHost()) {
            if (MultiTextCursor::multiCursorEvent(
                           e, QKeySequence::MoveToNextLine, Qt::ShiftModifier)) {
                blockSelectionOperation = QTextCursor::Down;
            } else if (MultiTextCursor::multiCursorEvent(
                           e, QKeySequence::MoveToPreviousLine, Qt::ShiftModifier)) {
                blockSelectionOperation = QTextCursor::Up;
            } else if (MultiTextCursor::multiCursorEvent(
                           e, QKeySequence::MoveToNextChar, Qt::ShiftModifier)) {
                blockSelectionOperation = QTextCursor::NextCharacter;
            } else if (MultiTextCursor::multiCursorEvent(
                           e, QKeySequence::MoveToPreviousChar, Qt::ShiftModifier)) {
                blockSelectionOperation = QTextCursor::PreviousCharacter;
            }
        }

        if (blockSelectionOperation != QTextCursor::NoMove) {
            cleanup.dismiss();
            d->handleMoveBlockSelection(blockSelectionOperation);
        } else if (!d->cursorMoveKeyEvent(e)) {
            QTextCursor cursor = textCursor();
            bool cursorWithinSnippet = false;
            if (d->m_snippetOverlay.isVisible()
                && (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace)) {
                cursorWithinSnippet = d->snippetCheckCursor(cursor);
            }
            if (cursorWithinSnippet)
                cursor.beginEditBlock();

            PlainTextEdit::keyPressEvent(e);

            if (cursorWithinSnippet) {
                cursor.endEditBlock();
                d->m_snippetOverlay.updateEquivalentSelections(textCursor());
            }
        }
    } else if (hasMultipleCursors) {
        d->insertTypedText(cursor, eventText, inOverwriteMode);
        setMultiTextCursor(cursor);
    } else if ((e->modifiers() & (Qt::ControlModifier|Qt::AltModifier)) != Qt::ControlModifier){
        // only go here if control is not pressed, except if also alt is pressed
        // because AltGr maps to Alt + Ctrl
        QTextCursor cursor = textCursor();
        QString autoText;
        if (!inOverwriteMode) {
            int skippedChars = 0;
            if (globalCompletionSettings().skipAutoCompletedText() && !d->m_autoCompleteHighlightPos.isNull()) {
                const QString autoCompletedText = d->m_autoCompleteHighlightPos.selectedText();
                while (skippedChars < autoCompletedText.size() && skippedChars < eventText.size()) {
                    if (autoCompletedText.at(skippedChars) != eventText.at(skippedChars))
                        break;
                    ++skippedChars;
                }
                auto moveCursor = [&](QTextCursor &c) {
                    c.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, skippedChars);
                };
                moveCursor(d->m_autoCompleteHighlightPos);
                moveCursor(cursor);
            }
            if (skippedChars < eventText.size())
                autoText = autoCompleter()->autoComplete(cursor, eventText.mid(skippedChars), false);
        }
        const bool cursorWithinSnippet = d->snippetCheckCursor(cursor);

        QChar electricChar;
        if (d->m_document->typingSettings().m_autoIndent) {
            for (const QChar c : eventText) {
                if (d->m_document->indenter()->isElectricCharacter(c)) {
                    electricChar = c;
                    break;
                }
            }
        }

        bool doEditBlock = !electricChar.isNull() || !autoText.isEmpty() || cursorWithinSnippet;
        if (doEditBlock)
            cursor.beginEditBlock();

        if (inOverwriteMode) {
            if (!doEditBlock)
                cursor.beginEditBlock();
            QTextBlock block = cursor.block();
            int eolPos = block.position() + block.length() - 1;
            int selEndPos = qMin(cursor.position() + eventText.size(), eolPos);
            cursor.setPosition(selEndPos, QTextCursor::KeepAnchor);
            cursor.insertText(eventText);
            if (!doEditBlock)
                cursor.endEditBlock();
        } else {
            cursor.insertText(eventText);
        }

        if (!autoText.isEmpty()) {
            int pos = cursor.position();
            cursor.insertText(autoText);
            //Select the inserted text, to be able to re-indent the inserted text
            cursor.setPosition(pos, QTextCursor::KeepAnchor);
            d->autocompleterHighlight(cursor);
        }
        if (!electricChar.isNull() && d->m_autoCompleter->contextAllowsElectricCharacters(cursor))
            d->m_document->autoIndent(cursor, electricChar, cursor.position());
        if (!autoText.isEmpty())
            cursor.setPosition(cursor.position());

        if (doEditBlock)
            cursor.endEditBlock();

        setTextCursor(cursor);

        if (doEditBlock && cursorWithinSnippet)
            d->m_snippetOverlay.updateEquivalentSelections(textCursor());
    }

    if (!ro && e->key() == Qt::Key_Delete && d->m_parenthesesMatchingEnabled)
        d->m_parenthesesMatchingTimer.start();

    if (!ro && d->m_contentsChanged && isPrintableText(eventText) && !inOverwriteMode)
        d->m_codeAssistant.process();
}

class PositionedPart : public ParsedSnippet::Part
{
public:
    explicit PositionedPart(const ParsedSnippet::Part &part) : ParsedSnippet::Part(part) {}
    int start = 0;
    int end = 0;
    int id = -1;
    int parentId = -1;
};

class CursorPart : public ParsedSnippet::Part
{
public:
    CursorPart(const PositionedPart &part, QTextDocument *doc)
        : ParsedSnippet::Part(part)
        , cursor(doc)
    {
        cursor.setPosition(part.start);
        cursor.setPosition(part.end, QTextCursor::KeepAnchor);
    }
    QTextCursor cursor;
    int parentIndex = -1;
};

void TextEditorWidget::insertCodeSnippet(int basePosition,
                                         const QString &snippet,
                                         const SnippetParser &parse)
{
    SnippetParseResult result = parse(snippet);
    if (std::holds_alternative<SnippetParseError>(result)) {
        const auto &error = std::get<SnippetParseError>(result);
        QMessageBox::warning(this, Tr::tr("Snippet Parse Error"), error.htmlMessage());
        return;
    }
    QTC_ASSERT(std::holds_alternative<ParsedSnippet>(result), return);
    ParsedSnippet data = std::get<ParsedSnippet>(result);

    QTextCursor cursor = textCursor();
    cursor.setPosition(basePosition, QTextCursor::KeepAnchor);
    cursor.beginEditBlock();
    cursor.removeSelectedText();
    const int startCursorPosition = cursor.position();

    d->m_snippetOverlay.accept();

    QList<PositionedPart> positionedParts;
    int nextId = 0;
    const std::function<void(const QList<ParsedSnippet::Part> &, int)> insertParts =
        [&](const QList<ParsedSnippet::Part> &parts, int parentId) {
            for (const ParsedSnippet::Part &part : parts) {
                const int start = cursor.position();
                const int id = part.variableIndex >= 0 ? nextId++ : parentId;
                if (part.nested.isEmpty())
                    cursor.insertText(part.text);
                else
                    insertParts(part.nested, id);
                if (part.variableIndex >= 0) {
                    PositionedPart posPart(part);
                    posPart.start = start;
                    posPart.end = cursor.position();
                    posPart.id = id;
                    posPart.parentId = parentId;
                    positionedParts << posPart;
                }
            }
        };
    insertParts(data.parts, -1);
    // Parents are added after their nested parts, restore the document order.
    std::stable_sort(positionedParts.begin(), positionedParts.end(),
                     [](const PositionedPart &a, const PositionedPart &b) {
                         return a.start < b.start || (a.start == b.start && a.end > b.end);
                     });

    QHash<int, int> indexForId;
    for (int i = 0; i < positionedParts.size(); ++i)
        indexForId.insert(positionedParts.at(i).id, i);
    const QList<CursorPart> cursorParts
        = Utils::transform(positionedParts,
                           [doc = document(), &indexForId](const PositionedPart &part) {
                               CursorPart cursorPart(part, doc);
                               cursorPart.parentIndex = indexForId.value(part.parentId, -1);
                               return cursorPart;
                           });

    cursor.setPosition(startCursorPosition, QTextCursor::KeepAnchor);
    d->m_document->autoIndent(cursor);
    cursor.endEditBlock();

    const QColor occurrencesColor
        = textDocument()->fontSettings().toTextCharFormat(C_OCCURRENCES).background().color();
    const QColor renameColor
        = textDocument()->fontSettings().toTextCharFormat(C_OCCURRENCES_RENAME).background().color();

    for (const CursorPart &part : cursorParts) {
        const QColor &color = part.cursor.hasSelection() ? occurrencesColor : renameColor;
        if (part.finalPart) {
            d->m_snippetOverlay.setFinalSelection(part.cursor, color);
        } else {
            d->m_snippetOverlay.addSnippetSelection(part.cursor,
                                                     color,
                                                     part.mangler,
                                                     part.variableIndex,
                                                     part.choices,
                                                     part.parentIndex,
                                                     part.unmangledText);
        }
    }

    cursor = d->m_snippetOverlay.firstSelectionCursor();
    if (!cursor.isNull()) {
        setTextCursor(cursor);
        if (d->m_snippetOverlay.isFinalSelection(cursor)) {
            d->finishSnippet();
        } else {
            d->m_snippetOverlay.setVisible(true);
            d->showSnippetChoices(cursor);
        }
    }
}

CommentDefinition TextEditorWidget::commentDefinition() const
{
    return d->m_commentDefinition;
}

void TextEditorWidgetPrivate::universalHelper()
{
    // Test function for development. Place your new fangled experiment here to
    // give it proper scrutiny before pushing it onto others.
}

void TextEditorWidget::doSetTextCursor(const QTextCursor &cursor, bool keepMultiSelection)
{
    // workaround for QTextControl bug
    bool selectionChange = cursor.hasSelection() || textCursor().hasSelection();
    QTextCursor c = cursor;
    c.setVisualNavigation(true);
    const MultiTextCursor oldCursor = d->m_cursors;
    if (!keepMultiSelection)
        const_cast<MultiTextCursor &>(d->m_cursors).setCursors({c});
    else
        const_cast<MultiTextCursor &>(d->m_cursors).replaceMainCursor(c);
    d->updateCursorSelections();
    d->resetCursorFlashTimer();
    PlainTextEdit::doSetTextCursor(c);
    if (oldCursor != d->m_cursors) {
        QRect updateRect = d->cursorUpdateRect(oldCursor);
        if (d->m_highlightCurrentLine)
            updateRect = QRect(0, updateRect.y(), viewport()->rect().width(), updateRect.height());
        updateRect |= d->cursorUpdateRect(d->m_cursors);
        viewport()->update(updateRect);
        emit cursorPositionChanged();
    }
    if (selectionChange)
        d->slotSelectionChanged();
}

void TextEditorWidget::doSetTextCursor(const QTextCursor &cursor)
{
    doSetTextCursor(cursor, false);
}

void TextEditorWidget::gotoLine(int line, int column, bool centerLine, bool animate)
{
    d->m_lastCursorChangeWasInteresting = false; // avoid adding the previous position to history
    const int blockNumber = qMin(line, document()->blockCount()) - 1;
    const QTextBlock &block = document()->findBlockByNumber(blockNumber);
    if (block.isValid()) {
        QTextCursor cursor(block);
        if (column >= block.length()) {
            cursor.movePosition(QTextCursor::EndOfBlock);
        } else if (column > 0) {
            cursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, column);
        } else {
            int pos = cursor.position();
            while (document()->characterAt(pos).category() == QChar::Separator_Space) {
                ++pos;
            }
            cursor.setPosition(pos);
        }

        const DisplaySettingsData &ds = d->m_displaySettings;
        if (animate && ds.m_animateNavigationWithinFile) {
            QScrollBar *scrollBar = verticalScrollBar();
            const int start = scrollBar->value();

            ensureBlockIsUnfolded(block);
            setUpdatesEnabled(false);
            setTextCursor(cursor);
            if (centerLine)
                centerCursor();
            else
                ensureCursorVisible();
            const int end = scrollBar->value();
            scrollBar->setValue(start);
            setUpdatesEnabled(true);

            const int delta = end - start;
            // limit the number of steps for the animation otherwise you wont be able to tell
            // the direction of the animantion for large delta values
            const int steps = qMax(-ds.m_animateWithinFileTimeMax,
                                   qMin(ds.m_animateWithinFileTimeMax, delta));
            // limit the duration of the animation to at least 4 pictures on a 60Hz Monitor and
            // at most to the number of absolute steps
            const int durationMinimum = int (4 // number of pictures
                                             * float(1) / 60 // on a 60 Hz Monitor
                                             * 1000); // milliseconds
            const int duration = qMax(durationMinimum, qAbs(steps));

            d->m_navigationAnimation = new QSequentialAnimationGroup(this);
            auto startAnimation = new QPropertyAnimation(verticalScrollBar(), "value");
            startAnimation->setEasingCurve(QEasingCurve::InExpo);
            startAnimation->setStartValue(start);
            startAnimation->setEndValue(start + steps / 2);
            startAnimation->setDuration(duration / 2);
            d->m_navigationAnimation->addAnimation(startAnimation);
            auto endAnimation = new QPropertyAnimation(verticalScrollBar(), "value");
            endAnimation->setEasingCurve(QEasingCurve::OutExpo);
            endAnimation->setStartValue(end - steps / 2);
            endAnimation->setEndValue(end);
            endAnimation->setDuration(duration / 2);
            d->m_navigationAnimation->addAnimation(endAnimation);
            d->m_navigationAnimation->start(QAbstractAnimation::DeleteWhenStopped);
        } else {
            setTextCursor(cursor);
            if (centerLine)
                centerCursor();
            else
                ensureCursorVisible();
        }
    }
    d->saveCurrentCursorPositionForNavigation();
}

int TextEditorWidget::position() const
{
    return textCursor().position();
}

QTextCursor TextEditorWidget::textCursorAt(int position) const
{
    QTextCursor c = textCursor();
    c.setPosition(position);
    return c;
}

Text::Position TextEditorWidget::lineColumn() const
{
    return Utils::Text::Position::fromCursor(textCursor());
}

void TextEditorWidget::setCursorPositionIndicatorVisible(bool visible)
{
    d->m_toolBarItems->setItemVisible(CURSOR_POSITION_ID, visible);
}

QRect TextEditorWidget::cursorRect(int pos) const
{
    QTextCursor tc = textCursor();
    if (pos >= 0)
        tc.setPosition(pos);
    QRect result = cursorRect(tc);
    result.moveTo(viewport()->mapToGlobal(result.topLeft()));
    return result;
}

void TextEditorWidget::convertPosition(int pos, int *line, int *column) const
{
    Text::convertPosition(document(), pos, line, column);
}

bool TextEditorWidget::event(QEvent *e)
{
    if (!d)
        return PlainTextEdit::event(e);

    // FIXME: That's far too heavy, and triggers e.g for ChildEvent
    if (e->type() != QEvent::InputMethodQuery)
        d->m_contentsChanged = false;
    switch (e->type()) {
    case QEvent::ShortcutOverride: {
        auto ke = static_cast<QKeyEvent *>(e);
        if (ke->key() == Qt::Key_Escape
            && (d->m_snippetOverlay.isVisible()
                || multiTextCursor().hasMultipleCursors()
                || d->m_suggestionBlock.isValid()
                || d->m_numEmbeddedWidgets > 0)) {
            if (d->m_numEmbeddedWidgets > 0)
                emit embeddedWidgetsShouldClose();
            e->accept();
        } else {
            // hack copied from QInputControl::isCommonTextEditShortcut
            // Fixes: QTCREATORBUG-22854
            e->setAccepted((ke->modifiers() == Qt::NoModifier || ke->modifiers() == Qt::ShiftModifier
                            || ke->modifiers() == Qt::KeypadModifier)
                           && (ke->key() < Qt::Key_Escape));
            d->m_maybeFakeTooltipEvent = false;
        }
        return true;
    }
    case QEvent::ApplicationPaletteChange: {
        // slight hack: ignore palette changes
        // at this point the palette has changed already,
        // so undo it by re-setting the palette:
        applyFontSettings();
        return true;
    }
    case QEvent::ReadOnlyChange:
        d->updateFileLineEndingVisible();
        d->updateTabSettingsButtonVisible();
        if (isReadOnly())
            setTextInteractionFlags(textInteractionFlags() | Qt::TextSelectableByKeyboard);
        d->updateActions();
        break;
    case QEvent::ParentChange: {
        bool isCombinedEditor = d->detectCombinedEditor();
        if (d->m_isCombinedEditor != isCombinedEditor) {
            if (!isCombinedEditor)
                d->setBackgroundColor();
            d->m_isCombinedEditor = isCombinedEditor;
        }
        break;
    }
    default:
        break;
    }

    return PlainTextEdit::event(e);
}

void TextEditorWidget::contextMenuEvent(QContextMenuEvent *e)
{
    showDefaultContextMenu(e, Id());
}

void TextEditorWidgetPrivate::documentAboutToBeReloaded()
{
    m_documentReloading = true;
    clearManualDecodingErrors();
    //memorize cursor position
    m_tempState = q->saveState();

    // remove extra selections (loads of QTextCursor objects)

    m_extraSelections.clear();
    m_extraSelections.reserve(NExtraSelectionKinds);
    q->PlainTextEdit::setExtraSelections(QList<QTextEdit::ExtraSelection>());

    // clear all overlays
    m_overlay.clear();
    m_snippetOverlay.clear();
    m_searchResultOverlay.clear();
    m_selectionHighlightOverlay.clear();
    m_refactorOverlay.clear();

    // clear search results
    m_searchResults.clear();
    m_selectionResults.clear();
}

void TextEditorWidgetPrivate::documentReloadFinished(bool success)
{
    m_documentReloading = false;

    // restore cursor position
    if (success)
        q->restoreState(m_tempState);
    updateCannotDecodeInfo();
}

void TextEditorWidgetPrivate::updateReadOnlyState()
{
    q->setReadOnly(m_document->isConflicted() || m_document->hasDecodingError());
}

QByteArray TextEditorWidget::saveState() const
{
    QByteArray state;
    QDataStream stream(&state, QIODevice::WriteOnly);
    stream << 2; // version number
    stream << verticalScrollBar()->value();
    stream << horizontalScrollBar()->value();
    int line, column;
    convertPosition(textCursor().position(), &line, &column);
    stream << line;
    stream << column;
    stream << d->m_foldedBlockCache;
    stream << firstVisibleBlockNumber();
    stream << lastVisibleBlockNumber();

    return state;
}

bool TextEditorWidget::singleShotAfterHighlightingDone(std::function<void()> &&f)
{
    if (d->m_document->syntaxHighlighter()
        && !d->m_document->syntaxHighlighter()->syntaxHighlighterUpToDate()) {
        connect(d->m_document->syntaxHighlighter(),
                &SyntaxHighlighter::finished,
                this,
                [f = std::move(f)] { f(); }, Qt::SingleShotConnection);
        return true;
    }
    return false;
}

void TextEditorWidget::restoreState(const QByteArray &state)
{
    const auto callFoldLicenseHeader = [this] {
        auto callFold = [this] {
            if (d->m_displaySettings.m_autoFoldFirstComment)
                d->foldLicenseHeader();
        };

        if (!singleShotAfterHighlightingDone(callFold))
            callFold();
    };

    if (state.isEmpty()) {
        callFoldLicenseHeader();
        return;
    }

    int version;
    int vval;
    int hval;
    int lineVal;
    int columnVal;
    QDataStream stream(state);
    stream >> version;
    stream >> vval;
    stream >> hval;
    stream >> lineVal;
    stream >> columnVal;

    if (version >= 1) {
        QSet<int> collapsedBlocks;
        stream >> collapsedBlocks;
        auto foldingRestore = [this, collapsedBlocks] {
            QTextDocument *doc = document();
            bool layoutChanged = false;
            for (const int blockNumber : std::as_const(collapsedBlocks)) {
                QTextBlock block = doc->findBlockByNumber(qMax(0, blockNumber));
                if (block.isValid()) {
                    // A language server can start a fold at the brace that follows the
                    // line the highlighter starts it at.
                    if (!TextBlockUserData::canFold(block)
                        && TextBlockUserData::canFold(block.previous())
                        && TextBlockUserData::isFoldStartedAtBrace(block)) {
                        block = block.previous();
                    }
                    TextBlockUserData::doFoldOrUnfold(block, false);
                    layoutChanged = true;
                }
            }
            if (layoutChanged) {
                auto documentLayout = qobject_cast<TextDocumentLayout *>(doc->documentLayout());
                QTC_ASSERT(documentLayout, return);
                documentLayout->requestUpdate();
                documentLayout->emitDocumentSizeChanged();
                d->updateCursorPosition();
            }
        };
        if (!singleShotAfterHighlightingDone(foldingRestore))
            foldingRestore();
    } else {
        callFoldLicenseHeader();
    }

    d->m_lastCursorChangeWasInteresting = false; // avoid adding last position to history
    // line is 1-based, column is 0-based
    gotoLine(lineVal, columnVal);
    verticalScrollBar()->setValue(vval);
    horizontalScrollBar()->setValue(hval);

    if (version >= 2) {
        int originalFirstBlock, originalLastBlock;
        stream >> originalFirstBlock;
        stream >> originalLastBlock;
        // If current line was visible in the old state, make sure it is visible in the new state.
        // This can happen if the height of the editor changed in the meantime
        const int lineBlock = lineVal - 1; // line is 1-based, blocks are 0-based
        const bool originalCursorVisible = (originalFirstBlock <= lineBlock
                                            && lineBlock <= originalLastBlock);
        const int firstBlock = firstVisibleBlockNumber();
        const int lastBlock = lastVisibleBlockNumber();
        const bool cursorVisible = (firstBlock <= lineBlock && lineBlock <= lastBlock);
        if (originalCursorVisible && !cursorVisible)
            centerCursor();
    }

    d->saveCurrentCursorPositionForNavigation();
}

void TextEditorWidget::setParenthesesMatchingEnabled(bool b)
{
    d->m_parenthesesMatchingEnabled = b;
}

bool TextEditorWidget::isParenthesesMatchingEnabled() const
{
    return d->m_parenthesesMatchingEnabled;
}

void TextEditorWidget::setHighlightCurrentLine(bool b)
{
    d->m_highlightCurrentLine = b;
    d->updateCurrentLineHighlight();
}

bool TextEditorWidget::highlightCurrentLine() const
{
    return d->m_highlightCurrentLine;
}

void TextEditorWidget::setLineNumbersVisible(bool b)
{
    d->m_lineNumbersVisible = b;
    d->slotUpdateExtraAreaWidth();
}

bool TextEditorWidget::lineNumbersVisible() const
{
    return d->m_lineNumbersVisible;
}

void TextEditorWidget::setAlwaysOpenLinksInNextSplit(bool b)
{
    d->m_displaySettings.m_openLinksInNextSplit = b;
}

bool TextEditorWidget::alwaysOpenLinksInNextSplit() const
{
    return d->m_displaySettings.m_openLinksInNextSplit;
}

void TextEditorWidget::setMarksVisible(bool b)
{
    d->m_marksVisible = b;
    d->slotUpdateExtraAreaWidth();
}

bool TextEditorWidget::marksVisible() const
{
    return d->m_marksVisible;
}

void TextEditorWidget::setRequestMarkEnabled(bool b)
{
    d->m_requestMarkEnabled = b;
}

bool TextEditorWidget::requestMarkEnabled() const
{
    return d->m_requestMarkEnabled;
}

void TextEditorWidget::setLineSeparatorsAllowed(bool b)
{
    d->m_lineSeparatorsAllowed = b;
}

bool TextEditorWidget::lineSeparatorsAllowed() const
{
    return d->m_lineSeparatorsAllowed;
}

void TextEditorWidgetPrivate::updateCodeFoldingVisible()
{
    const bool visible = m_codeFoldingSupported && m_displaySettings.m_displayFoldingMarkers;
    if (m_codeFoldingVisible != visible) {
        m_codeFoldingVisible = visible;
        slotUpdateExtraAreaWidth();
    }
}

// A bar showing the items asks for their size hints, which the cursor position
// button computes from the editor, so this must not run before q->d is set.
void TextEditorWidgetPrivate::setupToolBar()
{
    m_toolBarItems->addStretch(STRETCH_ID);
    m_toolBarItems->addItem(EDITOR_TOOLS_ID, Tr::tr("Editor Options"), m_toolBar);
    m_toolBarItems->addItem(LINE_ENDING_ID, Tr::tr("Line Endings"), m_fileLineEnding);
    m_toolBarItems->addItem(ENCODING_ID, Tr::tr("Text Encoding"), m_fileEncodingButton);
    m_toolBarItems->addItem(CURSOR_POSITION_ID, Tr::tr("Cursor Position"),
                            m_cursorPositionButton);
    m_toolBarItems->addItem(TAB_SETTINGS_ID, Tr::tr("Tab Settings"), m_tabSettingsButton);
    m_toolBar->installEventFilter(this);
    updateToolBarToolsVisible();
    updateFileLineEndingVisible();
    updateTabSettingsButtonVisible();
}

bool TextEditorWidgetPrivate::addExtraToolBarItem(const Key &before, const Key &id,
                                                  const QString &displayName, QWidget *widget,
                                                  QAction *action, ActionOwnership ownership)
{
    QTC_ASSERT(!Utils::contains(m_extraToolBarItems, id, &ExtraToolBarItem::id)
                   && !m_toolBarItems->itemIds().contains(id),
               return false);
    m_toolBarItems->insertItem(before, id, displayName, widget);
    m_extraToolBarItems.append({id, widget, action, ownership});
    const auto updateVisible = [this, id, action] {
        m_toolBarItems->setItemVisible(id, action->isVisible());
        updateToolBarStretch();
    };
    connect(action, &QAction::changed, this, updateVisible);
    connect(action, &QObject::destroyed, this, [this, id] { removeExtraToolBarItem(id); });
    updateVisible();
    return true;
}

void TextEditorWidgetPrivate::removeExtraToolBarItem(const Key &id)
{
    const qsizetype index = Utils::indexOf(m_extraToolBarItems,
                                           Utils::equal(&ExtraToolBarItem::id, id));
    if (index < 0)
        return;
    const ExtraToolBarItem item = m_extraToolBarItems.takeAt(index);
    m_leftToolBarItems.removeAll(id);
    if (item.action) {
        disconnect(item.action, nullptr, this, nullptr);
        if (item.ownership == ActionOwnership::Owned)
            delete item.action;
    }
    m_toolBarItems->removeItem(id);
    updateToolBarStretch();
}

void TextEditorWidgetPrivate::updateToolBarStretch()
{
    const auto isExpanding = [](const ExtraToolBarItem &item) {
        return item.widget
               && (item.widget->sizePolicy().horizontalPolicy() & QSizePolicy::ExpandFlag);
    };
    // An expanding item takes the place of the stretch, so the user must not hide it.
    const KeyList expandingItems = Utils::transform(Utils::filtered(m_extraToolBarItems,
                                                                    isExpanding),
                                                    &ExtraToolBarItem::id);
    if (expandingItems != m_expandingToolBarItems) {
        m_expandingToolBarItems = expandingItems;
        m_toolBarItems->setPermanentItems(expandingItems);
    }
    const bool hasExpandingItem = Utils::anyOf(m_extraToolBarItems,
                                               [isExpanding](const ExtraToolBarItem &item) {
        return isExpanding(item) && item.action && item.action->isVisible();
    });
    m_toolBarItems->setItemVisible(STRETCH_ID, !hasExpandingItem);
}

void TextEditorWidgetPrivate::updateToolBarToolsVisible()
{
    m_toolBarItems->setItemVisible(EDITOR_TOOLS_ID,
                                   Utils::anyOf(m_toolBar->actions(), &QAction::isVisible));
}

bool TextEditorWidgetPrivate::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_toolBar) {
        switch (event->type()) {
        case QEvent::ActionAdded:
        case QEvent::ActionChanged:
        case QEvent::ActionRemoved:
            updateToolBarToolsVisible();
            break;
        default:
            break;
        }
    }
    return QObject::eventFilter(watched, event);
}

void TextEditorWidgetPrivate::updateFileLineEndingVisible()
{
    m_toolBarItems->setItemVisible(LINE_ENDING_ID, m_displaySettings.m_displayFileLineEnding
                                                       && !q->isReadOnly());
}

void TextEditorWidgetPrivate::updateTabSettingsButtonVisible()
{
    m_toolBarItems->setItemVisible(TAB_SETTINGS_ID, m_displaySettings.m_displayTabSettings
                                                        && !q->isReadOnly());
}

void TextEditorWidgetPrivate::reconfigure()
{
    const QString mimeType = Utils::mimeTypeForFile(m_document->filePath(),
                                                    MimeMatchMode::MatchDefaultAndRemote).name();
    if (m_document->mimeType() == mimeType)
        q->configureGenericHighlighter();
    else
        m_document->setMimeType(mimeType); // triggers configureGenericHighlighter()
}

void TextEditorWidgetPrivate::updateSyntaxInfoBar(const HighlighterHelper::Definitions &definitions,
                                                  const QString &fileName)
{
    Id missing(Constants::INFO_MISSING_SYNTAX_DEFINITION);
    Id multiple(Constants::INFO_MULTIPLE_SYNTAX_DEFINITIONS);
    InfoBar *infoBar = m_document->infoBar();

    if (definitions.isEmpty() && !fileName.isEmpty() && infoBar->canInfoBeAdded(missing)
        && !globalHighlighterSettings().skipUpdateCheck(fileName)) {
        InfoBarEntry info(missing,
                          Tr::tr("A highlight definition was not found for this file. "
                                 "Would you like to download additional highlight definition files?"),
                          InfoBarEntry::GlobalSuppression::Enabled);
        info.addCustomButton(
            Tr::tr("Download Definitions"),
            []() { HighlighterHelper::downloadDefinitions(); },
            {},
            InfoBarEntry::ButtonAction::Hide);

        infoBar->removeInfo(multiple);
        infoBar->addInfo(info);
        return;
    }

    infoBar->removeInfo(multiple);
    infoBar->removeInfo(missing);

    if (definitions.size() > 1) {
        InfoBarEntry info(multiple,
                          Tr::tr("More than one highlight definition was found for this file. "
                                 "Which one should be used to highlight this file?"));
        info.setComboInfo(Utils::transform(definitions, &HighlighterHelper::Definition::name),
                          [this](const InfoBarEntry::ComboInfo &info) {
            this->configureGenericHighlighter(HighlighterHelper::definitionForName(info.displayText));
        });

        info.addCustomButton(
            Tr::tr("Remember My Choice"),
            [this]() { rememberCurrentSyntaxDefinition(); },
            {},
            InfoBarEntry::ButtonAction::Hide);

        infoBar->addInfo(info);
    }
}

void TextEditorWidgetPrivate::removeSyntaxInfoBar()
{
    InfoBar *infoBar = m_document->infoBar();
    infoBar->removeInfo(Constants::INFO_MISSING_SYNTAX_DEFINITION);
    infoBar->removeInfo(Constants::INFO_MULTIPLE_SYNTAX_DEFINITIONS);
}

void TextEditorWidgetPrivate::configureGenericHighlighter(
    const KSyntaxHighlighting::Definition &definition)
{
    if (definition.isValid()) {
        setupFromDefinition(definition);
    } else {
        q->setCodeFoldingSupported(false);
    }

    m_document->resetSyntaxHighlighter([definition] {
        auto highlighter = new Highlighter;
        highlighter->setDefinition(definition);
        return highlighter;
    });

    m_document->setFontSettings(globalFontSettings().data());
}

void TextEditorWidgetPrivate::setupFromDefinition(const KSyntaxHighlighting::Definition &definition)
{
    const TypingSettingsData::CommentPosition commentPosition
        = m_document->typingSettings().m_commentPosition;
    m_commentDefinition.isAfterWhitespace = commentPosition != TypingSettingsData::StartOfLine;
    if (!definition.isValid())
        return;
    m_commentDefinition.singleLine = definition.singleLineCommentMarker();
    m_commentDefinition.multiLineStart = definition.multiLineCommentMarker().first;
    m_commentDefinition.multiLineEnd = definition.multiLineCommentMarker().second;
    if (commentPosition == TypingSettingsData::Automatic) {
        m_commentDefinition.isAfterWhitespace
            = definition.singleLineCommentPosition()
              == KSyntaxHighlighting::CommentPosition::AfterWhitespace;
    }
    q->setCodeFoldingSupported(true);
}

KSyntaxHighlighting::Definition TextEditorWidgetPrivate::currentDefinition()
{
    if (auto *highlighter = qobject_cast<Highlighter *>(m_document->syntaxHighlighter()))
        return highlighter->definition();
    return {};
}

void TextEditorWidgetPrivate::rememberCurrentSyntaxDefinition()
{
    const HighlighterHelper::Definition &definition = currentDefinition();
    if (definition.isValid())
        HighlighterHelper::rememberDefinitionForDocument(definition, m_document.data());
}

void TextEditorWidgetPrivate::openLinkUnderCursor(bool openInNextSplit,
                                                  const std::function<void(bool opened)> &answer)
{
    q->findLinkAt(
        q->textCursor(),
        [openInNextSplit, answer, self = QPointer<TextEditorWidget>(q)](const Link &symbolLink) {
            if (!self)
                return;
            const bool opened = symbolLink.hasValidTarget()
                                && self->openLink(symbolLink, openInNextSplit);
            if (answer)
                answer(opened);
        },
        true,
        openInNextSplit);
}

void TextEditorWidgetPrivate::openTypeUnderCursor(bool openInNextSplit)
{
    q->findTypeAt(
        q->textCursor(),
        [openInNextSplit, self = QPointer<TextEditorWidget>(q)](const Link &symbolLink) {
            if (self)
                self->openLink(symbolLink, openInNextSplit);
        },
        true,
        openInNextSplit);
}

qreal TextEditorWidgetPrivate::charWidth() const
{
    if (m_charWidthCache.first != q->font())
        m_charWidthCache = {q->font(), QFontMetricsF(q->font()).horizontalAdvance("x")};
    return m_charWidthCache.second;
}

qreal TextEditorWidgetPrivate::tabStopDistance() const
{
    const int tabSize = qMax(1, m_document->tabSettings().m_tabSize);
    return QFontMetricsF(q->font()).horizontalAdvance(QString(tabSize, QLatin1Char(' ')));
}

class CarrierWidget : public QWidget
{
public:
    CarrierWidget(TextEditorWidget *textEditorWidget, QWidget *embed)
        : QWidget(textEditorWidget->viewport())
        , m_embed(embed)
        , m_textEditorWidget(textEditorWidget)
    {
        m_layout = new QVBoxLayout(this);
        updateContentMargins();
        m_layout->addWidget(m_embed);

        setFixedWidth(m_textEditorWidget->width() - m_textEditorWidget->extraAreaWidth());
        setFixedHeight(m_embed->minimumSizeHint().height());

        connect(m_textEditorWidget, &TextEditorWidget::resized, this, [this] {
            setFixedWidth(m_textEditorWidget->width() - m_textEditorWidget->extraAreaWidth());
        });

        m_textEditorWidget->viewport()->installEventFilter(this);
    }

    int embedHeight() { return m_embed->sizeHint().height(); }

    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() == QEvent::Resize)
            updateContentMargins();
        return QObject::eventFilter(obj, event);
    }

private:
    void updateContentMargins() {
        bool verticalScrollBarVisible = m_textEditorWidget->verticalScrollBar()->isVisible();
        int verticalScrollBarWidth = m_textEditorWidget->verticalScrollBar()->width();

        // Value 4 here is the liitle space between extraArea (space with line numbers) and code.
        m_layout->setContentsMargins(0, 0, 4 + (verticalScrollBarVisible ? verticalScrollBarWidth : 0), 0);
    }

    QWidget *m_embed;
    TextEditorWidget *m_textEditorWidget;
    QVBoxLayout *m_layout;
};

EmbeddedWidgetInterface::~EmbeddedWidgetInterface()
{
    close();
}

void EmbeddedWidgetInterface::resize()
{
    emit resized();
}

void EmbeddedWidgetInterface::close()
{
    emit closed();
}

void TextEditorWidgetPrivate::forceUpdateScrollbarSize()
{
    // We use resizeEvent here as a workaround as we can't get access to the
    // scrollarea which is a private part of the PlainTextEdit.
    // During the resizeEvent the plain text edit will resize its scrollbars.
    // The TextEditorWidget will also update its scrollbar overlays.
    QResizeEvent event(q->size(), q->size());
    q->resizeEvent(&event);
}

std::unique_ptr<EmbeddedWidgetInterface> TextEditorWidgetPrivate::insertWidget(
    QWidget *widget, int pos)
{
    QPointer<CarrierWidget> carrier = new CarrierWidget(q, widget);
    std::unique_ptr<EmbeddedWidgetInterface> result(new EmbeddedWidgetInterface());

    connect(
        q,
        &TextEditorWidget::embeddedWidgetsShouldClose,
        result.get(),
        &EmbeddedWidgetInterface::shouldClose);

    struct State
    {
        int height = 0;
        QTextCursor cursor;
        QTextBlock block;
    };

    std::shared_ptr<State> pState = std::make_shared<State>();
    pState->cursor = QTextCursor(q->document());
    pState->cursor.setPosition(pos);
    pState->cursor.movePosition(QTextCursor::StartOfBlock);

    auto position = [this, pState, carrier] {
        QTextBlock block = pState->cursor.block();
        QTC_ASSERT(block.isValid(), return);
        auto documentLayout = qobject_cast<TextDocumentLayout *>(q->document()->documentLayout());
        QTC_ASSERT(documentLayout, return);

        TextBlockUserData *userData = TextBlockUserData::userData(block);
        if (block != pState->block) {
            TextBlockUserData *previousUserData = TextBlockUserData::userData(pState->block);
            if (previousUserData && userData != previousUserData) {
                // We have swapped into a different block, remove it from the previous block
                TextBlockUserData::removeEmbeddedWidget(pState->block, carrier);
            }
            TextBlockUserData::addEmbeddedWidget(block, carrier);
            pState->block = block;
            pState->height = 0;
        }

        const int viewHeight = q->editorLayout()->additionalBlockHeight(block, false)
                               - documentLayout->additionalBlockHeight(block, false);
        const QPoint pos
            = q->blockBoundingGeometry(block).translated(q->contentOffset()).topLeft().toPoint()
              + QPoint(0, documentLayout->embeddedWidgetOffset(block, carrier) + viewHeight);

        int h = carrier->embedHeight();
        if (h == pState->height && pos == carrier->pos())
            return;

        carrier->move(pos);
        carrier->setFixedHeight(h);

        pState->height = h;

        emit documentLayout->blockSizeChanged(block);
        documentLayout->scheduleUpdate();
    };

    position();

    connect(widget, &QWidget::destroyed, this, [pState, carrier, this] {
        if (carrier)
            carrier->deleteLater();
        if (!q->document())
            return;
        QTextBlock block = pState->cursor.block();
        TextBlockUserData::removeEmbeddedWidget(block, carrier);
        m_numEmbeddedWidgets--;
        forceUpdateScrollbarSize();
    });
    connect(q->document()->documentLayout(), &QAbstractTextDocumentLayout::update, carrier, position);
    connect(q->editorLayout(), &QAbstractTextDocumentLayout::update, carrier, position);
    connect(q->verticalScrollBar(), &QScrollBar::valueChanged, carrier, position);
    connect(result.get(), &EmbeddedWidgetInterface::resized, carrier, [position, this]() {
        position();
        forceUpdateScrollbarSize();
    });
    connect(result.get(), &EmbeddedWidgetInterface::closed, this, [this, carrier] {
        if (carrier)
            carrier->deleteLater();
        QAbstractTextDocumentLayout *layout = q->document()->documentLayout();
        QTimer::singleShot(0, layout, [layout] { emit layout->update(); });
    });

    m_numEmbeddedWidgets++;

    carrier->show();

    forceUpdateScrollbarSize();
    return result;
}

void TextEditorWidgetPrivate::registerActions()
{
    using namespace Core::Constants;
    using namespace TextEditor::Constants;

    ActionBuilder(this, Constants::COMPLETE_THIS)
        .setContext(m_editorContext)
        .addOnTriggered(this, [this] { q->invokeAssist(Completion); });

    ActionBuilder(this, Constants::FUNCTION_HINT)
        .setContext(m_editorContext)
        .addOnTriggered(this, [this] { q->invokeAssist(FunctionHint); });

    ActionBuilder(this, Constants::QUICKFIX_THIS)
        .setContext(m_editorContext)
        .addOnTriggered(this, [this] { q->invokeAssist(QuickFix); });

    ActionBuilder(this, Constants::SHOWCONTEXTMENU)
        .setContext(m_editorContext)
        .addOnTriggered(this, [this] { q->showContextMenu(); });

    m_undoAction = ActionBuilder(this, UNDO)
                       .setContext(m_editorContext)
                       .addOnTriggered([this] { q->undo(); })
                       .setScriptable(true)
                       .contextAction();
    m_redoAction = ActionBuilder(this, REDO)
                       .setContext(m_editorContext)
                       .addOnTriggered([this] { q->redo(); })
                       .setScriptable(true)
                       .contextAction();
    m_copyAction = ActionBuilder(this, COPY)
                       .setContext(m_editorContext)
                       .addOnTriggered([this] { q->copy(); })
                       .setScriptable(true)
                       .contextAction();
    m_cutAction = ActionBuilder(this, CUT)
                      .setContext(m_editorContext)
                      .addOnTriggered([this] { q->cut(); })
                      .setScriptable(true)
                      .contextAction();
    m_modifyingActions << ActionBuilder(this, PASTE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->paste(); })
                              .setScriptable(true)
                              .contextAction();

    ActionBuilder(this, SELECTALL)
        .setContext(m_editorContext)
        .setScriptable(true)
        .addOnTriggered([this] { q->selectAll(); });
    ActionBuilder(this, GOTO).setContext(m_editorContext).addOnTriggered([] {
        LocatorManager::showFilter(lineNumberFilter());
    });
    ActionBuilder(this, PRINT)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->print(ICore::printer()); })
        .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_LINE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteLine(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_LINES)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteLines(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_END_OF_LINE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteEndOfLine(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_END_OF_WORD)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteEndOfWord(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_END_OF_WORD_CAMEL_CASE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteEndOfWordCamelCase(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_START_OF_LINE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteStartOfLine(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_START_OF_WORD)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteStartOfWord(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DELETE_START_OF_WORD_CAMEL_CASE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->deleteStartOfWordCamelCase(); })
                              .setScriptable(true)
                              .contextAction();
    ActionBuilder(this, GOTO_BLOCK_START_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoBlockStartWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_BLOCK_END_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoBlockEndWithSelection(); })
        .setScriptable(true);
    m_modifyingActions << ActionBuilder(this, MOVE_LINE_UP)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->moveLineUp(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, MOVE_LINE_DOWN)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->moveLineDown(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, COPY_LINE_UP)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->copyLineUp(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, COPY_LINE_DOWN)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->copyLineDown(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, JOIN_LINES)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->joinLines(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, INSERT_LINE_ABOVE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->insertLineAbove(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, INSERT_LINE_BELOW)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->insertLineBelow(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, SWITCH_UTF8BOM)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->switchUtf8bom(); })
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, INDENT)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->indent(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, UNINDENT)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->unindent(); })
                              .setScriptable(true)
                              .contextAction();
    m_followSymbolAction = ActionBuilder(this, FOLLOW_SYMBOL_UNDER_CURSOR)
                               .setContext(m_editorContext)
                               .addOnTriggered([this] { q->openLinkUnderCursor(); })
                               .contextAction();
    m_followSymbolInNextSplitAction = ActionBuilder(this, FOLLOW_SYMBOL_UNDER_CURSOR_IN_NEXT_SPLIT)
                                          .setContext(m_editorContext)
                                          .addOnTriggered(
                                              [this] { q->openLinkUnderCursorInNextSplit(); })
                                          .contextAction();
    m_followToTypeAction = ActionBuilder(this, FOLLOW_SYMBOL_TO_TYPE)
                               .setContext(m_editorContext)
                               .addOnTriggered([this] { q->openTypeUnderCursor(); })
                               .contextAction();
    m_followToTypeInNextSplitAction = ActionBuilder(this, FOLLOW_SYMBOL_TO_TYPE_IN_NEXT_SPLIT)
                                          .setContext(m_editorContext)
                                          .addOnTriggered(
                                              [this] { q->openTypeUnderCursorInNextSplit(); })
                                          .contextAction();
    m_findUsageAction = ActionBuilder(this, FIND_USAGES)
                            .setContext(m_editorContext)
                            .addOnTriggered([this] { q->findUsages(); })
                            .contextAction();
    m_renameSymbolAction = ActionBuilder(this, RENAME_SYMBOL)
                               .setContext(m_editorContext)
                               .addOnTriggered([this] { q->renameSymbolUnderCursor(); })
                               .contextAction();
    m_jumpToFileAction = ActionBuilder(this, JUMP_TO_FILE_UNDER_CURSOR)
                             .setContext(m_editorContext)
                             .addOnTriggered([this] { q->openLinkUnderCursor(); })
                             .contextAction();
    m_jumpToFileInNextSplitAction = ActionBuilder(this, JUMP_TO_FILE_UNDER_CURSOR_IN_NEXT_SPLIT)
                                        .setContext(m_editorContext)
                                        .addOnTriggered(
                                            [this] { q->openLinkUnderCursorInNextSplit(); })
                                        .contextAction();
    m_openCallHierarchyAction = ActionBuilder(this, OPEN_CALL_HIERARCHY)
                                    .setContext(m_editorContext)
                                    .addOnTriggered([this] { q->openCallHierarchy(); })
                                    .setScriptable(true)
                                    .contextAction();
    m_openTypeHierarchyAction = ActionBuilder(this, OPEN_TYPE_HIERARCHY)
                                    .setContext(m_editorContext)
                                    .addOnTriggered([] {
                                        updateTypeHierarchy(NavigationWidget::activateSubWidget(
                                            Constants::TYPE_HIERARCHY_FACTORY_ID, Side::Left));
                                    })
                                    .setScriptable(true)
                                    .contextAction();
    ActionBuilder(this, VIEW_PAGE_UP)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->viewPageUp(); })
        .setScriptable(true);
    ActionBuilder(this, VIEW_PAGE_DOWN)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->viewPageDown(); })
        .setScriptable(true);
    ActionBuilder(this, VIEW_LINE_UP)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->viewLineUp(); })
        .setScriptable(true);
    ActionBuilder(this, VIEW_LINE_DOWN)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->viewLineDown(); })
        .setScriptable(true);

    ActionBuilder(this, SELECT_ENCODING).setContext(m_editorContext).addOnTriggered([this] {
        q->selectEncoding();
    });
    m_modifyingActions << ActionBuilder(this, CIRCULAR_PASTE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->circularPaste(); })
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, NO_FORMAT_PASTE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->pasteWithoutFormat(); })
                              .setScriptable(true)
                              .contextAction();

    m_autoIndentAction = ActionBuilder(this, AUTO_INDENT_SELECTION)
                             .setContext(m_editorContext)
                             .addOnTriggered([this] { q->autoIndent(); })
                             .setScriptable(true)
                             .contextAction();
    m_autoFormatAction = ActionBuilder(this, AUTO_FORMAT_SELECTION)
                             .setContext(m_editorContext)
                             .addOnTriggered([this] { q->autoFormat(); })
                             .setScriptable(true)
                             .contextAction();
    m_modifyingActions << ActionBuilder(this, REWRAP_PARAGRAPH)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->rewrapParagraph(); })
                              .setScriptable(true)
                              .contextAction();
    m_visualizeWhitespaceAction = ActionBuilder(this, VISUALIZE_WHITESPACE)
                                      .setContext(m_editorContext)
                                      .setCheckable(true)
                                      .addOnToggled(
                                          this,
                                          [this](bool checked) {
                                              DisplaySettingsData ds = q->displaySettings();
                                              ds.m_visualizeWhitespace = checked;
                                              q->setDisplaySettings(ds);
                                          })
                                      .contextAction();
    m_modifyingActions << ActionBuilder(this, CLEAN_WHITESPACE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->cleanWhitespace(); })
                              .setScriptable(true)
                              .contextAction();
    m_textWrappingAction = ActionBuilder(this, TEXT_WRAPPING)
                               .setContext(m_editorContext)
                               .setCheckable(true)
                               .addOnToggled(
                                   this,
                                   [this](bool checked) {
                                       DisplaySettingsData ds = q->displaySettings();
                                       ds.m_textWrapping = checked;
                                       q->setDisplaySettings(ds);
                                   })
                               .contextAction();
    m_unCommentSelectionAction = ActionBuilder(this, UN_COMMENT_SELECTION)
                                     .setContext(m_editorContext)
                                     .addOnTriggered([this] { q->unCommentSelection(); })
                                     .setScriptable(true)
                                     .contextAction();
    m_modifyingActions << ActionBuilder(this, CUT_LINE)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->cutLine(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, CUT_LINES)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->cutLines(); })
                              .setScriptable(true)
                              .contextAction();
    ActionBuilder(this, COPY_LINE)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->copyLine(); })
        .setScriptable(true);
    ActionBuilder(this, COPY_LINES)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->copyLines(); })
        .setScriptable(true);
    m_copyHtmlAction = ActionBuilder(this, COPY_WITH_HTML)
                           .setContext(m_editorContext)
                           .addOnTriggered([this] { q->copyWithHtml(); })
                           .setScriptable(true)
                           .contextAction();
    ActionBuilder(this, ADD_CURSORS_TO_LINE_ENDS)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->addCursorsToLineEnds(); })
        .setScriptable(true);
    ActionBuilder(this, ADD_SELECT_NEXT_FIND_MATCH)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->addSelectionNextFindMatch(); })
        .setScriptable(true);
    m_modifyingActions << ActionBuilder(this, DUPLICATE_SELECTION)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->duplicateSelection(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, DUPLICATE_SELECTION_AND_COMMENT)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->duplicateSelectionAndComment(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, UPPERCASE_SELECTION)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->uppercaseSelection(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, LOWERCASE_SELECTION)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->lowercaseSelection(); })
                              .setScriptable(true)
                              .contextAction();
    m_modifyingActions << ActionBuilder(this, SORT_LINES)
                              .setContext(m_editorContext)
                              .addOnTriggered([this] { q->sortLines(); })
                              .setScriptable(true)
                              .contextAction();
    ActionBuilder(this, FOLD)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->foldCurrentBlock(); })
        .setScriptable(true);
    ActionBuilder(this, UNFOLD)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->unfoldCurrentBlock(); })
        .setScriptable(true);
    ActionBuilder(this, FOLD_RECURSIVELY)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->fold(q->textCursor().block(), true); })
        .setScriptable(true);
    ActionBuilder(this, UNFOLD_RECURSIVELY)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->unfold(q->textCursor().block(), true); })
        .setScriptable(true);
    m_unfoldAllAction = ActionBuilder(this, UNFOLD_ALL)
                            .setContext(m_editorContext)
                            .addOnTriggered([this] { q->toggleFoldAll(); })
                            .setScriptable(true)
                            .contextAction();
    ActionBuilder(this, Core::Constants::ZOOM_IN).setContext(m_editorContext).addOnTriggered([this] {
        q->increaseFontZoom();
    });
    ActionBuilder(this, Core::Constants::ZOOM_OUT).setContext(m_editorContext).addOnTriggered([this] {
        q->decreaseFontZoom();
    });
    ActionBuilder(this, Core::Constants::ZOOM_RESET)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->zoomReset(); });
    ActionBuilder(this, GOTO_BLOCK_START)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoBlockStart(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_BLOCK_END)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoBlockEnd(); })
        .setScriptable(true);
    ActionBuilder(this, SELECT_BLOCK_UP)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->selectBlockUp(); })
        .setScriptable(true);
    ActionBuilder(this, SELECT_BLOCK_DOWN)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->selectBlockDown(); })
        .setScriptable(true);
    ActionBuilder(this, SELECT_WORD_UNDER_CURSOR)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->selectWordUnderCursor(); })
        .setScriptable(true);
    ActionBuilder(this, CLEAR_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->clearSelection(); })
        .setScriptable(true);

    ActionBuilder(this, GOTO_DOCUMENT_START)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoDocumentStart(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_DOCUMENT_END)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoDocumentEnd(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_LINE_START)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoLineStart(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_LINE_END)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoLineEnd(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_LINE)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextLine(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_LINE)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousLine(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_CHARACTER)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousCharacter(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_CHARACTER)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextCharacter(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_WORD)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousWord(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_WORD)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextWord(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_WORD_CAMEL_CASE)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousWordCamelCase(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_WORD_CAMEL_CASE)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextWordCamelCase(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_PARAGRAPH)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousParagraph(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_PARAGRAPH)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextParagraph(); })
        .setScriptable(true);

    ActionBuilder(this, GOTO_LINE_START_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoLineStartWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_LINE_END_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoLineEndWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_LINE_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextLineWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_LINE_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousLineWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_CHARACTER_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousCharacterWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_CHARACTER_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextCharacterWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_WORD_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousWordWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_WORD_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextWordWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_WORD_CAMEL_CASE_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousWordCamelCaseWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_WORD_CAMEL_CASE_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextWordCamelCaseWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_PREVIOUS_PARAGRAPH_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoPreviousParagraphWithSelection(); })
        .setScriptable(true);
    ActionBuilder(this, GOTO_NEXT_PARAGRAPH_WITH_SELECTION)
        .setContext(m_editorContext)
        .addOnTriggered([this] { q->gotoNextParagraphWithSelection(); })
        .setScriptable(true);

    m_suggestionActions <<
        ActionBuilder(this, SUGGESTION_APPLY)
            .setContext(m_editorContext)
            .setText(Tr::tr("Apply"))
            .setToolTip(Tr::tr("Apply the current suggestion."))
            .addOnTriggered([this] {
                if (TextSuggestion *s = q->currentSuggestion())
                    s->apply();
            })
            .setScriptable(true)
            .setDefaultKeySequence(QKeySequence(Qt::Key_Tab))
            .setEnabled(false)
            .contextAction();

    m_suggestionActions <<
        ActionBuilder(this, SUGGESTION_APPLY_WORD)
            .setContext(m_editorContext)
            .setText(Tr::tr("Apply one Word"))
            .setToolTip(Tr::tr("Apply one word of the current suggestion."))
            .addOnTriggered([this] {
                if (TextSuggestion *s = q->currentSuggestion())
                    s->applyWord(q);
            })
            .setScriptable(true)
            .setDefaultKeySequence(QKeySequence(QKeySequence::MoveToNextWord))
            .setEnabled(false)
            .contextAction();

    m_suggestionActions <<
        ActionBuilder(this, SUGGESTION_APPLY_LINE)
            .setContext(m_editorContext)
            .setText(Tr::tr("Apply Line"))
            .setToolTip(Tr::tr("Apply one line of the current suggestion."))
            .addOnTriggered([this] {
                if (TextSuggestion *s = q->currentSuggestion())
                    s->applyLine(q);
            })
            .setScriptable(true)
            .setDefaultKeySequence(
                QKeyCombination(Qt::ShiftModifier, Qt::Key_Tab))
            .setEnabled(false)
            .contextAction();

    // Collect additional modifying actions so we can check for them inside a readonly file
    // and disable them
    m_modifyingActions << m_autoIndentAction;
    m_modifyingActions << m_autoFormatAction;
    m_modifyingActions << m_unCommentSelectionAction;

    updateOptionalActions();
}

void TextEditorWidgetPrivate::updateActions()
{
    bool isWritable = !q->isReadOnly();
    for (QAction *a : std::as_const(m_modifyingActions))
        a->setEnabled(isWritable);
    m_unCommentSelectionAction->setEnabled((m_optionalActionMask & OptionalActions::UnCommentSelection) && isWritable);
    m_visualizeWhitespaceAction->setEnabled(q);
    if (globalFontSettings().lineSpacing() == 100) {
        m_textWrappingAction->setEnabled(q);
    } else {
        m_textWrappingAction->setEnabled(false);
        m_textWrappingAction->setChecked(false);
    }
    m_visualizeWhitespaceAction->setChecked(m_displaySettings.m_visualizeWhitespace);
    m_textWrappingAction->setChecked(m_displaySettings.m_textWrapping);

    updateRedoAction();
    updateUndoAction();
    updateCopyAction(q->textCursor().hasSelection());
    updateOptionalActions();
}

void TextEditorWidgetPrivate::updateOptionalActions()
{
    using namespace OptionalActions;
    m_followSymbolAction->setEnabled(m_optionalActionMask & FollowSymbolUnderCursor);
    m_followSymbolInNextSplitAction->setEnabled(m_optionalActionMask & FollowSymbolUnderCursor);
    m_followToTypeAction->setEnabled(m_optionalActionMask & FollowTypeUnderCursor);
    m_followToTypeInNextSplitAction->setEnabled(m_optionalActionMask & FollowTypeUnderCursor);
    m_findUsageAction->setEnabled(m_optionalActionMask & FindUsage);
    m_jumpToFileAction->setEnabled(m_optionalActionMask & JumpToFileUnderCursor);
    m_jumpToFileInNextSplitAction->setEnabled(m_optionalActionMask & JumpToFileUnderCursor);
    m_unfoldAllAction->setEnabled(m_optionalActionMask & UnCollapseAll);
    m_renameSymbolAction->setEnabled(m_optionalActionMask & RenameSymbol);
    m_openCallHierarchyAction->setEnabled(m_optionalActionMask & CallHierarchy);
    m_openTypeHierarchyAction->setEnabled(m_optionalActionMask & TypeHierarchy);

    bool formatEnabled = (m_optionalActionMask & OptionalActions::Format)
                         && !q->isReadOnly();
    m_autoIndentAction->setEnabled(formatEnabled);
    m_autoFormatAction->setEnabled(formatEnabled);
}

void TextEditorWidgetPrivate::updateRedoAction()
{
    m_redoAction->setEnabled(q->isRedoAvailable());
}

void TextEditorWidgetPrivate::updateUndoAction()
{
    m_undoAction->setEnabled(q->isUndoAvailable());
}

void TextEditorWidgetPrivate::updateCopyAction(bool hasCopyableText)
{
    if (m_cutAction)
        m_cutAction->setEnabled(hasCopyableText && !q->isReadOnly());
    if (m_copyAction)
        m_copyAction->setEnabled(hasCopyableText);
    if (m_copyHtmlAction)
        m_copyHtmlAction->setEnabled(hasCopyableText);
}

bool TextEditorWidget::codeFoldingVisible() const
{
    return d->m_codeFoldingVisible;
}

/**
 * Sets whether code folding is supported by the syntax highlighter. When not
 * supported (the default), this makes sure the code folding is not shown.
 *
 * Needs to be called before calling setCodeFoldingVisible.
 */
void TextEditorWidget::setCodeFoldingSupported(bool b)
{
    d->m_codeFoldingSupported = b;
    d->updateCodeFoldingVisible();
}

bool TextEditorWidget::codeFoldingSupported() const
{
    return d->m_codeFoldingSupported;
}

void TextEditorWidget::setMouseNavigationEnabled(bool b)
{
    d->m_behaviorSettings.m_mouseNavigation = b;
}

bool TextEditorWidget::mouseNavigationEnabled() const
{
    return d->m_behaviorSettings.m_mouseNavigation;
}

void TextEditorWidget::setMouseHidingEnabled(bool b)
{
    d->m_behaviorSettings.m_mouseHiding = b;
}

bool TextEditorWidget::mouseHidingEnabled() const
{
    return Utils::HostOsInfo::isMacHost() ? false : d->m_behaviorSettings.m_mouseHiding;
}

void TextEditorWidget::setScrollWheelZoomingEnabled(bool b)
{
    d->m_behaviorSettings.m_scrollWheelZooming = b;
}

bool TextEditorWidget::scrollWheelZoomingEnabled() const
{
    return d->m_behaviorSettings.m_scrollWheelZooming;
}

void TextEditorWidget::setCamelCaseNavigationEnabled(bool b)
{
    d->m_behaviorSettings.m_camelCaseNavigation = b;
}

bool TextEditorWidget::camelCaseNavigationEnabled() const
{
    return d->m_behaviorSettings.m_camelCaseNavigation;
}

void TextEditorWidget::setRevisionsVisible(bool b)
{
    d->m_revisionsVisible = b;
    d->slotUpdateExtraAreaWidth();
}

bool TextEditorWidget::revisionsVisible() const
{
    return d->m_revisionsVisible;
}

void TextEditorWidget::setVisibleWrapColumn(int column)
{
    d->m_visibleWrapColumn = column;
    viewport()->update();
}

int TextEditorWidget::visibleWrapColumn() const
{
    return d->m_visibleWrapColumn;
}

void TextEditorWidget::setAutoCompleter(AutoCompleter *autoCompleter)
{
    d->m_autoCompleter.reset(autoCompleter);
}

AutoCompleter *TextEditorWidget::autoCompleter() const
{
    return d->m_autoCompleter.data();
}

//
// TextEditorWidgetPrivate
//

bool TextEditorWidgetPrivate::snippetCheckCursor(const QTextCursor &cursor)
{
    if (!m_snippetOverlay.isVisible() || m_snippetOverlay.isEmpty())
        return false;

    QTextCursor start = cursor;
    start.setPosition(cursor.selectionStart());
    QTextCursor end = cursor;
    end.setPosition(cursor.selectionEnd());
    if (!m_snippetOverlay.hasCursorInSelection(start)
        || !m_snippetOverlay.hasCursorInSelection(end)
        || m_snippetOverlay.hasFirstSelectionBeginMoved()) {
        m_snippetOverlay.accept();
        return false;
    }
    return true;
}

void TextEditorWidgetPrivate::snippetTabOrBacktab(bool forward)
{
    if (!m_snippetOverlay.isVisible() || m_snippetOverlay.isEmpty())
        return;
    QTextCursor cursor = forward ? m_snippetOverlay.nextSelectionCursor(q->textCursor())
                                 : m_snippetOverlay.previousSelectionCursor(q->textCursor());
    q->setTextCursor(cursor);
    if (m_snippetOverlay.isFinalSelection(cursor))
        finishSnippet();
    else
        showSnippetChoices(cursor);
}

void TextEditorWidgetPrivate::finishSnippet()
{
    const QList<QTextCursor> finalCursors = m_snippetOverlay.finalSelectionCursors();
    m_snippetOverlay.accept();
    if (finalCursors.size() > 1)
        q->setMultiTextCursor(MultiTextCursor(finalCursors));
}

void TextEditorWidgetPrivate::showSnippetChoices(const QTextCursor &cursor)
{
    if (m_snippetOverlay.choicesForCursor(cursor).size() < 2)
        return;
    // Snippets applied by a completion item would get their popup closed together with
    // the completion, so show it after the completion has been processed.
    QMetaObject::invokeMethod(q, [this] {
        const QTextCursor cursor = q->textCursor();
        if (!m_snippetOverlay.isVisible() || !m_snippetOverlay.hasCursorInSelection(cursor))
            return;
        const QStringList choices = m_snippetOverlay.choicesForCursor(cursor);
        if (choices.size() < 2)
            return;
        m_snippetChoiceAssistProvider.setChoices(choices);
        q->invokeAssist(Completion, &m_snippetChoiceAssistProvider);
    }, Qt::QueuedConnection);
}

void TextEditorWidgetPrivate::applySnippetChoice(const QString &choice)
{
    if (!m_snippetOverlay.isVisible())
        return;
    QTextCursor cursor = m_snippetOverlay.selectionCursor(q->textCursor());
    if (cursor.isNull())
        return;
    cursor.insertText(choice);
    q->setTextCursor(cursor);
    m_snippetOverlay.updateEquivalentSelections(cursor);
}

QString TextEditorWidgetPrivate::snippetGroupId() const
{
    if (ICodeStylePreferencesFactory *factory = codeStyleFactory(m_tabSettingsId)) {
        const QString groupId = factory->snippetGroupId();
        if (!groupId.isEmpty())
            return groupId;
    }
    return Constants::TEXT_SNIPPET_GROUP_ID;
}

bool TextEditorWidgetPrivate::expandSnippetTrigger()
{
    const QTextCursor cursor = q->textCursor();
    if (cursor.hasSelection() || q->multiTextCursor().hasMultipleCursors())
        return false;

    const QTextBlock block = cursor.block();
    const QString text = block.text();
    const int column = cursor.positionInBlock();
    if (column < text.size() && Snippet::isTriggerChar(text.at(column)))
        return false;
    int start = column;
    while (start > 0 && Snippet::isTriggerChar(text.at(start - 1)))
        --start;
    if (start == column)
        return false;
    const QString trigger = text.mid(start, column - start);
    const int basePosition = block.position() + start;

    const QString groupId = snippetGroupId();
    SnippetAssistCollector collector(groupId, {});
    collector.setTriggerFilter(trigger);
    const QList<AssistProposalItemInterface *> items = collector.collect();
    const qsizetype count = items.size();
    if (count == 1)
        items.first()->apply(q, basePosition);
    qDeleteAll(items);
    if (count == 0)
        return false;
    if (count == 1)
        return true;

    m_snippetTriggerProvider.setGroupId(groupId);
    m_snippetTriggerProvider.setTrigger(trigger);
    m_snippetTriggerProvider.setBasePosition(basePosition);
    q->invokeAssist(Completion, &m_snippetTriggerProvider);
    return true;
}

// Calculate global position for a tooltip considering the left extra area.
QPoint TextEditorWidget::toolTipPosition(const QTextCursor &c) const
{
    const QPoint cursorPos = mapToGlobal(cursorRect(c).bottomRight() + QPoint(1,1));
    return cursorPos + QPoint(d->m_extraArea->width(), HostOsInfo::isWindowsHost() ? -24 : -16);
}

void TextEditorWidget::showTextMarksToolTip(const QPoint &pos,
                                            const TextMarks &marks,
                                            const TextMark *mainTextMark) const
{
    d->showTextMarksToolTip(pos, marks, mainTextMark);
}

// hoveredPosition is the position of the character under the mouse, which can differ from the
// closest cursor position, or -1 to use the character after the cursor.
void TextEditorWidgetPrivate::processTooltipRequest(const QTextCursor &c, int hoveredPosition)
{
    const QPoint toolTipPoint = q->toolTipPosition(c);
    bool handled = false;
    emit q->tooltipOverrideRequested(q, toolTipPoint, c.position(), &handled);
    if (handled)
        return;

    const auto callback = [toolTipPoint](TextEditorWidget *widget, BaseHoverHandler *handler, int) {
        handler->showToolTip(widget, toolTipPoint);
    };
    // The label of a scope end comes after whatever a hover handler or a receiver of
    // tooltipRequested has to say.
    if (hoveredPosition < 0)
        hoveredPosition = c.position();
    const auto fallback = [this, toolTipPoint, position = c.position(), hoveredPosition](
                              TextEditorWidget *widget) {
        bool shown = false;
        const QMetaObject::Connection connection
            = connect(ToolTip::instance(), &ToolTip::shown, this, [&shown] { shown = true; });
        emit widget->tooltipRequested(toolTipPoint, position);
        disconnect(connection);
        if (!shown)
            processScopeEndTooltipRequest(widget->document()->findBlock(position),
                                          hoveredPosition,
                                          toolTipPoint);
    };
    m_hoverHandlerRunner.startChecking(c, callback, fallback);
}

void TextEditorWidgetPrivate::updateHoveredBlock(int blockNumber)
{
    if (m_hoveredBlockNumber == blockNumber)
        return;
    const int previous = m_hoveredBlockNumber;
    m_hoveredBlockNumber = blockNumber;
    updateBlockRow(previous);
    updateBlockRow(blockNumber);
}

void TextEditorWidgetPrivate::updateBlockRow(int blockNumber)
{
    const QTextBlock block = q->document()->findBlockByNumber(blockNumber);
    if (!block.isValid())
        return;
    const QRectF rect = q->blockBoundingGeometry(block).translated(q->contentOffset());
    q->viewport()->update(QRect(0, int(rect.top()), q->viewport()->width(),
                                int(rect.height()) + 1));
}

bool TextEditorWidgetPrivate::processScopeEndTooltipRequest(const QTextBlock &block,
                                                            int hoveredPosition,
                                                            const QPoint &globalPos) const
{
    if (!m_displaySettings.m_displayScopeEnds)
        return false;
    const QString label = q->scopeEndLabel(block, hoveredPosition - block.position());
    if (label.isEmpty())
        return false;
    ToolTip::show(globalPos, label, Qt::PlainText, q);
    return true;
}

bool TextEditorWidgetPrivate::processAnnotaionTooltipRequest(const QTextBlock &block,
                                                             const QPoint &pos) const
{
    TextBlockUserData *blockUserData = TextBlockUserData::textUserData(block);
    if (!blockUserData)
        return false;

    for (const AnnotationRect &annotationRect : m_annotationRects[block.blockNumber()]) {
        if (!annotationRect.rect.contains(pos))
            continue;
        showTextMarksToolTip(q->mapToGlobal(pos), blockUserData->marks(), annotationRect.mark);
        return true;
    }
    return false;
}

bool TextEditorWidget::viewportEvent(QEvent *event)
{
    d->m_contentsChanged = false;
    // The line numbers and the scroll bar are outside of the viewport, but not of the editor.
    if (event->type() == QEvent::Leave)
        d->updateHoveredBlock(-1);
    if (event->type() == QEvent::ToolTip) {
        if (QApplication::keyboardModifiers() & Qt::ControlModifier
                || (!(QApplication::keyboardModifiers() & Qt::ShiftModifier)
                    && d->m_behaviorSettings.m_constrainHoverTooltips)) {
            // Tooltips should be eaten when either control is pressed (so they don't get in the
            // way of code navigation) or if they are in constrained mode and shift is not pressed.
            return true;
        }
        const QHelpEvent *he = static_cast<QHelpEvent*>(event);
        const QPoint &pos = he->pos();

        RefactorMarker refactorMarker = d->m_refactorOverlay.markerAt(pos);
        if (refactorMarker.isValid() && !refactorMarker.tooltip.isEmpty()) {
            ToolTip::show(he->globalPos(), refactorMarker.tooltip,
                          viewport(), {}, refactorMarker.rect);
            return true;
        }

        if (const std::optional<InlayHintChipRect> chip = d->inlayHintAt(pos)) {
            if (!chip->hint.tooltip.isEmpty()) {
                ToolTip::show(he->globalPos(),
                              chip->hint.tooltip,
                              chip->hint.tooltipFormat,
                              viewport(),
                              {},
                              chip->rect.toAlignedRect());
                return true;
            }
            if (inlayHintDisplayLabel(chip->hint) != chip->hint.label) {
                ToolTip::show(he->globalPos(),
                              chip->hint.label,
                              Qt::PlainText,
                              viewport(),
                              {},
                              chip->rect.toAlignedRect());
                return true;
            }
        }

        QTextCursor tc = cursorForPosition(pos);
        QTextBlock block = tc.block();
        const QTextLine line = editorLayout()->blockLayout(block)->lineForTextPosition(
            tc.positionInBlock());
        QTC_CHECK(line.isValid());
        // Only handle tool tip for text cursor if mouse is within the block for the text cursor,
        // and not if the mouse is e.g. in the empty space behind a short line.
        if (line.isValid()) {
            const QRectF blockGeometry = blockBoundingGeometry(block).translated(contentOffset());
            const int width = block == d->m_suggestionBlock ? blockGeometry.width()
                                                            : line.naturalTextRect().right();
            if (pos.x() <= blockGeometry.left() + width) {
                const int hoveredPosition
                    = block.position()
                      + line.xToCursor(pos.x() - blockGeometry.left(), QTextLine::CursorOnCharacter);
                d->processTooltipRequest(tc, hoveredPosition);
                return true;
            } else if (d->processAnnotaionTooltipRequest(block, pos)) {
                return true;
            }
            ToolTip::hide();
        }
    }
    return PlainTextEdit::viewportEvent(event);
}


void TextEditorWidget::resizeEvent(QResizeEvent *e)
{
    PlainTextEdit::resizeEvent(e);
    QRect cr = rect();
    d->m_extraArea->setGeometry(
        QStyle::visualRect(layoutDirection(), cr,
                           QRect(cr.left() + frameWidth(), cr.top() + frameWidth(),
                                 extraAreaWidth(), cr.height() - 2 * frameWidth())));
    d->adjustScrollBarRanges();
    d->updateCurrentLineInScrollbar();
    emit resized();
}

QRect TextEditorWidgetPrivate::foldBox()
{
    if (m_highlightBlocksInfo.isEmpty() || extraAreaHighlightFoldedBlockNumber < 0)
        return {};

    QTextBlock begin = q->document()->findBlockByNumber(m_highlightBlocksInfo.open.last());

    QTextBlock end = q->document()->findBlockByNumber(m_highlightBlocksInfo.close.first());
    if (!begin.isValid() || !end.isValid())
        return {};
    QRectF br = q->blockBoundingGeometry(begin).translated(q->contentOffset());
    QRectF er = q->blockBoundingGeometry(end).translated(q->contentOffset());


    if (globalFontSettings().lineSpacing() == 100) {
        return QRect(m_extraArea->width() - foldBoxWidth(q->fontMetrics()),
                     int(br.top()),
                     foldBoxWidth(q->fontMetrics()),
                     int(er.bottom() - br.top()));
    }

    return QRect(m_extraArea->width() - foldBoxWidth(),
                 int(br.top()),
                 foldBoxWidth(),
                 int(er.bottom() - br.top()));
}

QTextBlock TextEditorWidgetPrivate::foldedBlockAt(const QPoint &pos, QRect *box) const
{
    QPointF offset = q->contentOffset();
    QTextBlock block = q->firstVisibleBlock();
    qreal top = q->blockBoundingGeometry(block).translated(offset).top();
    qreal bottom = top + q->blockBoundingRect(block).height();

    int viewportHeight = q->viewport()->height();

    while (block.isValid() && top <= viewportHeight) {
        QTextBlock nextBlock = block.next();
        if (block.isVisible() && isBlockVisibleInEditor(block) && bottom >= 0
            && q->replacementVisible(block.blockNumber())) {
            if (nextBlock.isValid() && !nextBlock.isVisible()) {
                QTextLayout *layout = q->editorLayout()->blockLayout(block);
                QTextLine line = layout->lineAt(layout->lineCount()-1);
                QRectF lineRect = line.naturalTextRect().translated(offset.x(), top);
                lineRect.adjust(0, 0, -1, -1);

                QString replacement = QLatin1String(" {") + q->foldReplacementText(block)
                        + QLatin1String("}; ");

                QRectF collapseRect(lineRect.right() + 12,
                                    lineRect.top(),
                                    q->fontMetrics().horizontalAdvance(replacement),
                                    lineRect.height());
                if (collapseRect.contains(pos)) {
                    QTextBlock result = block;
                    if (box)
                        *box = collapseRect.toAlignedRect();
                    return result;
                } else {
                    block = nextBlock;
                    while (nextBlock.isValid() && !nextBlock.isVisible()) {
                        block = nextBlock;
                        nextBlock = block.next();
                    }
                }
            }
        }

        block = nextBlock;
        top = bottom;
        bottom = top + q->blockBoundingRect(block).height();
    }
    return QTextBlock();
}

void TextEditorWidgetPrivate::highlightSearchResults(const QTextBlock &block, const PaintEventData &data) const
{
    if (m_searchExpr.pattern().isEmpty())
        return;

    int blockPosition = block.position();

    QTextCursor cursor = q->textCursor();
    QString text = block.text();
    text.replace(QChar::Nbsp, QLatin1Char(' '));
    int idx = 0;
    int l = 0;

    const int left = data.viewportRect.left() - int(data.mainLayoutOffset.x());
    const int right = data.viewportRect.right() - int(data.mainLayoutOffset.x());
    const int top = data.viewportRect.top() - int(data.mainLayoutOffset.y());
    const int bottom = data.viewportRect.bottom() - int(data.mainLayoutOffset.y());
    const QColor &searchResultColor = m_document->fontSettings()
            .toTextCharFormat(C_SEARCH_RESULT).background().color().darker(120);

    while (idx < text.size()) {
        const QRegularExpressionMatch match = m_searchExpr.match(text, idx + l);
        if (!match.hasMatch())
            break;
        idx = match.capturedStart();
        l = match.capturedLength();
        if (l == 0)
            break;
        if (m_findFlags & FindWholeWords) {
            auto posAtWordSeparator = [](const QString &text, int idx) {
                if (idx < 0)
                    return QTC_GUARD(idx == -1);
                int textLength = text.size();
                if (idx >= textLength)
                    return QTC_GUARD(idx == textLength);
                const QChar c = text.at(idx);
                return !c.isLetterOrNumber() && c != QLatin1Char('_');
            };
            if (!posAtWordSeparator(text, idx - 1) || !posAtWordSeparator(text, idx + l))
                continue;
        }


        const int start = blockPosition + idx;
        const int end = start + l;
        if (!m_find->inScope(start, end))
            continue;

        // check if the result is inside the visible area for long blocks
        const QTextLine &startLine = q->editorLayout()->blockLayout(block)->lineForTextPosition(idx);
        const QTextLine &endLine = q->editorLayout()->blockLayout(block)->lineForTextPosition(idx + l);

        if (startLine.isValid() && endLine.isValid()
                && startLine.lineNumber() == endLine.lineNumber()) {
            const int lineY = int(endLine.y() + q->blockBoundingGeometry(block).y());
            if (startLine.cursorToX(idx) > right) { // result is behind the visible area
                if (endLine.lineNumber() >= q->editorLayout()->blockLineCount(block) - 1)
                    break; // this is the last line in the block, nothing more to add

                // skip to the start of the next line
                idx = q->editorLayout()->blockLayout(block)->lineAt(endLine.lineNumber() + 1).textStart();
                l = 0;
                continue;
            } else if (endLine.cursorToX(idx + l, QTextLine::Trailing) < left) { // result is in front of the visible area skip it
                continue;
            } else if (lineY + endLine.height() < top) {
                if (endLine.lineNumber() >= q->editorLayout()->blockLineCount(block) - 1)
                    break; // this is the last line in the block, nothing more to add
                // before visible area, skip to the start of the next line
                idx = q->editorLayout()->blockLayout(block)->lineAt(endLine.lineNumber() + 1).textStart();
                l = 0;
                continue;
            } else if (lineY > bottom) {
                break; // under the visible area, nothing more to add
            }
        }

        const uint flag = (idx == cursor.selectionStart() - blockPosition
                           && idx + l == cursor.selectionEnd() - blockPosition) ?
                    TextEditorOverlay::DropShadow : 0;
        m_searchResultOverlay.addOverlaySelection(start, end, searchResultColor, QColor(), flag);
    }
}

const QList<std::pair<int, int>> &TextEditorWidgetPrivate::multiLineMatches() const
{
    const int revision = q->document()->revision();
    if (m_multiLineMatchesRevision != revision) {
        m_multiLineMatches = BaseTextFindBase::allMatchesAcrossBlocks(
            q->document()->toPlainText(), m_searchExpr, m_findFlags & FindWholeWords);
        m_multiLineMatchesRevision = revision;
    }
    return m_multiLineMatches;
}

void TextEditorWidgetPrivate::highlightMultiLineMatches(int firstPosition, int lastPosition) const
{
    const QTextCursor cursor = q->textCursor();
    const QColor &searchResultColor = m_document->fontSettings()
            .toTextCharFormat(C_SEARCH_RESULT).background().color().darker(120);
    for (const auto &[start, end] : multiLineMatches()) {
        if (start >= lastPosition)
            break;
        if (end <= firstPosition || !m_find->inScope(start, end))
            continue;
        const uint flag = (start == cursor.selectionStart() && end == cursor.selectionEnd())
                              ? TextEditorOverlay::DropShadow : 0;
        m_searchResultOverlay.addOverlaySelection(start, end, searchResultColor, QColor(), flag);
    }
}

void TextEditorWidgetPrivate::highlightSelection(const QTextBlock &block, const PaintEventData &data) const
{
    if (!m_displaySettings.m_highlightSelection || m_cursors.isNull())
        return;

    const QString selection = identicalSingleLineSelection();
    if (selection.isEmpty())
        return;

    const int blockPosition = block.position();

    QString text = block.text();
    text.replace(QChar::Nbsp, QLatin1Char(' '));
    const int l = selection.size();

    const int left = data.viewportRect.left() - int(data.mainLayoutOffset.x());
    const int right = data.viewportRect.right() - int(data.mainLayoutOffset.x());
    const int top = data.viewportRect.top() - int(data.mainLayoutOffset.y());
    const int bottom = data.viewportRect.bottom() - int(data.mainLayoutOffset.y());

    for (int idx = text.indexOf(selection, 0, Qt::CaseInsensitive);
         idx >= 0;
         idx = text.indexOf(selection, idx + 1, Qt::CaseInsensitive)) {
        const int start = blockPosition + idx;
        const int end = start + l;

        // check if the result is inside the visible area for long blocks
        const QTextLine &startLine = block.layout()->lineForTextPosition(idx);
        const QTextLine &endLine = block.layout()->lineForTextPosition(idx + l);

        if (startLine.isValid() && endLine.isValid()
            && startLine.lineNumber() == endLine.lineNumber()) {
            const int lineY = int(endLine.y() + q->blockBoundingGeometry(block).y());
            if (startLine.cursorToX(idx) > right) { // result is behind the visible area
                if (endLine.lineNumber() >= block.lineCount() - 1)
                    break; // this is the last line in the block, nothing more to add

                // skip to the start of the next line
                idx = block.layout()->lineAt(endLine.lineNumber() + 1).textStart();
                continue;
            } else if (endLine.cursorToX(idx + l, QTextLine::Trailing) < left) { // result is in front of the visible area skip it
                continue;
            } else if (lineY + endLine.height() < top) {
                if (endLine.lineNumber() >= block.lineCount() - 1)
                    break; // this is the last line in the block, nothing more to add
                // before visible area, skip to the start of the next line
                idx = block.layout()->lineAt(endLine.lineNumber() + 1).textStart();
                continue;
            } else if (lineY > bottom) {
                break; // under the visible area, nothing more to add
            }
        }

        if (!Utils::contains(m_selectionHighlightOverlay.selections(),
                             [&](const OverlaySelection &selection) {
                                 return selection.m_cursor_begin.position() == start
                                        && selection.m_cursor_end.position() == end;
                             })) {
            m_selectionHighlightOverlay.addOverlaySelection(start, end, {}, {});
        }
    }
}

void TextEditorWidgetPrivate::startCursorFlashTimer()
{
    const int flashTime = QApplication::cursorFlashTime();
    if (flashTime > 0) {
        m_cursorFlashTimer.stop();
        m_cursorFlashTimer.start(flashTime / 2, q);
    }
    if (!m_cursorVisible) {
        m_cursorVisible = true;
        q->viewport()->update(cursorUpdateRect(m_cursors));
    }
}

void TextEditorWidgetPrivate::resetCursorFlashTimer()
{
    if (!m_cursorFlashTimer.isActive())
        return;
    const int flashTime = QApplication::cursorFlashTime();
    if (flashTime > 0) {
        m_cursorFlashTimer.stop();
        m_cursorFlashTimer.start(flashTime / 2, q);
    }
    if (!m_cursorVisible) {
        m_cursorVisible = true;
        q->viewport()->update(cursorUpdateRect(m_cursors));
    }
}

void TextEditorWidgetPrivate::updateCursorSelections()
{
    const QTextCharFormat selectionFormat = globalFontSettings().data().toTextCharFormat(
        C_SELECTION);
    QList<QTextEdit::ExtraSelection> selections;
    // The text control paints the selection of its own cursor.
    const QTextCursor controlCursor = q->textCursor();
    for (const QTextCursor &cursor : m_cursors) {
        if (cursor.hasSelection()
            && !(cursor == controlCursor && cursor.anchor() == controlCursor.anchor())) {
            selections << QTextEdit::ExtraSelection{cursor, selectionFormat};
        }
    }
    q->setExtraSelections(TextEditorWidget::CursorSelection, selections);

    m_selectionHighlightOverlay.clear();
    m_selectionHighlightRunner.reset();
    m_selectionResults.clear();
    if (!m_highlightScrollBarController)
        return;

    m_highlightScrollBarController->removeHighlights(Constants::SCROLL_BAR_SELECTION);
    if (!m_displaySettings.m_highlightSelection || m_cursors.isNull())
        return;

    const QString txt = identicalSingleLineSelection();
    if (txt.isEmpty())
        return;

    const auto onSetup = [this, txt](Async<SearchResultItems> &task) {
        task.setConcurrentCallData(Utils::searchInContents, txt, FindFlags{},
                                   m_document->filePath(), m_document->plainText());
    };
    const auto onDone = [this](const Async<SearchResultItems> &task) {
        if (!task.isResultAvailable())
            return;

        const SearchResultItems result = task.result();
        for (const SearchResultItem &item : result) {
            const int start = item.mainRange().begin.toPositionInDocument(m_document->document());
            const int end = item.mainRange().end.toPositionInDocument(m_document->document());
            m_selectionResults << SearchResult{start, end - start};
        }
        addSelectionHighlightToScrollBar(m_selectionResults);
    };
    m_selectionHighlightRunner.start({AsyncTask<SearchResultItems>(onSetup, onDone)});
}

QString TextEditorWidgetPrivate::identicalSingleLineSelection() const
{
    QString txt;
    auto checkCursor = [this, &txt](const QTextCursor &cursor) {
        if (cursor.block() != q->document()->findBlock(cursor.anchor()))
            return false;
        if (!txt.isEmpty())
            return txt == cursor.selectedText();
        txt = cursor.selectedText().trimmed();
        return true;
    };

    for (const QTextCursor &cursor : m_cursors) {
        if (!checkCursor(cursor))
            return {};
    }
    return txt;
}

void TextEditorWidgetPrivate::moveCursor(QTextCursor::MoveOperation operation,
                                         QTextCursor::MoveMode mode)
{
    MultiTextCursor cursor = m_cursors;
    cursor.movePosition(operation, mode, 1, q->editorLayout());
    q->setMultiTextCursor(cursor);
}

QRect TextEditorWidgetPrivate::cursorUpdateRect(const MultiTextCursor &cursor)
{
    QRect result(0, 0, 0, 0);
    for (const QTextCursor &c : cursor)
        result |= q->cursorRect(c);
    return result;
}

void TextEditorWidgetPrivate::moveCursorVisible(bool ensureVisible)
{
    QTextCursor cursor = q->textCursor();
    if (!cursor.block().isVisible()) {
        cursor.setVisualNavigation(true);
        cursor.movePosition(QTextCursor::Up);
        q->setTextCursor(cursor);
    }
    if (ensureVisible)
        q->ensureCursorVisible();
}

static QColor blendColors(const QColor &a, const QColor &b, int alpha)
{
    return QColor((a.red()   * (256 - alpha) + b.red()   * alpha) / 256,
                  (a.green() * (256 - alpha) + b.green() * alpha) / 256,
                  (a.blue()  * (256 - alpha) + b.blue()  * alpha) / 256);
}

static QColor calcBlendColor(const QColor &baseColor, int level, int count)
{
    QColor color80;
    QColor color90;

    if (baseColor.value() > 128) {
        const int f90 = 15;
        const int f80 = 30;
        color80.setRgb(qMax(0, baseColor.red() - f80),
                       qMax(0, baseColor.green() - f80),
                       qMax(0, baseColor.blue() - f80));
        color90.setRgb(qMax(0, baseColor.red() - f90),
                       qMax(0, baseColor.green() - f90),
                       qMax(0, baseColor.blue() - f90));
    } else {
        const int f90 = 20;
        const int f80 = 40;
        color80.setRgb(qMin(255, baseColor.red() + f80),
                       qMin(255, baseColor.green() + f80),
                       qMin(255, baseColor.blue() + f80));
        color90.setRgb(qMin(255, baseColor.red() + f90),
                       qMin(255, baseColor.green() + f90),
                       qMin(255, baseColor.blue() + f90));
    }

    if (level == count)
        return baseColor;
    if (level == 0)
        return color80;
    if (level == count - 1)
        return color90;

    const int blendFactor = level * (256 / (count - 1));

    return blendColors(color80, color90, blendFactor);
}

static QTextLayout::FormatRange createBlockCursorCharFormatRange(int pos,
                                                                 const QColor &textColor,
                                                                 const QColor &baseColor)
{
    QTextLayout::FormatRange o;
    o.start = pos;
    o.length = 1;
    o.format.setForeground(baseColor);
    o.format.setBackground(textColor);
    return o;
}

static TextMarks availableMarks(const TextMarks &marks,
                                QRectF &boundingRect,
                                const QFontMetrics &fm,
                                const qreal itemOffset)
{
    TextMarks ret;
    bool first = true;
    for (TextMark *mark : marks) {
        const TextMark::AnnotationRects &rects = mark->annotationRects(
                    boundingRect, fm, first ? 0 : itemOffset, 0);
        if (rects.annotationRect.isEmpty())
            break;
        boundingRect.setLeft(rects.fadeOutRect.right());
        ret.append(mark);
        if (boundingRect.isEmpty())
            break;
        first = false;
    }
    return ret;
}

QRectF TextEditorWidgetPrivate::getLastLineLineRect(const QTextBlock &block)
{
    QTextLayout *layout = nullptr;
    if (TextSuggestion *suggestion = TextBlockUserData::suggestion(block)) {
        layout = suggestion->replacementDocument()->firstBlock().layout();
        QTC_ASSERT(layout, layout = q->editorLayout()->blockLayout(block));
    } else {
        layout = q->editorLayout()->blockLayout(block);
    }

    const int lineCount = layout->lineCount();
    if (lineCount < 1)
        return {};
    const QTextLine line = layout->lineAt(lineCount - 1);
    const QPointF contentOffset = q->contentOffset();
    const qreal top = q->blockBoundingGeometry(block).translated(contentOffset).top()
                      + q->editorLayout()->mainLayoutOffset(block);
    return line.naturalTextRect().translated(contentOffset.x(), top).adjusted(0, 0, -1, -1);
}

bool TextEditorWidgetPrivate::updateAnnotationBounds(const QTextBlock &block,
                                                     TextDocumentLayout *layout,
                                                     bool annotationsVisible)
{
    const bool additionalHeightNeeded = annotationsVisible
            && m_displaySettings.m_annotationAlignment == AnnotationAlignment::BetweenLines;

    int additionalHeight = 0;
    if (additionalHeightNeeded) {
        if (globalFontSettings().lineSpacing() == 100)
            additionalHeight = q->fontMetrics().lineSpacing();
        else
            additionalHeight = globalFontSettings().data().lineSpacing();
    }

    if (TextBlockUserData::additionalAnnotationHeight(block) == additionalHeight)
        return false;
    TextBlockUserData::setAdditionalAnnotationHeight(block, additionalHeight);
    q->viewport()->update();
    layout->emitDocumentSizeChanged();
    return true;
}

static TextMarks lineAnnotationMarks(const QTextBlock &block)
{
    TextBlockUserData *blockUserData = TextBlockUserData::textUserData(block);
    if (!blockUserData)
        return {};
    return Utils::filtered(blockUserData->marks(), [](const TextMark *mark) {
        return !mark->lineAnnotation().isEmpty() && mark->isVisible()
               && !TextDocument::marksAnnotationHidden(mark->category().id);
    });
}

qreal TextEditorWidgetPrivate::annotationItemOffset(const PaintEventBlockData &blockData) const
{
    if (globalFontSettings().lineSpacing() == 100)
        return q->fontMetrics().lineSpacing();
    return blockData.boundingRect.height();
}

void TextEditorWidgetPrivate::updateLineAnnotation(const PaintEventData &data,
                                                   const PaintEventBlockData &blockData,
                                                   QPainter &painter)
{
    const QList<AnnotationRect> previousRects = m_annotationRects.take(data.block.blockNumber());

    if (!m_displaySettings.m_displayAnnotations)
        return;

    if (!TextBlockUserData::textUserData(data.block))
        return;

    TextMarks marks = lineAnnotationMarks(data.block);

    const bool annotationsVisible = !marks.isEmpty();

    if (updateAnnotationBounds(data.block, data.documentLayout, annotationsVisible)
            || !annotationsVisible) {
        return;
    }

    const QRectF lineRect = getLastLineLineRect(data.block);
    if (lineRect.isNull())
        return;

    QRectF annotationLineRect = lineRect;
    if (m_displaySettings.m_annotationAlignment != AnnotationAlignment::BetweenLines
            && hasFoldedReplacement(data.block))
        annotationLineRect.setRight(replacementRect(data.block, lineRect).right());
    if (m_displaySettings.m_annotationAlignment != AnnotationAlignment::BetweenLines
            && blockData.scopeLabelRect.isValid()) {
        annotationLineRect.setRight(blockData.scopeLabelRect.right());
    }

    Utils::sort(marks, [](const TextMark* mark1, const TextMark* mark2){
        return mark1->priority() > mark2->priority();
    });

    const qreal itemOffset = annotationItemOffset(blockData);
    const qreal initialOffset = m_displaySettings.m_annotationAlignment == AnnotationAlignment::BetweenLines ? itemOffset / 2 : itemOffset * 2;
    const qreal minimalContentWidth = charWidth() * m_displaySettings.m_minimalAnnotationContent;
    qreal offset = initialOffset;
    qreal x = 0;
    if (marks.isEmpty())
        return;
    QRectF boundingRect;
    if (m_displaySettings.m_annotationAlignment == AnnotationAlignment::BetweenLines) {
        boundingRect = QRectF(annotationLineRect.bottomLeft(), blockData.boundingRect.bottomRight());
    } else {
        boundingRect = QRectF(annotationLineRect.topLeft().x(), annotationLineRect.topLeft().y(),
                              q->viewport()->width() - annotationLineRect.right(),
                              annotationLineRect.height());
        x = annotationLineRect.right();
        if (m_displaySettings.m_annotationAlignment == AnnotationAlignment::NextToMargin
                && data.rightMargin > annotationLineRect.right() + offset
                && q->viewport()->width() > data.rightMargin + minimalContentWidth) {
            offset = data.rightMargin - annotationLineRect.right();
        } else if (m_displaySettings.m_annotationAlignment != AnnotationAlignment::NextToContent) {
            marks = availableMarks(marks, boundingRect, q->fontMetrics(), itemOffset);
            if (boundingRect.width() > 0)
                offset = qMax(boundingRect.width(), initialOffset);
        }
    }

    QList<AnnotationRect> newRects;
    for (const TextMark *mark : std::as_const(marks)) {
        boundingRect = QRectF(x, boundingRect.top(), q->viewport()->width() - x, boundingRect.height());
        if (boundingRect.isEmpty())
            break;

        mark->paintAnnotation(painter,
                              data.eventRect,
                              &boundingRect,
                              offset,
                              itemOffset / 2,
                              q->contentOffset());

        x = boundingRect.right();
        offset = itemOffset / 2;
        newRects.append({boundingRect, mark});
    }

    if (previousRects != newRects) {
        for (const AnnotationRect &annotationRect : std::as_const(newRects))
            q->viewport()->update(annotationRect.rect.toAlignedRect());
        for (const AnnotationRect &annotationRect : previousRects)
            q->viewport()->update(annotationRect.rect.toAlignedRect());
    }
    m_annotationRects[data.block.blockNumber()] = newRects;
    QTC_ASSERT(data.lineSpacing != 0, return);
    const int maxVisibleLines = data.viewportRect.height() / data.lineSpacing;
    if (m_annotationRects.size() >= maxVisibleLines * 2)
        scheduleCleanupAnnotationCache();
}

static QColor blendRightMarginColor(const FontSettingsData &settings, bool areaColor)
{
    const QColor baseColor = settings.toTextCharFormat(C_TEXT).background().color();
    const QColor col = (baseColor.value() > 128) ? Qt::black : Qt::white;
    return blendColors(baseColor, col, areaColor ? 16 : 32);
}

void TextEditorWidgetPrivate::paintRightMarginArea(PaintEventData &data, QPainter &painter) const
{
    if (m_visibleWrapColumn <= 0)
        return;
    // Don't use QFontMetricsF::averageCharWidth here, due to it returning
    // a fractional size even when this is not supported by the platform.
    data.rightMargin = charWidth() * (m_visibleWrapColumn + m_visualIndentOffset)
            + data.mainLayoutOffset.x() + 4;
    if (m_marginSettings.m_tintMarginArea && data.rightMargin < data.viewportRect.width()) {
        const QRectF behindMargin(data.rightMargin,
                                  data.eventRect.top(),
                                  data.viewportRect.width() - data.rightMargin,
                                  data.eventRect.height());
        painter.fillRect(behindMargin, blendRightMarginColor(m_document->fontSettings(), true));
    }
}

void TextEditorWidgetPrivate::paintRightMarginLine(const PaintEventData &data,
                                                   QPainter &painter) const
{
    if (m_visibleWrapColumn <= 0 || data.rightMargin >= data.viewportRect.width())
        return;

    const QPen pen = painter.pen();
    painter.setPen(blendRightMarginColor(m_document->fontSettings(), false));
    painter.drawLine(QPointF(data.rightMargin, data.eventRect.top()),
                     QPointF(data.rightMargin, data.eventRect.bottom()));
    painter.setPen(pen);
}

void TextEditorWidgetPrivate::paintBlockHighlight(const PaintEventData &data,
                                                  QPainter &painter) const
{
    if (m_highlightBlocksInfo.isEmpty())
        return;

    const QColor baseColor = m_document->fontSettings().toTextCharFormat(C_TEXT).background().color();

    // extra pass for the block highlight

    const int margin = 5;
    QTextBlock block = data.block;
    QPointF offset = data.mainLayoutOffset;
    while (block.isValid()) {
        QRectF blockBoundingRect = q->blockBoundingRect(block).translated(offset);

        int n = block.blockNumber();
        int depth = 0;
        const QList<int> open = m_highlightBlocksInfo.open;
        for (const int i : open)
            if (n >= i)
                ++depth;
        const QList<int> close = m_highlightBlocksInfo.close;
        for (const int i : close)
            if (n > i)
                --depth;

        int count = m_highlightBlocksInfo.count();
        if (count) {
            for (int i = 0; i <= depth; ++i) {
                const QColor &blendedColor = calcBlendColor(baseColor, i, count);
                int vi = i > 0 ? m_highlightBlocksInfo.visualIndent.at(i - 1) : 0;
                QRectF oneRect = blockBoundingRect;
                oneRect.setWidth(qMax(data.viewportRect.width(), data.documentWidth));
                oneRect.adjust(vi, 0, 0, 0);
                if (oneRect.left() >= oneRect.right())
                    continue;
                if (data.rightMargin > 0 && oneRect.left() < data.rightMargin
                        && oneRect.right() > data.rightMargin) {
                    QRectF otherRect = blockBoundingRect;
                    otherRect.setLeft(data.rightMargin + 1);
                    otherRect.setRight(oneRect.right());
                    oneRect.setRight(data.rightMargin - 1);
                    painter.fillRect(otherRect, blendedColor);
                }
                painter.fillRect(oneRect, blendedColor);
            }
        }
        offset.ry() += blockBoundingRect.height();

        if (offset.y() > data.viewportRect.height() + margin)
            break;

        block = nextVisibleBlock(block);
    }

}

void TextEditorWidgetPrivate::paintSearchResultOverlay(const PaintEventData &data,
                                                       QPainter &painter) const
{
    m_searchResultOverlay.clear();
    if (m_searchExpr.pattern().isEmpty() || !m_searchExpr.isValid())
        return;

    const int margin = 5;
    const bool acrossBlocks = BaseTextFindBase::spansLines(m_searchExpr);
    int firstPosition = -1;
    int lastPosition = 0;
    QTextBlock block = data.block;
    QPointF offset = data.mainLayoutOffset;
    while (block.isValid()) {
        QRectF blockBoundingRect = q->blockBoundingRect(block).translated(offset);

        if (blockBoundingRect.bottom() >= data.eventRect.top() - margin
                && blockBoundingRect.top() <= data.eventRect.bottom() + margin) {
            if (!acrossBlocks)
                highlightSearchResults(block, data);
            else if (firstPosition < 0)
                firstPosition = block.position();
            lastPosition = block.position() + block.length();
        }
        offset.ry() += blockBoundingRect.height();

        if (offset.y() > data.viewportRect.height() + margin)
            break;

        block = nextVisibleBlock(block);
    }
    if (acrossBlocks && firstPosition >= 0)
        highlightMultiLineMatches(firstPosition, lastPosition);

    m_searchResultOverlay.fill(&painter,
                               data.searchResultFormat.background().color(),
                               data.eventRect);
}

void TextEditorWidgetPrivate::paintSelectionOverlay(const PaintEventData &data,
                                                    QPainter &painter) const
{
    const int margin = 5;
    QTextBlock block = data.block;
    QPointF offset = data.mainLayoutOffset;
    while (block.isValid()) {
        QRectF blockBoundingRect = q->blockBoundingRect(block).translated(offset);

        if (blockBoundingRect.bottom() >= data.eventRect.top() - margin
            && blockBoundingRect.top() <= data.eventRect.bottom() + margin) {
            highlightSelection(block, data);
        }
        offset.ry() += blockBoundingRect.height();

        if (offset.y() > data.viewportRect.height() + margin)
            break;

        block = nextVisibleBlock(block);
    }

    QColor selection = m_document->fontSettings().toTextCharFormat(C_SELECTION).background().color();
    const QColor text = m_document->fontSettings().toTextCharFormat(C_TEXT).background().color();
    selection.setAlphaF(StyleHelper::luminance(text) > 0.5 ? 0.25 : 0.5);

    m_selectionHighlightOverlay.fill(&painter, selection, data.eventRect);
}

void TextEditorWidgetPrivate::paintIfDefedOutBlocks(const PaintEventData &data,
                                                    QPainter &painter) const
{
    QTextBlock block = data.block;
    QPointF offset = data.mainLayoutOffset;
    while (block.isValid()) {

        QRectF r = q->blockBoundingRect(block).translated(offset);

        if (r.bottom() >= data.eventRect.top() && r.top() <= data.eventRect.bottom()) {
            if (TextBlockUserData::ifdefedOut(block)) {
                QRectF rr = r;
                rr.setRight(data.viewportRect.width() - offset.x());
                if (data.rightMargin > 0)
                    rr.setRight(qMin(data.rightMargin, rr.right()));
                painter.fillRect(rr, data.ifdefedOutFormat.background());
            }
        }
        offset.ry() += r.height();

        if (offset.y() > data.viewportRect.height())
            break;

        block = nextVisibleBlock(block);
    }
}

void TextEditorWidgetPrivate::paintFindScope(const PaintEventData &data, QPainter &painter) const
{
    if (m_findScope.isNull())
        return;

    TextEditorOverlay overlay(q);
    for (const QTextCursor &c : m_findScope) {
        overlay.addOverlaySelection(c.selectionStart(),
                                    c.selectionEnd(),
                                    data.searchScopeFormat.foreground().color(),
                                    data.searchScopeFormat.background().color(),
                                    TextEditorOverlay::ExpandBegin);
    }
    overlay.setAlpha(false);
    overlay.paint(&painter, data.eventRect);
}

void TextEditorWidgetPrivate::paintAnnotationHoverHighlight(
    const PaintEventData &data, const PaintEventBlockData &blockData, QPainter &painter) const
{
    const int line = data.block.blockNumber();
    if (!m_hoveredAnnotationId.isEmpty()) {
        const auto *item = annotationGutterItem(line);
        if (!item || item->id != m_hoveredAnnotationId)
            return;
    } else if (line < m_firstHoveredAnnotationLine || line > m_lastHoveredAnnotationLine) {
        return;
    }

    constexpr int annotationHoverTintAlpha = 28;
    QColor tint = data.context.palette.text().color();
    tint.setAlpha(annotationHoverTintAlpha);
    painter.fillRect(QRectF(0, data.mainLayoutOffset.y(), data.viewportRect.width(),
                            blockData.layout->boundingRect().height()), tint);
}

void TextEditorWidgetPrivate::paintLineHighlight(const PaintEventData &data, QPainter &painter) const
{
    QPointF fullLineHighlightOffset = data.mainLayoutOffset;
    fullLineHighlightOffset.ry() -= q->editorLayout()->mainLayoutOffset(data.block);
    q->editorLayout()->paintBackground(data.block, &painter, fullLineHighlightOffset, data.eventRect);

    data.block.isVisible();

    if (m_highlightCurrentLine) {
        QList<QTextCursor> cursorsForBlock;
        for (const QTextCursor &c : m_cursors) {
            if (c.block() == data.block)
                cursorsForBlock << c;
        }
        if (cursorsForBlock.isEmpty())
            return;
        const QRectF blockRect = q->blockBoundingRect(data.block).translated(data.mainLayoutOffset);
        QColor color
            = m_document->fontSettings().toTextCharFormat(C_CURRENT_LINE).background().color();
        color.setAlpha(128);
        QSet<int> seenLines;
        for (const QTextCursor &cursor : std::as_const(cursorsForBlock)) {
            QTextLine line = data.block.layout()->lineForTextPosition(cursor.positionInBlock());
            if (!Utils::insert(seenLines, line.lineNumber()))
                continue;
            QRectF lineRect = line.rect();
            lineRect.moveTop(lineRect.top() + blockRect.top());
            lineRect.setLeft(0);
            const qreal right = data.rightMargin < 0 ? data.viewportRect.width() : data.rightMargin;
            lineRect.setRight(right);
            painter.fillRect(lineRect, color);
        }
    }
}

QRectF TextEditorWidgetPrivate::cursorBlockRect(const QTextDocument *doc,
                                                const QTextBlock &block,
                                                int cursorPosition,
                                                QRectF blockBoundingRect,
                                                bool *doSelection) const
{
    const qreal space = charWidth();
    int relativePos = cursorPosition - block.position();
    qobject_cast<TextDocumentLayout *>(m_document->document()->documentLayout())
        ->ensureBlockLayout(block);
    QTextLine line = q->editorLayout()->blockLayout(block)->lineForTextPosition(relativePos);
    QTC_ASSERT(line.isValid(), return {});
    qreal x = line.cursorToX(relativePos);
    qreal w = 0;
    if (relativePos < line.textStart() + line.textLength()) {
        w = line.cursorToX(relativePos + 1) - x;
        if (doc->characterAt(cursorPosition) == QLatin1Char('\t')) {
            if (doSelection)
                *doSelection = false;
            if (w > space) {
                x += w - space;
                w = space;
            }
        }
    } else {
        w = space; // in sync with QTextLine::draw()
        // Past the end of the text there is no character to invert. Skip the
        // selection highlight: it is slightly shorter than the filled cursor
        // block, which would leave a notch at its bottom-right corner
        // (QTCREATORBUG-29553).
        if (doSelection)
            *doSelection = false;
    }

    if (blockBoundingRect.isEmpty())
        blockBoundingRect = q->blockBoundingGeometry(block).translated(q->contentOffset());

    QRectF cursorRect = line.rect();
    cursorRect.moveTop(cursorRect.top() + blockBoundingRect.top()
                       + q->editorLayout()->mainLayoutOffset(block));
    cursorRect.moveLeft(blockBoundingRect.left() + x);
    cursorRect.setWidth(w);
    return cursorRect;
}

void TextEditorWidgetPrivate::paintCursorAsBlock(const PaintEventData &data,
                                                 QPainter &painter,
                                                 PaintEventBlockData &blockData,
                                                 int cursorPosition) const
{
    bool doSelection = true;
    const QRectF cursorRect = cursorBlockRect(data.doc,
                                              data.block,
                                              cursorPosition,
                                              blockData.boundingRect,
                                              &doSelection);
    const QTextCharFormat textFormat = data.fontSettings.toTextCharFormat(C_TEXT);
    painter.fillRect(cursorRect, textFormat.foreground());
    int relativePos = cursorPosition - blockData.position;
    if (doSelection) {
        blockData.selections.append(
            createBlockCursorCharFormatRange(relativePos,
                                             textFormat.foreground().color(),
                                             textFormat.background().color()));
    }
}

void TextEditorWidgetPrivate::paintAdditionalVisualWhitespaces(PaintEventData &data,
                                                               QPainter &painter,
                                                               qreal top) const
{
    if (!m_displaySettings.m_visualizeWhitespace
        && !m_displaySettings.m_highlightTrailingWhitespace) {
        return;
    }

    QTextLayout *layout = q->editorLayout()->blockLayout(data.block);
    if (m_displaySettings.m_highlightTrailingWhitespace
        && !TextBlockUserData::suggestion(data.block)) {
        const QString text = data.block.text();
        qsizetype trailingStart = text.size();
        while (trailingStart > 0
               && (text.at(trailingStart - 1) == ' ' || text.at(trailingStart - 1) == '\t')) {
            --trailingStart;
        }

        if (trailingStart < text.size()) {
            painter.save();
            painter.setPen(data.trailingWhitespaceColor.isValid()
                               ? data.trailingWhitespaceColor
                               : creatorColor(Theme::Token_Text_Accent));
            const QChar spaceMarker(0x00b7);
            const QChar tabMarker(QChar::VisualTabCharacter);
            const int tabMarkerWidth = painter.fontMetrics().horizontalAdvance(tabMarker);
            for (int i = 0; i < layout->lineCount(); ++i) {
                const QTextLine line = layout->lineAt(i);
                const int start = qMax(line.textStart(), trailingStart);
                const int end = qMin(line.textStart() + line.textLength(), text.size());
                if (start >= end)
                    continue;

                const qreal baseline = top + line.y() + line.ascent();
                for (int pos = start; pos < end; ++pos) {
                    const bool isTab = text.at(pos) == '\t';
                    const qreal startX = line.cursorToX(pos);
                    const qreal endX = line.cursorToX(pos + 1);
                    const qreal left = data.mainLayoutOffset.x() + qMin(startX, endX);
                    if (!isTab) {
                        painter.drawText(QPointF(left, baseline), spaceMarker);
                        continue;
                    }

                    // Match QTextLine's tab marker placement, including narrow tab cells.
                    const qreal width = qAbs(endX - startX);
                    const qreal extraWidth = width - tabMarkerWidth;
                    painter.save();
                    if (extraWidth < 0)
                        painter.setClipRect(QRectF(left, top + line.y(), width, line.height()),
                                            Qt::IntersectClip);
                    const qreal offset = extraWidth < 0 ? extraWidth : extraWidth / 2;
                    painter.drawText(QPointF(left + offset, baseline), tabMarker);
                    painter.restore();
                }
            }
            painter.restore();
        }
    }

    if (!m_displaySettings.m_visualizeWhitespace)
        return;

    const bool nextBlockIsValid = data.block.next().isValid();
    int lineCount = layout->lineCount();
    if (lineCount >= 2 || !nextBlockIsValid) {
        painter.save();
        painter.setPen(data.visualWhitespaceFormat.foreground().color());
        for (int i = 0; i < lineCount-1; ++i) { // paint line wrap indicator
            QTextLine line = layout->lineAt(i);
            QRectF lineRect = line.naturalTextRect().translated(data.mainLayoutOffset.x(), top);
            QChar visualArrow(ushort(0x21b5));
            painter.drawText(QPointF(lineRect.right(), lineRect.top() + line.ascent()),
                             visualArrow);
        }
        if (!nextBlockIsValid) { // paint EOF symbol
            if (TextSuggestion *suggestion = TextBlockUserData::suggestion(data.block)) {
                const QTextBlock lastReplacementBlock
                    = suggestion->replacementDocument()->lastBlock();
                for (QTextBlock block = suggestion->replacementDocument()->firstBlock();
                     block != lastReplacementBlock && block.isValid();
                     block = block.next()) {
                    top += suggestion->replacementDocument()
                               ->documentLayout()
                               ->blockBoundingRect(block)
                               .height();
                }
                layout = q->editorLayout()->blockLayout(lastReplacementBlock);
                lineCount = layout->lineCount();
            }
            QTextLine line = layout->lineAt(lineCount - 1);
            QRectF lineRect = line.naturalTextRect().translated(data.mainLayoutOffset.x(), top);
            int h = 4;
            lineRect.adjust(0, 0, -1, -1);
            QPainterPath path;
            QPointF pos(lineRect.topRight() + QPointF(h + 4, line.ascent()));
            path.moveTo(pos);
            path.lineTo(pos + QPointF(-h, -h));
            path.lineTo(pos + QPointF(0, -2 * h));
            path.lineTo(pos + QPointF(h, -h));
            path.closeSubpath();
            painter.setBrush(painter.pen().color());
            painter.drawPath(path);
        }
        painter.restore();
    }
}

int TextEditorWidgetPrivate::indentDepthForBlock(const QTextBlock &block, const PaintEventData &data)
{
    const auto blockDepth = [&](const QTextBlock &block) {
        int depth = m_visualIndentCache.value(block.blockNumber(), -1);
        if (depth < 0) {
            const QString text = block.text().mid(m_visualIndentOffset);
            depth = text.simplified().isEmpty() ? -1 : data.tabSettings.indentationColumn(text);
        }
        return depth;
    };
    const auto ensureCacheSize = [&](const int size) {
        if (m_visualIndentCache.size() < size)
            m_visualIndentCache.resize(size, -1);
    };
    int depth = blockDepth(block);
    if (depth < 0) {
        // find previous non empty block and get the indent depth of this block
        QTextBlock it = block.previous();
        int prevDepth = -1;
        while (it.isValid()) {
            prevDepth = blockDepth(it);
            if (prevDepth >= 0)
                break;
            it = it.previous();
        }
        const int startBlockNumber = it.isValid() ? it.blockNumber() + 1 : 0;

        // find next non empty block and get the indent depth of this block
        it = block.next();
        int nextDepth = -1;
        while (it.isValid()) {
            nextDepth = blockDepth(it);
            if (nextDepth >= 0)
                break;
            it = it.next();
        }
        const int endBlockNumber = it.isValid() ? it.blockNumber() : m_blockCount;

        // get the depth for the whole range of empty blocks and fill the cache so we do not need to
        // redo this for every paint event
        depth = prevDepth > 0 && nextDepth > 0 ? qMin(prevDepth, nextDepth) : 0;
        ensureCacheSize(endBlockNumber);
        for (int i = startBlockNumber; i < endBlockNumber; ++i)
            m_visualIndentCache[i] = depth;
    }
    return depth;
}

void TextEditorWidgetPrivate::paintIndentDepth(PaintEventData &data,
                                               QPainter &painter,
                                               const PaintEventBlockData &blockData)
{
    if (!m_displaySettings.m_visualizeIndent)
        return;

    const int depth = indentDepthForBlock(data.block, data);
    if (depth <= 0 || blockData.layout->lineCount() < 1)
        return;

    painter.save();

    const QTextLine textLine = blockData.layout->lineAt(0);
    const QRectF rect = textLine.naturalTextRect();
    int paintColumn = 0;

    QList<int> cursorPositions;
    for (const QTextCursor & cursor : m_cursors) {
        if (cursor.block() == data.block)
            cursorPositions << cursor.positionInBlock();
    }

    const QColor normalColor = data.visualWhitespaceFormat.foreground().color();
    QColor cursorColor = normalColor;
    cursorColor.setAlpha(cursorColor.alpha() / 2);

    const QString text = data.block.text().mid(m_visualIndentOffset);
    const qreal columnWidth = charWidth();
    const qreal lineStartX = data.mainLayoutOffset.x() + textLine.x()
                             + qMax(0, q->cursorWidth() - 1);
    while (paintColumn < depth) {
        const int paintPosition = data.tabSettings.positionAtColumn(text, paintColumn);
        const qreal guideX = lineStartX + (m_visualIndentOffset + paintColumn) * columnWidth;
        if (guideX >= 0) {
            if (q->lineWrapMode() == PlainTextEdit::WidgetWidth
                && blockData.layout->lineForTextPosition(paintPosition).lineNumber() != 0) {
                break;
            }
            if (cursorPositions.contains(paintPosition))
                painter.setPen(cursorColor);
            else
                painter.setPen(normalColor);
            const qreal mainLayoutTop = blockData.boundingRect.top()
                                        + q->editorLayout()->mainLayoutOffset(data.block);
            const QPointF top(guideX, mainLayoutTop);
            const QPointF bottom(guideX, mainLayoutTop + rect.height());
            const QLineF line(top, bottom);
            painter.drawLine(line);
        }
        paintColumn += data.tabSettings.m_indentSize;
    }
    painter.restore();
}

bool TextEditorWidgetPrivate::hasFoldedReplacement(const QTextBlock &block) const
{
    const QTextBlock nextBlock = block.next();
    return nextBlock.isValid() && !nextBlock.isVisible()
           && q->replacementVisible(block.blockNumber());
}

QRectF TextEditorWidgetPrivate::replacementRect(const QTextBlock &block,
                                                const QRectF &lineRect) const
{
    const QString replacement = QLatin1String(" {") + q->foldReplacementText(block)
                                + QLatin1String("}; ");
    return QRectF(lineRect.right() + 12,
                  lineRect.top(),
                  q->fontMetrics().horizontalAdvance(replacement),
                  lineRect.height());
}

void TextEditorWidgetPrivate::paintReplacement(PaintEventData &data, QPainter &painter,
                                               qreal top) const
{
    if (hasFoldedReplacement(data.block)) {
        const QTextBlock nextBlock = data.block.next();
        const bool selectThis = (data.textCursor.hasSelection()
                                 && nextBlock.position() >= data.textCursor.selectionStart()
                                 && nextBlock.position() < data.textCursor.selectionEnd());


        const QTextCharFormat selectionFormat = data.fontSettings.toTextCharFormat(C_SELECTION);

        painter.save();
        if (selectThis) {
            painter.setBrush(selectionFormat.background().style() != Qt::NoBrush
                                 ? selectionFormat.background()
                                 : QApplication::palette().brush(QPalette::Highlight));
        } else {
            QColor rc = q->replacementPenColor(data.block.blockNumber());
            if (rc.isValid())
                painter.setPen(rc);
        }

        q->editorLayout()->ensureBlockLayout(data.block);
        QTextLayout *layout = q->editorLayout()->blockLayout(data.block);
        QTextLine line = layout->lineAt(layout->lineCount() - 1);
        QRectF lineRect = line.naturalTextRect().translated(data.mainLayoutOffset.x(), top);
        lineRect.adjust(0, 0, -1, -1);

        QString replacement = q->foldReplacementText(data.block);
        const QRectF collapseRect = replacementRect(data.block, lineRect);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.translate(.5, .5);
        painter.drawRoundedRect(collapseRect.adjusted(0, 0, 0, -1), 3, 3);
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.translate(-.5, -.5);

        if (TextBlockUserData::foldingStartIncluded(nextBlock))
            replacement.prepend(nextBlock.text().trimmed().at(0));

        QTextBlock lastInvisibleBlock = nextVisibleBlock(data.block).previous();
        if (!lastInvisibleBlock.isValid())
            lastInvisibleBlock = data.doc->lastBlock();

        if (TextBlockUserData::foldingEndIncluded(lastInvisibleBlock)) {
            QString right = lastInvisibleBlock.text().trimmed();
            if (right.endsWith(QLatin1Char(';'))) {
                right.chop(1);
                right = right.trimmed();
                replacement.append(right.right(right.endsWith('/') ? 2 : 1));
                replacement.append(QLatin1Char(';'));
            } else {
                replacement.append(right.right(right.endsWith('/') ? 2 : 1));
            }
        }

        if (selectThis)
            painter.setPen(selectionFormat.foreground().color());
        painter.drawText(collapseRect, Qt::AlignCenter, replacement);
        painter.restore();
    }
}

static bool hasLetterOrDigit(const QString &text)
{
    return std::any_of(text.cbegin(), text.cend(), [](QChar c) { return c.isLetterOrNumber(); });
}

// Returns the positions of the '}' and ']' in the line if they are the only code in it, apart
// from what can follow the end of a scope, like the ");" of a call with a trailing lambda.
static QList<int> closingBracePositions(const QString &text)
{
    QList<int> positions;
    int i = 0;
    for (; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == '}' || c == ']')
            positions.append(i);
        else if (!c.isSpace())
            break;
    }
    for (; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (!c.isSpace() && c != ';' && c != ')' && c != ',')
            return {};
    }
    return positions;
}

/*!
    Returns the label shown next to the closing brace, or after the \c {#endif}, that
    ends a long scope in the line of \a block, or an empty string if there is none.
    A label without a letter or digit in it is not shown.

    Of several closing braces in the line, the last one that ends a scope, which is
    the outermost scope, is labeled.
*/
QString TextEditorWidget::scopeEndLabel(const QTextBlock &block) const
{
    return scopeEndLabel(block, -1);
}

/*!
    \overload

    Returns the label of the scope that the closing brace at \a positionInBlock in
    \a block ends, if it is one of several closing braces in the line. Otherwise,
    returns the label for the line.
*/
QString TextEditorWidget::scopeEndLabel(const QTextBlock &block, int positionInBlock) const
{
    if (!d->m_displaySettings.m_displayScopeEnds || d->hasFoldedReplacement(block))
        return {};

    const int minimumLines = d->m_displaySettings.m_scopeEndMinimumLines;
    const QList<int> bracePositions = closingBracePositions(block.text());
    if (bracePositions.isEmpty()) {
        auto cached = d->m_conditionalStartCache.constFind(block.blockNumber());
        if (cached == d->m_conditionalStartCache.cend()) {
            cached = d->m_conditionalStartCache.insert(block.blockNumber(),
                                                       conditionalStartBlock(block).blockNumber());
        }
        const QTextBlock start = *cached < 0 ? QTextBlock()
                                             : document()->findBlockByNumber(*cached);
        if (!start.isValid() || block.blockNumber() - start.blockNumber() < minimumLines)
            return {};
        return start.text().simplified();
    }

    int openPos = -1;
    if (bracePositions.contains(positionInBlock)) {
        openPos = scopeStartPosition(block, positionInBlock);
    } else {
        for (auto it = bracePositions.crbegin(); openPos < 0 && it != bracePositions.crend(); ++it)
            openPos = scopeStartPosition(block, *it);
    }
    if (openPos < 0)
        return {};
    const QTextBlock openBlock = document()->findBlock(openPos);
    if (block.blockNumber() - openBlock.blockNumber() < minimumLines)
        return {};
    const QString label = scopeLabelText(openBlock, openPos - openBlock.position());
    if (!hasLetterOrDigit(label))
        return {};
    return label;
}

bool TextEditorWidgetPrivate::paintsScopeLabels() const
{
    if (!m_displaySettings.m_displayScopeEnds)
        return false;
    switch (m_displaySettings.m_scopeEndDisplay) {
    case ScopeEndDisplay::Annotation:
        return true;
    case ScopeEndDisplay::OnHover:
        return m_hoveredBlockNumber >= 0;
    case ScopeEndDisplay::ToolTip:
        return false;
    }
    return false;
}

QRectF TextEditorWidgetPrivate::paintScopeLabel(const PaintEventData &data,
                                                const PaintEventBlockData &blockData,
                                                QPainter &painter,
                                                qreal top) const
{
    if (!paintsScopeLabels()
            || (m_displaySettings.m_scopeEndDisplay == ScopeEndDisplay::OnHover
                && data.block.blockNumber() != m_hoveredBlockNumber)) {
        return {};
    }

    const QString label = q->scopeEndLabel(data.block);
    if (label.isEmpty())
        return {};

    QTextLayout *layout = q->editorLayout()->blockLayout(data.block);
    if (layout->lineCount() < 1)
        return {};
    const QTextLine line = layout->lineAt(layout->lineCount() - 1);
    const QRectF lineRect = line.naturalTextRect().translated(data.mainLayoutOffset.x(), top);

    QFont labelFont = q->font();
    if (labelFont.pointSizeF() > 0)
        labelFont.setPointSizeF(labelFont.pointSizeF() * 0.8);
    labelFont.setItalic(data.inlayTextFormat.fontItalic());
    const QFontMetricsF fm(labelFont);
    const qreal space = fm.horizontalAdvance(' ');
    const qreal left = lineRect.right() + 2 * space;
    qreal availableWidth = data.viewportRect.right() - left - space;
    // Keep room for the other annotations of the line, which follow the label.
    if (m_displaySettings.m_displayAnnotations
            && m_displaySettings.m_annotationAlignment != AnnotationAlignment::BetweenLines
            && !lineAnnotationMarks(data.block).isEmpty()) {
        availableWidth -= 2 * annotationItemOffset(blockData)
                          + charWidth() * m_displaySettings.m_minimalAnnotationContent;
    }
    if (availableWidth < 3 * space)
        return {};
    // Truncate before eliding to avoid expensive width calculations, see QTBUG-138487.
    const int maxLength = int(1.2 * availableWidth / fm.averageCharWidth());
    const QString text = fm.elidedText(label.left(maxLength), Qt::ElideRight, availableWidth);
    const QRectF labelRect(left, lineRect.top(), fm.horizontalAdvance(text) + space,
                           lineRect.height());
    if (!labelRect.intersects(data.eventRect))
        return labelRect;

    painter.save();
    painter.setPen(data.inlayTextFormat.foreground().color());
    painter.setFont(labelFont);
    painter.drawText(labelRect, Qt::AlignCenter, text);
    painter.restore();
    return labelRect;
}

void TextEditorWidgetPrivate::paintWidgetBackground(const PaintEventData &data,
                                                    QPainter &painter) const
{
    painter.fillRect(data.eventRect, data.fontSettings.toTextCharFormat(C_TEXT).background());
}

void TextEditorWidgetPrivate::paintOverlays(const PaintEventData &data, QPainter &painter) const
{
    // draw the overlays, but only if we do not have a find scope, otherwise the
    // view becomes too noisy.
    if (m_findScope.isNull()) {
        if (m_overlay.isVisible())
            m_overlay.paint(&painter, data.eventRect);

        if (m_snippetOverlay.isVisible())
            m_snippetOverlay.paint(&painter, data.eventRect);

        if (!m_refactorOverlay.isEmpty())
            m_refactorOverlay.paint(&painter, data.eventRect);
    }

    if (!m_searchResultOverlay.isEmpty()) {
        m_searchResultOverlay.paint(&painter, data.eventRect);
        m_searchResultOverlay.clear();
    }
}

QFontMetricsF TextEditorWidgetPrivate::inlayHintFontMetrics() const
{
    // The layout scales the absolute letter spacing that reserves the room from the
    // default DPI to the viewport's DPI, so the chips are measured in viewport pixels.
    return QFontMetricsF(
        inlayHintFormat(q->textDocument()->fontSettings()).font(), q->viewport());
}

qreal TextEditorWidgetPrivate::inlayHintWidthAfterCursorAt(
    const QTextBlock &block, const QTextLayout &layout, int positionInBlock) const
{
    if (!displaySettings().displayInlayHints() || TextBlockUserData::suggestion(block))
        return 0;
    // At a wrap the room is reserved at the end of the previous line.
    if (positionInBlock <= 0
        || layout.lineForTextPosition(positionInBlock).lineNumber()
               != layout.lineForTextPosition(positionInBlock - 1).lineNumber()) {
        return 0;
    }
    const InlayHints hints = TextBlockUserData::inlayHints(block);
    if (hints.isEmpty())
        return 0;
    const InlayHints hintsAtPosition
        = inlayHintsByColumn(hints, block.text()).value(positionInBlock);
    if (hintsAtPosition.isEmpty())
        return 0;
    return inlayHintWidthAfterCursor(hintsAtPosition, inlayHintFontMetrics());
}

void TextEditorWidgetPrivate::paintInlayHints(const PaintEventData &data,
                                              QPainter &painter,
                                              const PaintEventBlockData &blockData,
                                              const QPointF &mainLayoutOffset) const
{
    if (!displaySettings().displayInlayHints() || TextBlockUserData::suggestion(data.block))
        return;
    const InlayHints hints = TextBlockUserData::inlayHints(data.block);
    if (hints.isEmpty())
        return;

    const QList<InlayHintChipRect> chips
        = inlayHintChipRects(hints, data.block.text(), *blockData.layout, inlayHintFontMetrics());
    if (chips.isEmpty())
        return;

    const QTextCharFormat format = inlayHintFormat(data.fontSettings);
    const QColor foreground = format.foreground().style() == Qt::NoBrush
                                  ? data.context.palette.text().color()
                                  : format.foreground().color();
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setFont(format.font());
    const QBrush background = format.background();
    const QColor backgroundColor = background.style() == Qt::NoBrush
                                       ? data.context.palette.base().color()
                                       : background.color();
    const QPen border(StyleHelper::mergedColors(backgroundColor, foreground));
    for (const InlayHintChipRect &chip : chips) {
        const QRectF rect = chip.rect.translated(mainLayoutOffset);
        if (!rect.intersects(data.eventRect))
            continue;
        painter.setPen(border);
        painter.setBrush(background);
        painter.drawRoundedRect(
            rect, StyleHelper::SpacingTokens::RadiusS, StyleHelper::SpacingTokens::RadiusS);
        painter.setPen(foreground);
        painter.drawText(rect, Qt::AlignCenter, inlayHintDisplayLabel(chip.hint));
    }
    painter.restore();
}

std::optional<InlayHintChipRect> TextEditorWidgetPrivate::inlayHintAt(const QPoint &pos) const
{
    if (!displaySettings().displayInlayHints())
        return {};
    const QTextBlock block = q->cursorForPosition(pos).block();
    if (!block.isValid() || TextBlockUserData::suggestion(block))
        return {};
    const InlayHints hints = TextBlockUserData::inlayHints(block);
    if (hints.isEmpty())
        return {};
    const QPointF mainLayoutOffset
        = q->blockBoundingGeometry(block).translated(q->contentOffset()).topLeft()
          + QPointF(0, q->editorLayout()->mainLayoutOffset(block));
    const QTextLayout *layout = q->editorLayout()->blockLayout(block);
    const QList<InlayHintChipRect> chips
        = inlayHintChipRects(hints, block.text(), *layout, inlayHintFontMetrics());
    for (const InlayHintChipRect &chip : chips) {
        const QRectF rect = chip.rect.translated(mainLayoutOffset);
        if (rect.contains(pos))
            return InlayHintChipRect{rect, chip.hint};
    }
    return {};
}

void TextEditorWidgetPrivate::paintCursor(const PaintEventData &data, QPainter &painter) const
{
    for (const CursorData &cursor : data.cursors) {
        painter.setPen(cursor.pen);
        cursor.layout->drawCursor(&painter, cursor.offset, cursor.pos, q->cursorWidth());
    }
}

void TextEditorWidgetPrivate::setupBlockLayout(const PaintEventData &data,
                                               QPainter &painter,
                                               PaintEventBlockData &blockData) const
{
    blockData.layout = q->editorLayout()->blockLayout(data.block);

    QTextOption option = blockData.layout->textOption();
    const QList<QTextLayout::FormatRange> formats = blockData.layout->formats();
    const auto suppressing = std::find_if(formats.cbegin(), formats.cend(),
                                          [](const QTextLayout::FormatRange &range) {
        return range.format.hasProperty(SUPPRESS_COLORS_FORMAT_PROPERTY_ID);
    });
    if (data.suppressSyntaxInIfdefedOutBlock
            && TextBlockUserData::ifdefedOut(data.block)) {
        option.setFlags(option.flags() | QTextOption::SuppressColors);
        painter.setPen(data.ifdefedOutFormat.foreground().color());
    } else if (suppressing != formats.cend()) {
        option.setFlags(option.flags() | QTextOption::SuppressColors);
        painter.setPen(suppressing->format.colorProperty(SUPPRESS_COLORS_FORMAT_PROPERTY_ID));
    } else {
        option.setFlags(option.flags() & ~QTextOption::SuppressColors);
        painter.setPen(data.context.palette.text().color());
    }
    blockData.layout->setTextOption(option);
    blockData.layout->setFont(data.doc->defaultFont());
}

void TextEditorWidgetPrivate::setupSelections(const PaintEventData &data,
                                              PaintEventBlockData &blockData) const
{
    QList<QTextLayout::FormatRange> prioritySelections;

    int deltaPos = -1;
    int delta = 0;

    if (TextSuggestion *suggestion = TextBlockUserData::suggestion(data.block)) {
        deltaPos = suggestion->currentPosition() - data.block.position();
        const QString trailingText = data.block.text().mid(deltaPos);
        if (!trailingText.isEmpty()) {
            const int trailingIndex = suggestion->replacementDocument()
                                          ->firstBlock()
                                          .text()
                                          .indexOf(trailingText, deltaPos);
            if (trailingIndex >= 0)
                delta = std::max(trailingIndex - deltaPos, 0);
        }
    }

    for (int i = 0; i < data.context.selections.size(); ++i) {
        const QAbstractTextDocumentLayout::Selection &range = data.context.selections.at(i);
        const int selStart = range.cursor.selectionStart() - blockData.position;
        const int selEnd = range.cursor.selectionEnd() - blockData.position;
        if (selStart < blockData.length && selEnd >= 0
            && selEnd >= selStart) {
            QTextLayout::FormatRange o;
            o.start = selStart;
            o.length = selEnd - selStart;
            o.format = range.format;
            QTextLayout::FormatRange rest;
            rest.start = -1;
            if (deltaPos >= 0 && delta != 0) {
                if (o.start >= deltaPos) {
                    o.start += delta;
                } else if (o.start + o.length > deltaPos) {
                    // the format range starts before and ends after the position so we need to
                    // split the format into before and after the suggestion format ranges
                    rest.start = deltaPos + delta;
                    rest.length = o.length - (deltaPos - o.start);
                    rest.format = o.format;
                    o.length = deltaPos - o.start;
                }
            }

            o.format = range.format;
            if (data.textCursor.hasSelection() && data.textCursor == range.cursor
                && data.textCursor.anchor() == range.cursor.anchor()) {
                const QTextCharFormat selectionFormat = data.fontSettings.toTextCharFormat(C_SELECTION);
                if (selectionFormat.background().style() != Qt::NoBrush)
                    o.format.setBackground(selectionFormat.background());
                o.format.setForeground(selectionFormat.foreground());
            }
            if ((data.textCursor.hasSelection() && i == data.context.selections.size() - 1)
                || (o.format.foreground().style() == Qt::NoBrush
                && o.format.underlineStyle() != QTextCharFormat::NoUnderline
                && o.format.background() == Qt::NoBrush)) {
                if (q->selectionVisible(data.block.blockNumber())) {
                    prioritySelections.append(o);
                    if (rest.start >= 0)
                        prioritySelections.append(rest);
                }
            } else {
                blockData.selections.append(o);
                if (rest.start >= 0)
                    blockData.selections.append(rest);
            }
        }
    }
    blockData.selections.append(prioritySelections);
}

static CursorData generateCursorData(const int cursorPos,
                                     const PaintEventData &data,
                                     const PaintEventBlockData &blockData,
                                     QPainter &painter)
{
    CursorData cursorData;
    cursorData.layout = blockData.layout;
    cursorData.offset = data.mainLayoutOffset;
    cursorData.pos = cursorPos;
    cursorData.pen = painter.pen();
    return cursorData;
}

static bool blockContainsCursor(const PaintEventBlockData &blockData, const QTextCursor &cursor)
{
    const int pos = cursor.position();
    return pos >= blockData.position && pos < blockData.position + blockData.length;
}

QList<QTextCursor> TextEditorWidgetPrivate::paintedCursors() const
{
    if (m_paintOnlyMainCursor && !m_cursors.isNull())
        return {m_cursors.mainCursor()};
    return m_cursors.cursors();
}

void TextEditorWidgetPrivate::addCursorsPosition(PaintEventData &data,
                                                 QPainter &painter,
                                                 const PaintEventBlockData &blockData,
                                                 const QList<QTextCursor> &paintedCursors) const
{
    const auto addCursor = [&](int positionInBlock) {
        CursorData cursorData = generateCursorData(positionInBlock, data, blockData, painter);
        // a cursor at the position of an inlay hint belongs in front of the hints that
        // move behind typed text
        cursorData.offset.rx()
            -= inlayHintWidthAfterCursorAt(data.block, *blockData.layout, positionInBlock);
        data.cursors.append(cursorData);
    };
    if (!m_dndCursor.isNull()) {
        if (blockContainsCursor(blockData, m_dndCursor))
            addCursor(m_dndCursor.positionInBlock());
    } else {
        for (const QTextCursor &cursor : paintedCursors) {
            if (blockContainsCursor(blockData, cursor))
                addCursor(cursor.positionInBlock());
        }
    }
}

bool TextEditorWidgetPrivate::isBlockVisibleInEditor(const QTextBlock &block) const
{
    TextEditorLayout *layout = q->editorLayout();
    return !layout || !layout->hasEditorHiddenBlocks() || layout->isBlockVisibleInEditor(block);
}

QTextBlock TextEditorWidgetPrivate::nextVisibleBlock(const QTextBlock &block) const
{
    QTextBlock nextVisibleBlock = block.next();
    while (nextVisibleBlock.isValid()
           && (!nextVisibleBlock.isVisible() || !isBlockVisibleInEditor(nextVisibleBlock))) {
        nextVisibleBlock = nextVisibleBlock.next();
    }
    return nextVisibleBlock;
}

QTextBlock TextEditorWidgetPrivate::previousVisibleBlock(const QTextBlock &block) const
{
    QTextBlock previousVisibleBlock = block.previous();
    while (previousVisibleBlock.isValid()
           && (!previousVisibleBlock.isVisible()
               || !isBlockVisibleInEditor(previousVisibleBlock))) {
        previousVisibleBlock = previousVisibleBlock.previous();
    }
    return previousVisibleBlock;
}

void TextEditorWidgetPrivate::scheduleCleanupAnnotationCache()
{
    if (cleanupAnnotationRectsScheduled)
        return;
    QMetaObject::invokeMethod(this,
                              &TextEditorWidgetPrivate::cleanupAnnotationCache,
                              Qt::QueuedConnection);
    cleanupAnnotationRectsScheduled = true;
}

void TextEditorWidgetPrivate::cleanupAnnotationCache()
{
    cleanupAnnotationRectsScheduled = false;
    const int firstVisibleBlock = q->firstVisibleBlockNumber();
    const int lastVisibleBlock = q->lastVisibleBlockNumber();
    auto lineIsVisble = [&](int blockNumber){
        auto behindFirstVisibleBlock = [&](){
            return firstVisibleBlock >= 0 && blockNumber >= firstVisibleBlock;
        };
        auto beforeLastVisibleBlock = [&](){
            return lastVisibleBlock < 0 ||  (lastVisibleBlock >= 0 && blockNumber <= lastVisibleBlock);
        };
        return behindFirstVisibleBlock() && beforeLastVisibleBlock();
    };
    auto it = m_annotationRects.begin();
    auto end = m_annotationRects.end();
    while (it != end) {
        if (!lineIsVisble(it.key()))
            it = m_annotationRects.erase(it);
        else
            ++it;
    }
}

void TextEditorWidget::paintEvent(QPaintEvent *e)
{
    PaintEventData data(this, e, contentOffset());
    QTC_ASSERT(data.documentLayout, return);

    QPainter painter(viewport());
    // Set a brush origin so that the WaveUnderline knows where the wave started
    painter.setBrushOrigin(data.mainLayoutOffset);
    painter.setClipRect(data.eventRect);

    data.block = firstVisibleBlock();
    // the block loop below only ever processes visible blocks; make sure it
    // does not start on one hidden in this widget's layout (a collapsed line)
    if (data.block.isValid() && !d->isBlockVisibleInEditor(data.block))
        data.block = d->nextVisibleBlock(data.block);
    data.context = getPaintContext();
    const QTextCharFormat textFormat = textDocument()->fontSettings().toTextCharFormat(C_TEXT);
    data.context.palette.setBrush(QPalette::Text, textFormat.foreground());
    data.context.palette.setBrush(QPalette::Base, textFormat.background());

    { // paint background
        d->paintWidgetBackground(data, painter);
        // draw background to the right of the wrap column before everything else
        d->paintRightMarginArea(data, painter);
        // paint a blended background color depending on scope depth
        d->paintBlockHighlight(data, painter);
        // paint background of ifdefed out blocks in bigger chunks
        d->paintIfDefedOutBlocks(data, painter);
        d->paintRightMarginLine(data, painter);
        // paint find scope on top of ifdefed out blocks and right margin
        d->paintFindScope(data, painter);
        // paint search results on top of the find scope
        d->paintSearchResultOverlay(data, painter);
        // paint selection highlights
        d->paintSelectionOverlay(data, painter);
    }

    if (!suggestionVisible())
        paintPlaceholderText(&painter);

    const QList<QTextCursor> paintedCursors = d->paintedCursors();
    while (data.block.isValid()) {

        PaintEventBlockData blockData;
        blockData.boundingRect = blockBoundingRect(data.block).translated(data.mainLayoutOffset);

        const int mainLayoutOffset = editorLayout()->mainLayoutOffset(data.block);
        data.mainLayoutOffset.ry() += mainLayoutOffset;

        if (blockData.boundingRect.bottom() >= data.eventRect.top()
                && blockData.boundingRect.top() <= data.eventRect.bottom()) {

            data.documentLayout->ensureBlockLayout(data.block);
            d->setupBlockLayout(data, painter, blockData);
            blockData.position = data.block.position();
            blockData.length = data.block.length();
            d->setupSelections(data, blockData);

            d->paintLineHighlight(data, painter);
            d->paintAnnotationHoverHighlight(data, blockData, painter);

            bool drawCursor = false;
            bool drawCursorAsBlock = false;
            if (d->m_dndCursor.isNull()) {
                drawCursor = d->m_cursorVisible
                             && Utils::anyOf(paintedCursors, [&](const QTextCursor &cursor) {
                                    return blockContainsCursor(blockData, cursor);
                                });
                drawCursorAsBlock = drawCursor && overwriteMode();
            } else {
                drawCursor = blockContainsCursor(blockData, d->m_dndCursor);
            }

            if (drawCursorAsBlock) {
                for (const QTextCursor &cursor : paintedCursors) {
                    if (blockContainsCursor(blockData, cursor))
                        d->paintCursorAsBlock(data, painter, blockData, cursor.position());
                }
            }

            QPointF paintOffset = data.mainLayoutOffset;
            paintOffset.ry() -= mainLayoutOffset;
            paintBlock(&painter, data.block, paintOffset, blockData.selections, data.eventRect);
            d->paintInlayHints(data, painter, blockData, data.mainLayoutOffset);

            if (!d->m_displaySettings.m_showBreak.isEmpty() && blockData.layout->lineCount() > 1) {
                // Draw the wrapped-line marker (vim's 'showbreak') into the room
                // the layout reserved at the start of each continuation line.
                painter.save();
                painter.setFont(data.block.charFormat().font());
                painter.setPen(data.context.palette.text().color());
                const QString marker = d->m_displaySettings.m_showBreak;
                const qreal markerWidth = painter.fontMetrics().horizontalAdvance(marker);
                const qreal blockLeft = paintOffset.x() + document()->documentMargin();
                const bool beforeIndent = d->m_displaySettings.m_breakindentSbr;
                for (int i = 1; i < blockData.layout->lineCount(); ++i) {
                    const QTextLine line = blockData.layout->lineAt(i);
                    const qreal x = beforeIndent ? blockLeft
                                                 : paintOffset.x() + line.x() - markerWidth;
                    painter.drawText(QPointF(x, paintOffset.y() + line.y() + line.ascent()), marker);
                }
                painter.restore();
            }

            if (data.isEditable && !blockData.layout->preeditAreaText().isEmpty()) {
                if (data.context.cursorPosition < -1) {
                    const int cursorPos = blockData.layout->preeditAreaPosition()
                                          - (data.context.cursorPosition + 2);
                    data.cursors = {generateCursorData(cursorPos, data, blockData, painter)};
                }
            } else if (drawCursor && !drawCursorAsBlock) {
                d->addCursorsPosition(data, painter, blockData, paintedCursors);
            }
            d->paintIndentDepth(data, painter, blockData);
            // the main layout starts below potential additional layout items
            const qreal mainLayoutTop = blockData.boundingRect.top() + mainLayoutOffset;
            d->paintAdditionalVisualWhitespaces(data, painter, mainLayoutTop);
            d->paintReplacement(data, painter, mainLayoutTop);
            blockData.scopeLabelRect = d->paintScopeLabel(data, blockData, painter, mainLayoutTop);
            d->updateLineAnnotation(data, blockData, painter);
        }

        data.mainLayoutOffset.ry() += blockData.boundingRect.height() - mainLayoutOffset;

        if (data.mainLayoutOffset.y() > data.viewportRect.height())
            break;

        data.block = data.block.next();

        if (!data.block.isVisible() || !d->isBlockVisibleInEditor(data.block)) {
            if (data.block.blockNumber() == d->visibleFoldedBlockNumber) {
                data.visibleCollapsedBlock = data.block;
                data.visibleCollapsedBlockOffset = data.mainLayoutOffset;
            }

            data.block = d->nextVisibleBlock(data.block);
        }
    }

    painter.setPen(data.context.palette.text().color());

    d->updateAnimator(d->m_bracketsAnimator, painter);
    d->updateAnimator(d->m_autocompleteAnimator, painter);

    d->paintOverlays(data, painter);

    // draw the cursor last, on top of everything
    d->paintCursor(data, painter);

    // paint a popup with the content of the collapsed block
    drawCollapsedBlockPopup(painter, data.visibleCollapsedBlock,
                            data.visibleCollapsedBlockOffset, data.eventRect);
}

void TextEditorWidget::paintBlock(QPainter *painter,
                                  const QTextBlock &block,
                                  const QPointF &offset,
                                  const QList<QTextLayout::FormatRange> &selections,
                                  const QRect &clipRect) const
{
    if (TextSuggestion *suggestion = TextBlockUserData::suggestion(block)) {
        QTextBlock suggestionBlock = suggestion->replacementDocument()->firstBlock();
        QPointF suggestionOffset = offset;
        suggestionOffset.rx() += document()->documentMargin();
        while (suggestionBlock.isValid()) {
            const QList<QTextLayout::FormatRange> blockSelections
                = suggestionBlock.blockNumber() == 0 ? selections
                                                      : QList<QTextLayout::FormatRange>{};
            suggestionBlock.layout()->draw(painter,
                                            suggestionOffset,
                                            blockSelections,
                                            clipRect);
            suggestionOffset.ry() += suggestion->replacementDocument()
                                         ->documentLayout()
                                         ->blockBoundingRect(suggestionBlock)
                                         .height();
            suggestionBlock = suggestionBlock.next();
        }
        return;
    }

    editorLayout()->paintBlock(block, painter, offset, selections, clipRect);
}

int TextEditorWidget::visibleFoldedBlockNumber() const
{
    return d->visibleFoldedBlockNumber;
}

void TextEditorWidget::drawCollapsedBlockPopup(QPainter &painter,
                                               const QTextBlock &block,
                                               QPointF offset,
                                               const QRect &clip)
{
    if (!block.isValid())
        return;

    int margin = int(block.document()->documentMargin());
    qreal maxWidth = 0;
    qreal blockHeight = 0;
    QTextBlock b = block;

    while (!b.isVisible()) {
        b.setVisible(true); // make sure block bounding rect works
        QRectF r = blockBoundingRect(b).translated(offset);

        QTextLayout *layout = editorLayout()->blockLayout(b);
        for (int i = layout->lineCount()-1; i >= 0; --i)
            maxWidth = qMax(maxWidth, layout->lineAt(i).naturalTextWidth() + 2*margin);

        blockHeight += r.height();

        b.setVisible(false); // restore previous state
        b.setLineCount(0); // restore 0 line count for invisible block
        b = b.next();
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(.5, .5);
    QBrush brush = textDocument()->fontSettings().toTextCharFormat(C_TEXT).background();
    const QTextCharFormat ifdefedOutFormat = textDocument()->fontSettings().toTextCharFormat(
        C_DISABLED_CODE);
    if (ifdefedOutFormat.hasProperty(QTextFormat::BackgroundBrush))
        brush = ifdefedOutFormat.background();
    painter.setBrush(brush);
    painter.drawRoundedRect(QRectF(offset.x(),
                                   offset.y(),
                                   maxWidth, blockHeight).adjusted(0, 0, 0, 0), 3, 3);
    painter.restore();

    QTextBlock end = b;
    b = block;
    while (b != end) {
        b.setVisible(true); // make sure block bounding rect works
        QRectF r = blockBoundingRect(b).translated(offset);
        QTextLayout *layout = editorLayout()->blockLayout(b);
        QList<QTextLayout::FormatRange> selections;
        layout->draw(&painter, offset, selections, clip);

        b.setVisible(false); // restore previous state
        b.setLineCount(0); // restore 0 line count for invisible block
        offset.ry() += r.height();
        b = b.next();
    }
}

QWidget *TextEditorWidget::extraArea() const
{
    return d->m_extraArea;
}

/*!
    Returns the width of the column in the extra area that shows the leading
    texts of the marks, including the space after it, or 0 if there is none.

    \sa TextMark::setLeadingText()
*/
int TextEditorWidget::leadingTextColumnWidth() const
{
    const int width = d->leadingTextWidth();
    return width ? width + d->m_extraArea->fontMetrics().horizontalAdvance(QLatin1Char(' ')) : 0;
}

void TextEditorWidget::setAnnotationGutter(std::optional<AnnotationGutter> gutter)
{
    const bool wasVisible = hasAnnotationGutter();
    const QFontMetrics metrics = d->m_extraArea->fontMetrics();
    const int previousWidth = d->annotationGutterWidth(metrics);
    if (!gutter) {
        d->m_annotationGutterWidthSample.clear();
    } else if (!gutter->items.isEmpty()
               && (!d->m_annotationGutter
                   || !gutter->items.isSharedWith(d->m_annotationGutter->items))) {
        int widest = -1;
        const int widthLimit = 40 * metrics.horizontalAdvance('0');
        for (const auto &item : std::as_const(gutter->items)) {
            const int width = metrics.horizontalAdvance(item.text);
            if (width > widest) {
                widest = width;
                d->m_annotationGutterWidthSample = item.text;
                if (widest >= widthLimit)
                    break;
            }
        }
    }
    d->updateAnnotationHover(-1);
    d->m_annotationGutter = std::move(gutter);
    if (previousWidth != d->annotationGutterWidth(metrics))
        d->slotUpdateExtraAreaWidth();
    d->m_extraArea->update();
    if (wasVisible != hasAnnotationGutter())
        emit annotationGutterVisibilityChanged();
}

bool TextEditorWidget::hasAnnotationGutter() const
{
    return d->m_annotationGutter.has_value();
}

int TextEditorWidgetPrivate::annotationGutterWidth(const QFontMetrics &metrics) const
{
    using namespace StyleHelper::SpacingTokens;
    if (!m_annotationGutter)
        return 0;
    if (m_annotationGutter->colorOnly)
        return PaddingHS;
    const int digitWidth = metrics.horizontalAdvance('0');
    const int textWidth = m_annotationGutterWidthSample.isEmpty()
                              ? 10 * digitWidth
                              : metrics.horizontalAdvance(m_annotationGutterWidthSample);
    return qBound(digitWidth, textWidth, 40 * digitWidth) + PaddingHS + PaddingHXs;
}

bool TextEditorWidgetPrivate::isInAnnotationGutter(int x) const
{
    const QFontMetrics fm = m_extraArea->fontMetrics();
    const int foldingWidth = m_codeFoldingVisible
                                 ? (globalFontSettings().lineSpacing() == 100
                                        ? foldBoxWidth(fm) : foldBoxWidth())
                                 : 0;
    const int right = m_extraArea->width() - foldingWidth - diffChangeSignWidth(fm);
    return x >= right - annotationGutterWidth(fm) && x < right;
}

const TextEditorWidget::AnnotationGutterItem *TextEditorWidgetPrivate::annotationGutterItem(
    int blockNumber) const
{
    if (!m_annotationGutter || blockNumber < 0 || blockNumber >= m_annotationGutter->lineItems.size())
        return nullptr;
    const int index = m_annotationGutter->lineItems.at(blockNumber);
    if (index < 0 || index >= m_annotationGutter->items.size())
        return nullptr;
    return &m_annotationGutter->items.at(index);
}

bool TextEditorWidgetPrivate::sharesAnnotationGroup(
    const TextEditorWidget::AnnotationGutterItem *item, int otherLine) const
{
    const auto *other = annotationGutterItem(otherLine);
    return other == item || (other && item->displayGroup.isValid()
                             && other->displayGroup == item->displayGroup);
}

void TextEditorWidgetPrivate::updateAnnotationHover(int line)
{
    if (line >= 0 && line >= m_firstHoveredAnnotationLine && line <= m_lastHoveredAnnotationLine)
        return;

    int first = -1;
    int last = -1;
    const auto *item = annotationGutterItem(line);
    const QString id = item ? item->id : QString();
    if (item && id.isEmpty() && item->displayGroup.isValid()) {
        first = last = line;
        while (sharesAnnotationGroup(item, first - 1))
            --first;
        while (sharesAnnotationGroup(item, last + 1))
            ++last;
    }
    if (id == m_hoveredAnnotationId && first == m_firstHoveredAnnotationLine
        && last == m_lastHoveredAnnotationLine) {
        return;
    }
    m_hoveredAnnotationId = id;
    m_firstHoveredAnnotationLine = first;
    m_lastHoveredAnnotationLine = last;
    q->viewport()->update();
}


int TextEditorWidget::extraAreaWidth(int *markWidthPtr) const
{
    auto documentLayout = qobject_cast<TextDocumentLayout*>(document()->documentLayout());
    if (!documentLayout)
        return 0;

    if (!d->m_marksVisible && documentLayout->hasMarks)
        d->m_marksVisible = true;

    if (!d->m_marksVisible && !d->m_lineNumbersVisible && !d->m_codeFoldingVisible
        && !d->m_annotationGutter
        && !(d->m_displaySettings.m_markDiffChangeSigns && d->hasDiffChangeSigns())) {
        return 0;
    }

    int space = 0;
    const QFontMetrics fm(d->m_extraArea->fontMetrics());

    if (d->m_lineNumbersVisible) {
        QFont fnt = d->m_extraArea->font();
        // this works under the assumption that bold or italic
        // can only make a font wider
        const QTextCharFormat currentLineNumberFormat
            = textDocument()->fontSettings().toTextCharFormat(C_CURRENT_LINE_NUMBER);
        fnt.setBold(currentLineNumberFormat.font().bold());
        fnt.setItalic(currentLineNumberFormat.font().italic());
        const QFontMetrics linefm(fnt);

        space += linefm.horizontalAdvance(QLatin1Char('9')) * lineNumberDigits();
    }
    space += leadingTextColumnWidth();
    int markWidth = 0;

    if (d->m_marksVisible) {
        if (globalFontSettings().lineSpacing() == 100)
            markWidth += fm.lineSpacing() + 2;
        else
            markWidth += globalFontSettings().data().lineSpacing() + 2;

//     if (documentLayout->doubleMarkCount)
//         markWidth += fm.lineSpacing() / 3;
        space += markWidth;
    } else {
        space += 2;
    }

    if (markWidthPtr)
        *markWidthPtr = markWidth;

    space += 4;

    space += d->diffChangeSignWidth(fm) + d->annotationGutterWidth(fm);

    if (d->m_codeFoldingVisible) {
        if (globalFontSettings().lineSpacing() == 100)
            space += foldBoxWidth(fm);
        else
            space += foldBoxWidth();
    }

    if (viewportMargins() != QMargins{isLeftToRight() ? space : 0, 0, isLeftToRight() ? 0 : space, 0})
        d->slotUpdateExtraAreaWidth(space);

    return space;
}

void TextEditorWidgetPrivate::setBackgroundColor()
{
    auto localPalette = q->palette();
    QColor fontBackgroundColor;
    if (m_marginSettings.m_tintMarginArea)
        fontBackgroundColor = blendRightMarginColor(m_document->fontSettings(), false);
    else
        fontBackgroundColor = m_document->fontSettings().toTextCharFormat(C_TEXT).background().color();
    if (localPalette.window() != fontBackgroundColor) {
        localPalette.setColor(QPalette::Window, fontBackgroundColor);
        q->setPalette(localPalette);
        q->setAutoFillBackground(true);
        q->setBackgroundVisible(true);
    }
}

bool TextEditorWidgetPrivate::detectCombinedEditor() const
{
    auto qParent = q->parent();
    const auto maxParentDepth = 3;
    auto parentLevel = 1;
    while (qParent && parentLevel < maxParentDepth) {
        if (qobject_cast<QSplitter *>(qParent) != nullptr)
            return true;
        qParent = qParent->parent();
        parentLevel++;
    }
    return false;
}

void TextEditorWidgetPrivate::updateCenteringContentMargins()
{
    if (!m_isCombinedEditor) {
        int margin = q->width() * (100 - m_marginSettings.m_centerEditorContentWidthPercent) / 200;
        q->setEditorTextMargin(
            "TextEditor.ContentMarginWidth", Qt::LeftEdge, margin);
        q->setEditorTextMargin(
            "TextEditor.ContentMarginWidth", Qt::RightEdge, margin);
    }
}

void TextEditorWidgetPrivate::slotUpdateExtraAreaWidth(std::optional<int> width)
{
    if (!width.has_value())
        width = q->extraAreaWidth();

    q->setEditorTextMargin(
        "TextEditor.ExtraAreaWidth",  q->isLeftToRight() ? Qt::LeftEdge : Qt::RightEdge , *width);

    updateCenteringContentMargins();
}

void TextEditorWidgetPrivate::slotUpdateBlockCount()
{
    slotUpdateExtraAreaWidth();
    m_foldedBlockCache.clear();
    QTextBlock block = q->document()->firstBlock();
    while (block.isValid()) {
        if (TextBlockUserData::isFolded(block))
            m_foldedBlockCache += block.blockNumber();
        block = block.next();
    }
}

struct Internal::ExtraAreaPaintEventData
{
    ExtraAreaPaintEventData(const TextEditorWidget *editor, TextEditorWidgetPrivate *d)
        : doc(editor->document())
        , documentLayout(qobject_cast<TextDocumentLayout*>(doc->documentLayout()))
        , selectionStart(editor->textCursor().selectionStart())
        , selectionEnd(editor->textCursor().selectionEnd())
        , fontMetrics(d->m_extraArea->font())
        , lineSpacing(fontMetrics.lineSpacing())
        , markWidth(d->m_marksVisible ? lineSpacing : 0)
        , leadingTextWidth(d->leadingTextWidth())
        , signWidth(d->diffChangeSignWidth(fontMetrics))
        , annotationGutterWidth(d->annotationGutterWidth(fontMetrics))
        , collapseColumnWidth(d->m_codeFoldingVisible
                                  ? (globalFontSettings().lineSpacing() == 100
                                         ? foldBoxWidth(fontMetrics) : foldBoxWidth())
                                  : 0)
        , extraAreaWidth(d->m_extraArea->width() - collapseColumnWidth)
        , currentLineNumberFormat(
              editor->textDocument()->fontSettings().toTextCharFormat(C_CURRENT_LINE_NUMBER))
        , palette(d->m_extraArea->palette())
    {
        if (globalFontSettings().lineSpacing() != 100) {
            lineSpacing = globalFontSettings().data().lineSpacing();
            markWidth = d->m_marksVisible ? lineSpacing : 0;
        }
        palette.setCurrentColorGroup(QPalette::Active);
    }
    QTextBlock block;
    int previousBlockNumber = -2;
    const QTextDocument *doc;
    const TextDocumentLayout *documentLayout;
    const int selectionStart;
    const int selectionEnd;
    const QFontMetrics fontMetrics;
    int lineSpacing;
    int markWidth;
    const int leadingTextWidth;
    int signWidth;
    const int annotationGutterWidth;
    int collapseColumnWidth;
    const int extraAreaWidth;
    const QTextCharFormat currentLineNumberFormat;
    QPalette palette;
};

void TextEditorWidgetPrivate::paintLineNumbers(QPainter &painter,
                                               const ExtraAreaPaintEventData &data,
                                               const QRectF &blockBoundingRect) const
{
    if (!m_lineNumbersVisible)
        return;

    const QString &number = q->lineNumber(data.block.blockNumber());
    const bool selected = (
                (data.selectionStart < data.block.position() + data.block.length()
                 && data.selectionEnd > data.block.position())
                || (data.selectionStart == data.selectionEnd && data.selectionEnd == data.block.position())
                );
    if (selected) {
        painter.save();
        QFont f = painter.font();
        f.setBold(data.currentLineNumberFormat.font().bold());
        f.setItalic(data.currentLineNumberFormat.font().italic());
        painter.setFont(f);
        painter.setPen(data.currentLineNumberFormat.foreground().color());
        if (data.currentLineNumberFormat.background() != Qt::NoBrush) {
            painter.fillRect(QRectF(0, blockBoundingRect.top(),
                                   data.extraAreaWidth, blockBoundingRect.height()),
                             data.currentLineNumberFormat.background().color());
        }
    }

    QRectF rect;
    rect.setX(data.markWidth);
    rect.setY(blockBoundingRect.top() + q->editorLayout()->mainLayoutOffset(data.block));
    // leave room on the right for the +/- diff sign column, when present
    rect.setWidth(data.extraAreaWidth - data.markWidth - data.signWidth
                  - data.annotationGutterWidth - 4);
    rect.setHeight(blockBoundingRect.height());
    painter.drawText(rect, Qt::AlignRight, number);
    if (selected)
        painter.restore();
}

void TextEditorWidgetPrivate::paintAnnotationGutter(QPainter &painter,
                                                   const ExtraAreaPaintEventData &data,
                                                   const QRectF &blockBoundingRect) const
{
    if (!data.annotationGutterWidth)
        return;
    using namespace StyleHelper::SpacingTokens;
    const int x = data.extraAreaWidth - data.signWidth - data.annotationGutterWidth;
    painter.save();
    painter.setPen(data.palette.color(QPalette::Mid));
    painter.drawLine(QPointF(x, blockBoundingRect.top()), QPointF(x, blockBoundingRect.bottom()));
    const auto *item = annotationGutterItem(data.block.blockNumber());
    if (!item) {
        painter.restore();
        return;
    }
    const QColor color = item->foreground.isValid()
                             ? StyleHelper::ensureReadableOn(data.palette.color(QPalette::Window),
                                                            item->foreground)
                             : data.palette.color(QPalette::WindowText);
    const int line = data.block.blockNumber();
    const bool continuation = data.previousBlockNumber == line - 1
                              && sharesAnnotationGroup(item, line - 1);
    QRectF stripe(x + 2, blockBoundingRect.top(), PaddingHS - 3, blockBoundingRect.height());
    if (!continuation)
        stripe.adjust(0, 1, 0, 0);
    painter.fillRect(stripe, item->foreground.isValid() ? color : data.palette.color(QPalette::Mid));

    if (!m_annotationGutter->colorOnly && !continuation) {
        painter.setPen(color);
        const qreal textTop = blockBoundingRect.top() + q->editorLayout()->mainLayoutOffset(data.block);
        qreal y = qMax(qreal(0), textTop);
        if (textTop < 0 && (!sharesAnnotationGroup(item, line + 1)
                            || nextVisibleBlock(data.block).blockNumber() != line + 1)) {
            // Let the next annotation push this one offscreen at the end of its group.
            y = qMin(y, blockBoundingRect.bottom() - data.fontMetrics.height());
        }
        const int width = qMax(0, data.annotationGutterWidth - PaddingHS - PaddingHXs);
        painter.drawText(QRectF(x + PaddingHS, y, width, blockBoundingRect.height()),
                         Qt::AlignLeft | Qt::AlignTop,
                         data.fontMetrics.elidedText(item->text, Qt::ElideRight, width));
    }
    painter.restore();
}

// At most a third of the editor, so that a long text cannot push the code out
// of view.
int TextEditorWidgetPrivate::leadingTextWidth() const
{
    const QStringList texts = m_document->markLeadingTexts();
    const QFont font = m_extraArea->font();
    if (texts != m_leadingTexts || font != m_leadingTextFont) {
        const QFontMetrics fm(font);
        m_leadingTextWidth = 0;
        for (const QString &text : texts)
            m_leadingTextWidth = std::max(m_leadingTextWidth, fm.horizontalAdvance(text));
        m_leadingTextFont = font;
    }
    // Share the document's list, so that the next comparison is a pointer check.
    m_leadingTexts = texts;
    return std::min(m_leadingTextWidth, q->width() / 3);
}

void TextEditorWidgetPrivate::paintLeadingTexts(QPainter &painter,
                                                const ExtraAreaPaintEventData &data,
                                                const QRectF &blockBoundingRect) const
{
    auto userData = static_cast<TextBlockUserData *>(data.block.userData());
    if (!userData || data.leadingTextWidth == 0)
        return;
    QStringList texts;
    const TextMarks marks = userData->marks();
    for (const TextMark *mark : marks) {
        if (mark->isVisible() && !mark->leadingText().isEmpty())
            texts.append(mark->leadingText());
    }
    if (texts.isEmpty())
        return;
    const QRectF rect(data.markWidth,
                      blockBoundingRect.top() + q->editorLayout()->mainLayoutOffset(data.block),
                      data.leadingTextWidth,
                      blockBoundingRect.height());
    painter.drawText(rect,
                     Qt::AlignLeft,
                     data.fontMetrics.elidedText(texts.join(' '), Qt::ElideRight,
                                                 data.leadingTextWidth));
}

void TextEditorWidgetPrivate::paintTextMarks(QPainter &painter, const ExtraAreaPaintEventData &data,
                                             const QRectF &blockBoundingRect) const
{
    auto userData = static_cast<TextBlockUserData*>(data.block.userData());
    if (!userData || !m_marksVisible)
        return;
    TextMarks marks = userData->marks();
    QList<QIcon> icons;
    auto end = marks.crend();
    int marksWithIconCount = 0;
    QIcon overrideIcon;
    for (auto it = marks.crbegin(); it != end; ++it) {
        if ((*it)->isVisible()) {
            const QIcon icon = (*it)->icon();
            if (!icon.isNull()) {
                if ((*it)->isLocationMarker()) {
                    overrideIcon = icon;
                } else {
                    if (icons.size() < 3
                            && !Utils::contains(icons, Utils::equal(&QIcon::cacheKey, icon.cacheKey()))) {
                        icons << icon;
                    }
                    ++marksWithIconCount;
                }
            }
        }
    }


    int size = data.lineSpacing - 1;
    int xoffset = 0;
    // marks belong to the block's text, which starts below additional layout
    // items like inline diff ghost rows
    int yoffset = blockBoundingRect.top() + q->editorLayout()->mainLayoutOffset(data.block);

    painter.save();
    const QScopeGuard cleanup([&painter, size, yoffset, xoffset, overrideIcon] {
        if (!overrideIcon.isNull()) {
            const QRect r(xoffset, yoffset, size, size);
            overrideIcon.paint(&painter, r, Qt::AlignCenter);
        }
        painter.restore();
    });

    if (icons.isEmpty())
        return;

    if (icons.size() == 1) {
        const QRect r(xoffset, yoffset, size, size);
        icons.first().paint(&painter, r, Qt::AlignCenter);
        return;
    }
    size = size / 2;
    for (const QIcon &icon : std::as_const(icons)) {
        const QRect r(xoffset, yoffset, size, size);
        icon.paint(&painter, r, Qt::AlignCenter);
        if (xoffset != 0) {
            yoffset += size;
            xoffset = 0;
        } else {
            xoffset = size;
        }
    }
    QFont font = painter.font();
    font.setPixelSize(size);
    painter.setFont(font);

    const QColor color = data.currentLineNumberFormat.foreground().color();
    if (color.isValid())
        painter.setPen(color);

    const QRect r(size, blockBoundingRect.top() + size, size, size);
    const QString detail = marksWithIconCount > 9 ? QString("+")
                                                  : QString::number(marksWithIconCount);
    painter.drawText(r, Qt::AlignRight, detail);
}

static void drawRectBox(QPainter *painter, const QRect &rect, const QPalette &pal)
{
    painter->save();
    painter->setOpacity(0.5);
    painter->fillRect(rect, pal.brush(QPalette::Highlight));
    painter->restore();
}

void TextEditorWidgetPrivate::paintCodeFolding(QPainter &painter,
                                               const ExtraAreaPaintEventData &data,
                                               const QRectF &blockBoundingRect) const
{
    if (!m_codeFoldingVisible)
        return;

    int extraAreaHighlightFoldBlockNumber = -1;
    int extraAreaHighlightFoldEndBlockNumber = -1;
    if (!m_highlightBlocksInfo.isEmpty()) {
        extraAreaHighlightFoldBlockNumber = m_highlightBlocksInfo.open.last();
        extraAreaHighlightFoldEndBlockNumber = m_highlightBlocksInfo.close.first();
    }

    const QTextBlock &nextBlock = data.block.next();

    bool drawBox = TextBlockUserData::foldingIndent(data.block)
                   < TextBlockUserData::foldingIndent(nextBlock);
    if (drawBox) {
        qCDebug(foldingLog) << "need to paint folding marker";
        qCDebug(foldingLog) << "folding indent for line" << (data.block.blockNumber() + 1) << "is"
                            << TextBlockUserData::foldingIndent(data.block);
        qCDebug(foldingLog) << "folding indent for line" << (nextBlock.blockNumber() + 1) << "is"
                            << TextBlockUserData::foldingIndent(nextBlock);
    }

    const int blockNumber = data.block.blockNumber();
    bool active = blockNumber == extraAreaHighlightFoldBlockNumber;
    bool hovered = blockNumber >= extraAreaHighlightFoldBlockNumber
            && blockNumber <= extraAreaHighlightFoldEndBlockNumber;

    int boxWidth = 0;
    if (globalFontSettings().lineSpacing() == 100)
        boxWidth = foldBoxWidth(data.fontMetrics);
    else
        boxWidth = foldBoxWidth();

    // additional layout items rendered above the block do not belong to the
    // foldable text
    const int mainLayoutOffset = q->editorLayout()->mainLayoutOffset(data.block);

    if (hovered) {
        int itop = qRound(blockBoundingRect.top()) + mainLayoutOffset;
        int ibottom = qRound(blockBoundingRect.bottom());
        QRect box = QRect(data.extraAreaWidth + 1, itop, boxWidth - 2, ibottom - itop);
        drawRectBox(&painter, box, data.palette);
    }

    if (drawBox) {
        bool expanded = nextBlock.isVisible();
        int size = boxWidth/4;
        QRect box(data.extraAreaWidth + size,
                  int(blockBoundingRect.top()) + mainLayoutOffset + size,
                  2 * (size) + 1, 2 * (size) + 1);
        drawFoldingMarker(&painter, data.palette, box, expanded, active, hovered);
    }

}

void TextEditorWidgetPrivate::paintRevisionMarker(QPainter &painter,
                                                  const ExtraAreaPaintEventData &data,
                                                  const QRectF &blockBoundingRect) const
{
    if (m_revisionsVisible && data.block.revision() != data.documentLayout->lastSaveRevision) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, false);
        if (data.block.revision() < 0)
            painter.setPen(QPen(Qt::darkGreen, 2));
        else
            painter.setPen(QPen(Qt::red, 2));
        // the revision concerns the block's text, not the additional layout
        // items rendered above (mainLayoutOffset) or below it (spacers padding
        // the block to align with a side by side counterpart)
        TextEditorLayout *layout = q->editorLayout();
        const int mainOffset = layout->mainLayoutOffset(data.block);
        const int appended = layout->additionalBlockHeight(data.block, true) - mainOffset;
        painter.drawLine(data.extraAreaWidth - 1,
                         int(blockBoundingRect.top()) + mainOffset,
                         data.extraAreaWidth - 1,
                         int(blockBoundingRect.bottom()) - appended - 1);
        painter.restore();
    }
}

bool TextEditorWidgetPrivate::hasDiffChangeSigns() const
{
    return !m_diffSignGlyphs.isEmpty();
}

int TextEditorWidgetPrivate::diffChangeSignWidth(const QFontMetrics &fm) const
{
    if (!m_displaySettings.m_markDiffChangeSigns || m_diffSignGlyphs.isEmpty())
        return 0;
    // room for the widest sign in use plus padding, with a wider gap towards
    // the text
    using namespace StyleHelper::SpacingTokens;
    int glyphWidth = 0;
    for (const QChar sign : m_diffSignGlyphs)
        glyphWidth = std::max(glyphWidth, fm.horizontalAdvance(sign));
    return PaddingHXs + glyphWidth + PaddingHM;
}

void TextEditorWidgetPrivate::paintDiffChangeSigns(QPainter &painter,
                                                   const ExtraAreaPaintEventData &data,
                                                   const QRectF &blockBoundingRect) const
{
    if (data.signWidth == 0)
        return;
    TextEditorLayout *layout = q->editorLayout();
    if (!layout)
        return;

    // inset by the left padding and left-align, so the wider padding towards
    // the text stays to the right of the glyph
    const qreal x = data.extraAreaWidth - data.signWidth + StyleHelper::SpacingTokens::PaddingHXs;
    const qreal width = data.signWidth - StyleHelper::SpacingTokens::PaddingHXs;
    const auto drawSign = [&](QChar sign, qreal top, qreal height) {
        const QColor defaultColor = data.currentLineNumberFormat.foreground().color();
        QColor color = defaultColor;
        if (sign == TextEditor::Constants::DIFF_ADDED_LINE_SIGN)
            color = m_document->fontSettings().toTextCharFormat(C_ADDED_LINE).foreground().color();
        else if (sign == TextEditor::Constants::DIFF_REMOVED_LINE_SIGN)
            color = m_document->fontSettings().toTextCharFormat(C_REMOVED_LINE).foreground().color();
        else if (sign == TextEditor::Constants::DIFF_WHITESPACE_CHANGE_SIGN)
            color = creatorColor(Theme::Token_Notification_Alert_Default);
        if (color.isValid())
            painter.setPen(color);
        painter.drawText(QRectF(x, top, width, height),
                         Qt::AlignLeft | Qt::AlignVCenter, QString(sign));
    };

    // Signs next to each removed line shown as a ghost row. Ghost and spacer
    // items sit above the main line (or below it for the last block), so walk
    // the block's layout items in paint order and mark the ghost rows only.
    if (m_diffHasRemovedRows) {
        qreal top = blockBoundingRect.top();
        const QList<Utils::LayoutItem *> items = layout->layoutItems(data.block);
        for (Utils::LayoutItem *item : items) {
            if (item->category() == inlineDiffGhostCategory()) {
                if (auto *textItem = dynamic_cast<Utils::TextLayoutItem *>(item)) {
                    if (QTextLayout *ghostLayout = textItem->layout()) {
                        for (int i = 0; i < ghostLayout->lineCount(); ++i) {
                            const QTextLine line = ghostLayout->lineAt(i);
                            drawSign(inlineDiffGhostSign(ghostLayout, line.textStart()),
                                     top + line.y(), line.height());
                        }
                    }
                }
            }
            top += item->height();
        }
    }

    // '+' (or '-' on the baseline side) next to the block's own changed line
    const QChar mainSign = m_diffChangeSigns.value(data.block.blockNumber());
    if (!mainSign.isNull()) {
        drawSign(mainSign,
                 blockBoundingRect.top() + layout->mainLayoutOffset(data.block),
                 data.lineSpacing);
    }
}

void TextEditorWidget::extraAreaPaintEvent(QPaintEvent *e)
{
    ExtraAreaPaintEventData data(this, d.get());
    QTC_ASSERT(data.documentLayout, return);

    QPainter painter(d->m_extraArea);

    painter.fillRect(e->rect(), data.palette.color(QPalette::Window));

    data.block = firstVisibleBlock();
    // skip a first block hidden in this widget's layout (a collapsed line), so
    // no line number is painted for it (matches the text paint loop)
    if (data.block.isValid() && !d->isBlockVisibleInEditor(data.block))
        data.block = d->nextVisibleBlock(data.block);
    QPointF offset = contentOffset();
    QRectF boundingRect = blockBoundingRect(data.block).translated(offset);

    while (data.block.isValid() && boundingRect.top() <= e->rect().bottom()) {
        if (boundingRect.bottom() >= e->rect().top()) {

            painter.setPen(data.palette.color(QPalette::Dark));

            d->paintLineNumbers(painter, data, boundingRect);
            d->paintLeadingTexts(painter, data, boundingRect);
            d->paintAnnotationGutter(painter, data, boundingRect);

            if (d->m_codeFoldingVisible || d->m_marksVisible) {
                painter.save();
                painter.setRenderHint(QPainter::Antialiasing, false);

                d->paintTextMarks(painter, data, boundingRect);
                d->paintCodeFolding(painter, data, boundingRect);

                painter.restore();
            }

            d->paintRevisionMarker(painter, data, boundingRect);
            d->paintDiffChangeSigns(painter, data, boundingRect);
        }

        offset.ry() += boundingRect.height();
        data.previousBlockNumber = data.block.blockNumber();
        data.block = d->nextVisibleBlock(data.block);
        boundingRect = blockBoundingRect(data.block).translated(offset);
    }
}

void TextEditorWidgetPrivate::drawFoldingMarker(QPainter *painter, const QPalette &pal,
                                       const QRect &rect,
                                       bool expanded,
                                       bool active,
                                       bool hovered) const
{
    QStyle *s = q->style();
    if (auto ms = qobject_cast<ManhattanStyle*>(s))
        s = ms->baseStyle();

    QStyleOptionViewItem opt;
    opt.rect = rect;
    opt.state = QStyle::State_Active | QStyle::State_Item | QStyle::State_Children;
    if (expanded)
        opt.state |= QStyle::State_Open;
    if (active)
        opt.state |= QStyle::State_MouseOver | QStyle::State_Enabled | QStyle::State_Selected;
    if (hovered)
        opt.palette.setBrush(QPalette::Window, pal.highlight());

    const char *className = s->metaObject()->className();

    // Do not use the windows folding marker since we cannot style them and the default hover color
    // is a blue which does not guarantee an high contrast on all themes.
    static QPointer<QStyle> fusionStyleOverwrite = nullptr;
    if (!qstrcmp(className, "QWindowsVistaStyle")) {
        if (fusionStyleOverwrite.isNull())
            fusionStyleOverwrite = QStyleFactory::create("fusion");
        if (!fusionStyleOverwrite.isNull()) {
            s = fusionStyleOverwrite.data();
            className = s->metaObject()->className();
        }
    }

    if (!qstrcmp(className, "OxygenStyle")) {
        const QStyle::PrimitiveElement direction = expanded ? QStyle::PE_IndicatorArrowDown
                                                            : QStyle::PE_IndicatorArrowRight;
        StyleHelper::drawArrow(direction, painter, &opt);
    } else {
         // QGtkStyle needs a small correction to draw the marker in the right place
        if (!qstrcmp(className, "QGtkStyle"))
           opt.rect.translate(-2, 0);
        else if (!qstrcmp(className, "QMacStyle"))
            opt.rect.translate(-2, 0);
        else if (!qstrcmp(className, "QFusionStyle"))
            opt.rect.translate(0, -1);

        s->drawPrimitive(QStyle::PE_IndicatorBranch, &opt, painter, q);
    }
}

void TextEditorWidgetPrivate::slotUpdateRequest(const QRect &r, int /*dy*/)
{
    if (r.width() > 4) { // wider than cursor width, not just cursor blinking
        m_extraArea->update(0, r.y(), m_extraArea->width(), r.height());
        if (!m_searchExpr.pattern().isEmpty()) {
            const int m = m_searchResultOverlay.dropShadowWidth();
            q->viewport()->update(r.adjusted(-m, -m, m, m));
        }
    }

    if (r.contains(q->viewport()->rect()))
        slotUpdateExtraAreaWidth();

    scheduleUpdateSpellCheckRange();
}

// The blocks this editor displays, and a screenful on either side of them so that the
// marks of a misspelled word are there before a page of text is scrolled into view.
// Both the screenful and what is reported are counted in the blocks the editor
// displays rather than in the numbers they carry: a folded section and the unchanged
// lines an inline diff collapses span numbers without taking up a row, and counting in
// numbers would hand the highlighter a whole document to check. The blocks left out in
// between are what a range per run of displayed ones keeps out of the checking.
void TextEditorWidgetPrivate::updateSpellCheckRange()
{
    spellCheckRangeUpdateScheduled = false;
    if (!m_document)
        return;
    SyntaxHighlighter *highlighter = m_document->syntaxHighlighter();
    if (!highlighter)
        return;

    const int firstNumber = q->firstVisibleBlockNumber();
    const int lastNumber = q->lastVisibleBlockNumber();
    if (firstNumber < 0 || lastNumber < firstNumber) {
        // An editor that has yet to lay out its viewport shows nothing, and says so:
        // a highlighter no viewer registered with checks a document end to end.
        highlighter->setVisibleBlocks(q, {});
        return;
    }

    QTextBlock first = q->document()->findBlockByNumber(firstNumber);
    QTextBlock last = q->document()->findBlockByNumber(lastNumber);

    // The screenful is what the viewport holds in blocks, which is not the rows it
    // has: a block that wraps takes up a row per line it needs.
    int margin = 0;
    for (QTextBlock block = first; block.isValid() && block.blockNumber() <= lastNumber;
         block = nextVisibleBlock(block)) {
        ++margin;
    }

    for (int i = 0; i < margin; ++i) {
        const QTextBlock previous = previousVisibleBlock(first);
        if (!previous.isValid())
            break;
        first = previous;
    }
    for (int i = 0; i < margin; ++i) {
        const QTextBlock next = nextVisibleBlock(last);
        if (!next.isValid())
            break;
        last = next;
    }

    QList<std::pair<int, int>> ranges;
    for (QTextBlock block = first; block.isValid() && block.blockNumber() <= last.blockNumber();
         block = nextVisibleBlock(block)) {
        const int number = block.blockNumber();
        if (!ranges.isEmpty() && ranges.last().second == number - 1)
            ranges.last().second = number;
        else
            ranges.append({number, number});
    }
    highlighter->setVisibleBlocks(q, ranges);
}

// Scrolling asks for this far more often than the blocks in view change, and what
// comes of a change is a call into the spell checking service of the platform.
void TextEditorWidgetPrivate::scheduleUpdateSpellCheckRange()
{
    if (spellCheckRangeUpdateScheduled)
        return;
    spellCheckRangeUpdateScheduled = true;
    QMetaObject::invokeMethod(this,
                              &TextEditorWidgetPrivate::updateSpellCheckRange,
                              Qt::QueuedConnection);
}

void TextEditorWidgetPrivate::saveCurrentCursorPositionForNavigation()
{
    m_lastCursorChangeWasInteresting = true;
    emit q->saveCurrentStateForNavigationHistory();
}

void TextEditorWidgetPrivate::updateCurrentLineHighlight()
{
    QList<QTextEdit::ExtraSelection> extraSelections;

    if (m_highlightCurrentLine) {
        for (const QTextCursor &c : m_cursors) {
            QTextEdit::ExtraSelection sel;
            sel.format.setBackground(
                        m_document->fontSettings().toTextCharFormat(C_CURRENT_LINE).background());
            sel.format.setProperty(QTextFormat::FullWidthSelection, true);
            sel.cursor = c;
            sel.cursor.clearSelection();
            extraSelections.append(sel);
        }
    }
    updateCurrentLineInScrollbar();

    q->setExtraSelections(TextEditorWidget::CurrentLineSelection, extraSelections);

    // the extra area shows information for the entire current block, not just the currentline.
    // This is why we must force a bigger update region.
    const QPointF offset = q->contentOffset();
    auto updateBlock = [&](const QTextBlock &block) {
        if (block.isValid() && block.isVisible()) {
            QRect updateRect = q->blockBoundingGeometry(block).translated(offset).toAlignedRect();
            m_extraArea->update(updateRect);
            updateRect.setLeft(0);
            updateRect.setRight(q->viewport()->width());
            q->viewport()->update(updateRect);
        }
    };

    QSet<int> cursorBlockNumbers;
    for (const QTextCursor &c : m_cursors)
        cursorBlockNumbers.insert(c.blockNumber());

    const QSet<int> updateBlockNumbers = (cursorBlockNumbers - m_cursorBlockNumbers)
                                         + (m_cursorBlockNumbers - cursorBlockNumbers);

    for (const int blockNumber : updateBlockNumbers)
        updateBlock(m_document->document()->findBlockByNumber(blockNumber));

    m_cursorBlockNumbers = cursorBlockNumbers;
}

void TextEditorWidget::slotCursorPositionChanged()
{
#if 0
    qDebug() << "block" << textCursor().blockNumber()+1
            << "brace depth:" << BaseTextDocumentLayout::braceDepth(textCursor().block())
            << "indent:" << BaseTextDocumentLayout::userData(textCursor().block())->foldingIndent();
#endif
    if (!d->m_contentsChanged && d->m_lastCursorChangeWasInteresting) {
        emit addSavedStateToNavigationHistory();
        d->m_lastCursorChangeWasInteresting = false;
    } else if (d->m_contentsChanged) {
        d->saveCurrentCursorPositionForNavigation();
        if (EditorManager::currentEditor() && EditorManager::currentEditor()->widget() == this)
            EditorManager::setLastEditLocation(EditorManager::currentEditor());
    }
    MultiTextCursor cursor = multiTextCursor();
    cursor.replaceMainCursor(textCursor());
    setMultiTextCursor(cursor);
    d->updateCursorSelections();
    d->updateHighlights();
    d->updateSuggestion();

    // A cursor that only moves into a word, as a right click on it does, writes nothing.
    // Neither does one that an edit elsewhere moves along.
    if (SyntaxHighlighter *highlighter = textDocument()->syntaxHighlighter()) {
        if (!d->m_contentsChanged)
            highlighter->setSpellCheckSuppressionCursorPosition(-1);
        else if (d->m_contentsChangedAtCursor)
            highlighter->setSpellCheckSuppressionCursorPosition(textCursor().position());
    }
}

void TextEditorWidgetPrivate::updateHighlights()
{
    if (m_parenthesesMatchingEnabled && q->hasFocus()) {
        // Delay update when no matching is displayed yet, to avoid flicker
        if (q->extraSelections(TextEditorWidget::ParenthesesMatchingSelection).isEmpty()
            && m_bracketsAnimator == nullptr) {
            m_parenthesesMatchingTimer.start();
        } else {
            // when we uncheck "highlight matching parentheses"
            // we need clear current selection before viewport update
            // otherwise we get sticky highlighted parentheses
            if (!m_displaySettings.m_highlightMatchingParentheses)
                q->setExtraSelections(TextEditorWidget::ParenthesesMatchingSelection, QList<QTextEdit::ExtraSelection>());

            // use 0-timer, not direct call, to give the syntax highlighter a chance
            // to update the parentheses information
            m_parenthesesMatchingTimer.start(0);
        }
    }

    if (globalCompletionSettings().highlightAutoComplete() && !m_autoCompleteHighlightPos.isNull()) {
        QMetaObject::invokeMethod(this, [this] {
            const QTextCursor &cursor = q->textCursor();
            auto popAutoCompletion = [&]() {
                return !m_autoCompleteHighlightPos.isNull()
                        && m_autoCompleteHighlightPos != cursor;
            };
            if ((!m_keepAutoCompletionHighlight && !q->hasFocus()) || popAutoCompletion()) {
                while (popAutoCompletion())
                    m_autoCompleteHighlightPos = QTextCursor();
                updateAutoCompleteHighlight();
            }
        }, Qt::QueuedConnection);
    }

    updateCurrentLineHighlight();

    if (m_displaySettings.m_highlightBlocks) {
        QTextCursor cursor = q->textCursor();
        extraAreaHighlightFoldedBlockNumber = cursor.blockNumber();
        m_highlightBlocksTimer.start(100);
    }
}

void TextEditorWidgetPrivate::updateCurrentLineInScrollbar()
{
    if (m_highlightCurrentLine && m_highlightScrollBarController) {
        m_highlightScrollBarController->removeHighlights(Constants::SCROLL_BAR_CURRENT_LINE);
        for (const QTextCursor &tc : m_cursors) {
            if (QTextLayout *layout = q->editorLayout()->blockLayout(tc.block())) {
                const int line = q->editorLayout()->firstLineNumberOf(tc.block()) +
                        layout->lineForTextPosition(tc.positionInBlock()).lineNumber();
                const int pos = q->editorLayout()->offsetForLine(line);
                const int lineSpacing = q->editorLayout()->lineSpacing();
                m_highlightScrollBarController->addHighlight(
                    {Constants::SCROLL_BAR_CURRENT_LINE,
                     pos,
                     lineSpacing,
                     Theme::TextEditor_CurrentLine_ScrollBarColor,
                     Highlight::HighestPriority});
            }
        }
    }
}

void TextEditorWidgetPrivate::slotUpdateBlockNotify(const QTextBlock &block)
{
    static bool blockRecursion = false;
    if (blockRecursion)
        return;
    blockRecursion = true;
    if (m_overlay.isVisible()) {
        /* an overlay might draw outside the block bounderies, force
           complete viewport update */
        q->viewport()->update();
    } else {
        if (block.previous().isValid() && block.userState() != block.previous().userState()) {
        /* The syntax highlighting state changes. This opens up for
           the possibility that the paragraph has braces that support
           code folding. In this case, do the save thing and also
           update the previous block, which might contain a fold
           box which now is invalid.*/
            emit q->requestBlockUpdate(block.previous());
        }

        for (const QTextCursor &scope : m_findScope) {
            QSet<int> updatedBlocks;
            const bool blockContainsFindScope = block.position() < scope.selectionEnd()
                                                && block.position() + block.length()
                                                       >= scope.selectionStart();
            if (blockContainsFindScope) {
                QTextBlock b = block.document()->findBlock(scope.selectionStart());
                do {
                    if (Utils::insert(updatedBlocks, b.blockNumber()))
                        emit q->requestBlockUpdate(b);
                    b = b.next();
                } while (b.isValid() && b.position() < scope.selectionEnd());
            }
        }
    }
    blockRecursion = false;
}

void TextEditorWidget::timerEvent(QTimerEvent *e)
{
    if (e->timerId() == d->autoScrollTimer.timerId()) {
        const QPoint globalPos = QCursor::pos();
        const QPoint pos = d->m_extraArea->mapFromGlobal(globalPos);
        QRect visible = d->m_extraArea->rect();
        verticalScrollBar()->triggerAction( pos.y() < visible.center().y() ?
                                            QAbstractSlider::SliderSingleStepSub
                                            : QAbstractSlider::SliderSingleStepAdd);
        QMouseEvent ev(QEvent::MouseMove, pos, globalPos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        extraAreaMouseEvent(&ev);
        int delta = qMax(pos.y() - visible.top(), visible.bottom() - pos.y()) - visible.height();
        if (delta < 7)
            delta = 7;
        int timeout = 4900 / (delta * delta);
        d->autoScrollTimer.start(timeout, this);

    } else if (e->timerId() == d->foldedBlockTimer.timerId()) {
        d->visibleFoldedBlockNumber = d->suggestedVisibleFoldedBlockNumber;
        d->suggestedVisibleFoldedBlockNumber = -1;
        d->foldedBlockTimer.stop();
        viewport()->update();
    } else if (e->timerId() == d->m_cursorFlashTimer.timerId()) {
        d->m_cursorVisible = !d->m_cursorVisible;
        viewport()->update(d->cursorUpdateRect(d->m_cursors));
    } else if (e->timerId() == d->m_middleClickScrollTimer.timerId()) {
        d->doMiddleClickScroll();
    }
    PlainTextEdit::timerEvent(e);
}


void TextEditorWidgetPrivate::clearVisibleFoldedBlock()
{
    if (suggestedVisibleFoldedBlockNumber) {
        suggestedVisibleFoldedBlockNumber = -1;
        foldedBlockTimer.stop();
    }
    if (visibleFoldedBlockNumber >= 0) {
        visibleFoldedBlockNumber = -1;
        q->viewport()->update();
    }
}

void TextEditorWidgetPrivate::startMiddleClickScroll(const QPoint &viewportPos)
{
    m_middleClickScrolling = true;
    m_middleClickScrollAnchor = viewportPos;
    m_middleClickScrollPos = viewportPos;
    q->viewport()->setCursor(Qt::SizeAllCursor);
    m_middleClickScrollTimer.start(30, q);
}

void TextEditorWidgetPrivate::stopMiddleClickScroll()
{
    if (!m_middleClickScrolling)
        return;
    m_middleClickScrolling = false;
    m_middleClickScrollTimer.stop();
    q->viewport()->setCursor(Qt::IBeamCursor);
}

void TextEditorWidgetPrivate::doMiddleClickScroll()
{
    // The further the mouse is from the anchor, the faster we scroll; a small dead zone
    // around the anchor keeps the view still. Scrolling by single steps keeps this agnostic
    // to whether the scroll bar counts lines or pixels.
    const auto scrollAxis = [](QScrollBar *bar, int distance) {
        constexpr int deadZone = 8;
        if (qAbs(distance) <= deadZone)
            return;
        const int over = qAbs(distance) - deadZone;
        const int steps = over <= 32 ? 1 : over <= 96 ? 2 : 4;
        const auto action = distance < 0 ? QAbstractSlider::SliderSingleStepSub
                                         : QAbstractSlider::SliderSingleStepAdd;
        for (int i = 0; i < steps; ++i)
            bar->triggerAction(action);
    };
    const QPoint offset = m_middleClickScrollPos - m_middleClickScrollAnchor;
    scrollAxis(q->verticalScrollBar(), offset.y());
    scrollAxis(q->horizontalScrollBar(), offset.x());
}

void TextEditorWidget::mouseMoveEvent(QMouseEvent *e)
{
    if (d->m_middleClickScrolling) {
        d->m_middleClickScrollPos = e->pos();
        e->accept();
        return;
    }

    d->requestUpdateLink(e);

    bool onLink = false;
    if (d->m_linkPressed && d->m_currentLink.hasValidTarget()) {
        const int eventCursorPosition = cursorForPosition(e->pos()).position();
        if (eventCursorPosition < d->m_currentLink.linkTextStart
            || eventCursorPosition > d->m_currentLink.linkTextEnd) {
            d->m_linkPressed = false;
        } else {
            onLink = true;
        }
    }

    static std::optional<MultiTextCursor> startMouseMoveCursor;
    if (e->buttons() == Qt::LeftButton && e->modifiers() & Qt::AltModifier) {
        if (!startMouseMoveCursor.has_value()) {
            startMouseMoveCursor = multiTextCursor();
            QTextCursor c = startMouseMoveCursor->takeMainCursor();
            if (!startMouseMoveCursor->hasMultipleCursors()
                && !startMouseMoveCursor->hasSelection()) {
                startMouseMoveCursor.emplace(MultiTextCursor());
            }
            c.setPosition(c.anchor());
            startMouseMoveCursor->addCursor(c);
        }
        MultiTextCursor cursor = *startMouseMoveCursor;
        const QTextCursor anchorCursor = cursor.takeMainCursor();
        const QTextCursor eventCursor = cursorForPosition(e->pos());

        int eventColumn = d->visualColumnAt(eventCursor.block().text(),
                                            eventCursor.positionInBlock());
        if (eventCursor.positionInBlock() == eventCursor.block().length() - 1) {
            eventColumn += int((e->pos().x() - cursorRect(eventCursor).center().x())
                               / d->charWidth());
        }

        int anchorColumn = d->visualColumnAt(anchorCursor.block().text(),
                                             anchorCursor.positionInBlock());
        const TextEditorWidgetPrivate::BlockSelection blockSelection = {eventCursor.blockNumber(),
                                                                        eventColumn,
                                                                        anchorCursor.blockNumber(),
                                                                        anchorColumn};

        cursor.addCursors(d->generateCursorsForBlockSelection(blockSelection));
        if (!cursor.isNull())
            setMultiTextCursor(cursor);
    } else {
        if (startMouseMoveCursor.has_value())
            startMouseMoveCursor.reset();
        if (e->buttons() == Qt::NoButton) {
            if (d->m_displaySettings.m_displayScopeEnds
                && d->m_displaySettings.m_scopeEndDisplay == ScopeEndDisplay::OnHover)
                d->updateHoveredBlock(cursorForPosition(e->pos()).blockNumber());
            const QTextBlock collapsedBlock = d->foldedBlockAt(e->pos());
            const int blockNumber = collapsedBlock.next().blockNumber();
            if (blockNumber < 0) {
                d->clearVisibleFoldedBlock();
            } else if (blockNumber != d->visibleFoldedBlockNumber) {
                d->suggestedVisibleFoldedBlockNumber = blockNumber;
                d->foldedBlockTimer.start(40, this);
            }

            const RefactorMarker refactorMarker = d->m_refactorOverlay.markerAt(e->pos());

            // Update the mouse cursor
            if ((collapsedBlock.isValid() || refactorMarker.isValid())
                && !d->m_mouseOnFoldedMarker) {
                d->m_mouseOnFoldedMarker = true;
                viewport()->setCursor(Qt::PointingHandCursor);
            } else if (!collapsedBlock.isValid() && !refactorMarker.isValid()
                       && d->m_mouseOnFoldedMarker) {
                d->m_mouseOnFoldedMarker = false;
                viewport()->setCursor(Qt::IBeamCursor);
            }
        } else if (!onLink || e->buttons() != Qt::LeftButton
                   || e->modifiers() != Qt::ControlModifier) {
            PlainTextEdit::mouseMoveEvent(e);
        }
    }

    if (viewport()->cursor().shape() == Qt::BlankCursor)
        viewport()->setCursor(Qt::IBeamCursor);
}

static bool handleForwardBackwardMouseButtons(QMouseEvent *e)
{
    if (e->button() == Qt::XButton1) {
        EditorManager::goBackInNavigationHistory();
        return true;
    }
    if (e->button() == Qt::XButton2) {
        EditorManager::goForwardInNavigationHistory();
        return true;
    }

    return false;
}

void TextEditorWidget::mousePressEvent(QMouseEvent *e)
{
    ICore::restartTrimmer();

    if (d->m_middleClickScrolling && e->button() != Qt::MiddleButton) {
        // any other button cancels auto-scroll instead of acting on its own, matching
        // Windows' own middle-click auto-scroll
        d->stopMiddleClickScroll();
        e->accept();
        return;
    }

    if (e->button() == Qt::LeftButton) {
        MultiTextCursor multiCursor = multiTextCursor();
        const QTextCursor &cursor = cursorForPosition(e->pos());
        if (e->modifiers() & Qt::AltModifier && !(e->modifiers() & Qt::ControlModifier)) {
            if (e->modifiers() & Qt::ShiftModifier) {
                const QTextCursor anchor = multiCursor.takeMainCursor();

                int eventColumn
                    = d->visualColumnAt(cursor.block().text(), cursor.positionInBlock());
                if (cursor.positionInBlock() == cursor.block().length() - 1) {
                    eventColumn += int(
                        (e->pos().x() - cursorRect(cursor).center().x()) / d->charWidth());
                }

                const int anchorColumn
                    = d->visualColumnAt(anchor.block().text(), anchor.positionInBlock());
                const TextEditorWidgetPrivate::BlockSelection blockSelection
                    = {cursor.blockNumber(), eventColumn, anchor.blockNumber(), anchorColumn};

                multiCursor.addCursors(d->generateCursorsForBlockSelection(blockSelection));
                setMultiTextCursor(multiCursor);
            } else {
                if (multiCursor.containsCursor(cursor))
                    multiCursor.removeCursor(cursor);
                else
                    multiCursor.addCursor(cursor);
            }
            if (multiCursor.cursorCount() > 0) // prevents removing the only cursor
                setMultiTextCursor(multiCursor);
            return;
        } else {
            if (multiCursor.hasMultipleCursors())
                setMultiTextCursor(MultiTextCursor({cursor}));

            QTextBlock foldedBlock = d->foldedBlockAt(e->pos());
            if (foldedBlock.isValid()) {
                d->toggleBlockVisible(foldedBlock);
                viewport()->setCursor(Qt::IBeamCursor);
            }

            RefactorMarker refactorMarker = d->m_refactorOverlay.markerAt(e->pos());
            if (refactorMarker.isValid()) {
                if (refactorMarker.callback) {
                    refactorMarker.callback(this);
                    return;
                }
            } else {
                d->m_linkPressed = d->isMouseNavigationEvent(e);
            }
        }
    } else if (e->button() == Qt::RightButton) {
        int eventCursorPosition = cursorForPosition(e->pos()).position();
        if (eventCursorPosition < textCursor().selectionStart()
                || eventCursorPosition > textCursor().selectionEnd()) {
            setTextCursor(cursorForPosition(e->pos()));
        }
    } else if (e->button() == Qt::MiddleButton
               && !QGuiApplication::clipboard()->supportsSelection()) {
        // Where the middle button is not the X11 selection paste, a click toggles
        // auto-scroll on and off (as on Windows): the first press arms it, anchored
        // at the press position; a second press disarms it again. Holding the
        // button down or releasing it does not matter either way.
        if (d->m_middleClickScrolling)
            d->stopMiddleClickScroll();
        else
            d->startMiddleClickScroll(e->pos());
        e->accept();
        return;
    }

    if (HostOsInfo::isLinuxHost() && handleForwardBackwardMouseButtons(e))
        return;

    PlainTextEdit::mousePressEvent(e);
}

void TextEditorWidget::mouseReleaseEvent(QMouseEvent *e)
{
    const Qt::MouseButton button = e->button();
    if (button == Qt::MiddleButton && d->m_middleClickScrolling) {
        // arming/disarming happens on press (see mousePressEvent), not on release
        e->accept();
        return;
    }
    if (d->m_linkPressed && d->isMouseNavigationEvent(e) && button == Qt::LeftButton) {
        bool inNextSplit = ((e->modifiers() & Qt::AltModifier) && !alwaysOpenLinksInNextSplit())
                || (alwaysOpenLinksInNextSplit() && !(e->modifiers() & Qt::AltModifier));

        findLinkAt(textCursor(),
                   [inNextSplit, self = QPointer<TextEditorWidget>(this)](const Link &symbolLink) {
            if (self && self->openLink(symbolLink, inNextSplit))
                self->d->clearLink();
        }, true, inNextSplit);
    } else if (button == Qt::MiddleButton && !isReadOnly()
               && QGuiApplication::clipboard()->supportsSelection()) {
        if (!(e->modifiers() & Qt::AltModifier))
            doSetTextCursor(cursorForPosition(e->pos()));
        if (const QMimeData *md = QGuiApplication::clipboard()->mimeData(QClipboard::Selection))
            insertFromMimeData(md);
        e->accept();
        return;
    }

    if (!HostOsInfo::isLinuxHost() && handleForwardBackwardMouseButtons(e))
        return;

    // If the refactor marker was pressed then don't propagate release event to editor
    RefactorMarker refactorMarker = d->m_refactorOverlay.markerAt(e->pos());
    if (refactorMarker.isValid()) {
        if (refactorMarker.callback) {
            e->accept();
            return;
        }
    }

    PlainTextEdit::mouseReleaseEvent(e);

    d->setClipboardSelection();
    const QTextCursor plainTextEditCursor = textCursor();
    const QTextCursor multiMainCursor = multiTextCursor().mainCursor();
    if (multiMainCursor.position() != plainTextEditCursor.position()
        || multiMainCursor.anchor() != plainTextEditCursor.anchor()) {
        doSetTextCursor(plainTextEditCursor, true);
    }
}

void TextEditorWidget::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton) {
        QTextCursor cursor = textCursor();
        const int position = cursor.position();
        if (TextBlockUserData::findPreviousOpenParenthesis(&cursor, false, true)) {
            if (position - cursor.position() == 1) {
                if (behaviorSettings().m_doubleClickSelectsInParentheses) {
                    // Interested only in parentheses, so using the base method.
                    if (TextEditorWidget::selectBlockUp()) {
                        QTextCursor selCursor = textCursor();
                        if (selCursor.hasSelection()) {
                            // The TextEditorWidget::selectBlockUp() selects with parentheses, deselect them.
                            const int start = selCursor.selectionStart();
                            const int end = selCursor.selectionEnd();
                            selCursor.setPosition(end - 1);
                            selCursor.setPosition(start + 1, QTextCursor::KeepAnchor);
                            setTextCursor(selCursor);
                        }
                        return;
                    }
                } else if (selectBlockUp()) {
                    return;
                }
            }
        }
    }

    QTextCursor eventCursor = cursorForPosition(QPoint(e->pos().x(), e->pos().y()));
    const int eventDocumentPosition = eventCursor.position();

    PlainTextEdit::mouseDoubleClickEvent(e);

    // PlainTextEdit::mouseDoubleClickEvent just selects the word under the text cursor. If the
    // event is triggered on a position that is inbetween two whitespaces this event selects the
    // previous word or nothing if the whitespaces are at the block start. Replace this behavior
    // with selecting the whitespaces starting from the previous word end to the next word.
    const QChar character = characterAt(eventDocumentPosition);
    const QChar prevCharacter = characterAt(eventDocumentPosition - 1);

    if (character.isSpace() && prevCharacter.isSpace()) {
        if (prevCharacter != QChar::ParagraphSeparator) {
            eventCursor.movePosition(QTextCursor::PreviousWord);
            eventCursor.movePosition(QTextCursor::EndOfWord);
        } else if (character == QChar::ParagraphSeparator) {
            return; // no special handling for empty lines
        }
        eventCursor.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
        MultiTextCursor cursor = multiTextCursor();
        cursor.replaceMainCursor(eventCursor);
        setMultiTextCursor(cursor);
    }
}

void TextEditorWidgetPrivate::setClipboardSelection()
{
    QClipboard *clipboard = QGuiApplication::clipboard();
    if (m_cursors.hasSelection() && clipboard->supportsSelection())
        clipboard->setMimeData(q->createMimeDataFromSelection(), QClipboard::Selection);
}

void TextEditorWidget::leaveEvent(QEvent *e)
{
    // Clear link emulation when the mouse leaves the editor
    d->clearLink();
    d->updateHoveredBlock(-1);
    PlainTextEdit::leaveEvent(e);
}

void TextEditorWidget::keyReleaseEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Control) {
        d->clearLink();
    } else if (e->key() == Qt::Key_Shift && d->m_behaviorSettings.m_constrainHoverTooltips
               && ToolTip::isVisible()) {
        ToolTip::hide();
    } else if (e->key() == Qt::Key_Alt && d->m_maybeFakeTooltipEvent) {
        d->m_maybeFakeTooltipEvent = false;
        d->processTooltipRequest(textCursor());
    }

    PlainTextEdit::keyReleaseEvent(e);
}

void TextEditorWidget::dragEnterEvent(QDragEnterEvent *e)
{
    // If the drag event contains URLs, we don't want to insert them as text
    if (e->mimeData()->hasUrls()) {
        e->ignore();
        return;
    }

    PlainTextEdit::dragEnterEvent(e);
}

static void appendMenuActionsFromContext(QMenu *menu, Id menuContextId)
{
    ActionContainer *mcontext = ActionManager::actionContainer(menuContextId);
    QMenu *contextMenu = mcontext->menu();

    const QList<QAction *> actions = contextMenu->actions();
    for (QAction *action : actions)
        menu->addAction(action);
}

void TextEditorWidget::showDefaultContextMenu(QContextMenuEvent *e, Id menuContextId)
{
    QMenu menu;
    if (menuContextId.isValid())
        appendMenuActionsFromContext(&menu, menuContextId);
    appendStandardContextMenuActions(&menu);
    appendSpellingActions(&menu, e->pos());
    menu.exec(e->globalPos());
}

void TextEditorWidget::appendSpellingActions(QMenu *menu, const QPoint &pos)
{
    addSpellingActions(menu, textDocument()->syntaxHighlighter(), cursorForPosition(pos));
}

void TextEditorWidget::addHoverHandler(BaseHoverHandler *handler)
{
    if (!d->m_hoverHandlers.contains(handler))
        d->m_hoverHandlers.append(handler);
}

void TextEditorWidget::removeHoverHandler(BaseHoverHandler *handler)
{
    if (d->m_hoverHandlers.removeAll(handler) > 0)
        d->m_hoverHandlerRunner.handlerRemoved(handler);
}

void TextEditorWidget::insertSuggestion(std::unique_ptr<TextSuggestion> &&suggestion)
{
    d->insertSuggestion(std::move(suggestion));
}

void TextEditorWidget::clearSuggestion()
{
    d->clearCurrentSuggestion();
}

TextSuggestion *TextEditorWidget::currentSuggestion() const
{
    if (d->m_suggestionBlock.isValid())
        return TextBlockUserData::suggestion(d->m_suggestionBlock);
    return nullptr;
}

bool TextEditorWidget::suggestionVisible() const
{
    return currentSuggestion();
}

bool TextEditorWidget::suggestionsBlocked() const
{
    return d->m_suggestionBlocker.use_count() > 1;
}

TextEditorWidget::SuggestionBlocker TextEditorWidget::blockSuggestions()
{
    if (!suggestionsBlocked())
        clearSuggestion();
    return d->m_suggestionBlocker;
}

std::unique_ptr<EmbeddedWidgetInterface> TextEditorWidget::insertWidget(QWidget *widget, int pos)
{
    return d->insertWidget(widget, pos);
}

QTextCursor TextEditorWidget::autoCompleteHighlightPosition() const
{
    return d->m_autoCompleteHighlightPos;
}

#ifdef WITH_TESTS
void TextEditorWidget::processTooltipRequest(const QTextCursor &c)
{
    d->processTooltipRequest(c);
}

QString TextEditorWidget::textToPrint(bool selectionOnly) const
{
    return documentToPrint(selectionOnly)->toPlainText();
}

std::unique_ptr<QTextDocument> TextEditorWidget::documentToPrint(bool selectionOnly) const
{
    return std::unique_ptr<QTextDocument>(d->createPrintDocument(selectionOnly));
}
#endif

void TextEditorWidget::extraAreaLeaveEvent(QEvent *)
{
    d->updateAnnotationHover(-1);
    d->extraAreaPreviousMarkTooltipRequestedLine = -1;
    d->extraAreaToggleMarkBlockNumber = -1;
    ToolTip::hide();

    // fake missing mouse move event from Qt
    QMouseEvent me(QEvent::MouseMove, QPoint(-1, -1), QCursor::pos(), Qt::NoButton, {}, {});
    extraAreaMouseEvent(&me);
}

static bool xIsInsideFoldingRegion(int x, int extraAreaWidth, const QFontMetrics &fm)
{
    int boxWidth = 0;
    if (globalFontSettings().lineSpacing() == 100)
        boxWidth = foldBoxWidth(fm);
    else
        boxWidth = foldBoxWidth();

    return x > extraAreaWidth - boxWidth && x <= extraAreaWidth;
}

void TextEditorWidget::extraAreaContextMenuEvent(QContextMenuEvent *e)
{
    if (d->isInAnnotationGutter(e->pos().x()) && d->m_annotationGutter->populateContextMenu) {
        QMenu menu;
        d->m_annotationGutter->populateContextMenu(menu);
        menu.exec(e->globalPos());
        e->accept();
        return;
    }
    if (d->m_codeFoldingVisible
        && xIsInsideFoldingRegion(e->pos().x(), extraArea()->width(), fontMetrics())) {
        const QTextCursor cursor = cursorForPosition(QPoint(0, e->pos().y()));
        const QTextBlock block = cursor.block();
        auto menu = new QMenu(this);

        menu->addAction(Tr::tr("Fold"), this, [&] { fold(block); });
        menu->addAction(Tr::tr("Fold Recursively"), this, [&] { fold(block, true); });
        menu->addAction(Tr::tr("Fold All"), this, [this] { unfoldAll(/* unfold  = */ false); });
        menu->addAction(Tr::tr("Unfold"), this, [&] { unfold(block); });
        menu->addAction(Tr::tr("Unfold Recursively"), this, [&] { unfold(block, true); });
        menu->addAction(Tr::tr("Unfold All"), this, [this] { unfoldAll(/* unfold  = */ true); });
        menu->exec(e->globalPos());

        delete menu;
        e->accept();
        return;
    }

    if (d->m_marksVisible) {
        QTextCursor cursor = cursorForPosition(QPoint(0, e->pos().y()));
        auto contextMenu = new QMenu(this);
        bookmarkManager().requestContextMenu(textDocument()->filePath(),
                                             cursor.blockNumber() + 1,
                                             contextMenu);
        emit markContextMenuRequested(this, cursor.blockNumber() + 1, contextMenu);
        if (!contextMenu->isEmpty())
            contextMenu->exec(e->globalPos());
        delete contextMenu;
        e->accept();
    }
}

void TextEditorWidget::updateFoldingHighlight(const QPoint &pos)
{
    if (!d->m_codeFoldingVisible)
        return;

    // Update which folder marker is highlighted
    QTextCursor cursor;
    if (xIsInsideFoldingRegion(pos.x(), extraArea()->width(), fontMetrics()))
        cursor = cursorForPosition(QPoint(0, pos.y()));
    else if (d->m_displaySettings.m_highlightBlocks)
        cursor = textCursor();

    updateFoldingHighlight(cursor);
}

void TextEditorWidget::updateFoldingHighlight(const QTextCursor &cursor)
{
    const int highlightBlockNumber = d->extraAreaHighlightFoldedBlockNumber;
    const bool curserIsNull = !cursor.isNull();
    if (curserIsNull)
        d->extraAreaHighlightFoldedBlockNumber = cursor.blockNumber();
    else
        d->extraAreaHighlightFoldedBlockNumber = -1;

    if (curserIsNull || (highlightBlockNumber != d->extraAreaHighlightFoldedBlockNumber))
        d->m_highlightBlocksTimer.start(d->m_highlightBlocksInfo.isEmpty() ? 120 : 0);
}

void TextEditorWidget::extraAreaToolTipEvent(QHelpEvent *e)
{
    QTextCursor cursor = cursorForPosition(QPoint(0, e->pos().y()));

    if (d->isInAnnotationGutter(e->pos().x())) {
        if (QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier))
            return;
        const auto *item = d->annotationGutterItem(cursor.blockNumber());
        if (item && d->m_annotationGutter->populateToolTip) {
            auto layout = std::make_unique<QVBoxLayout>();
            if (d->m_annotationGutter->populateToolTip(cursor.blockNumber(), layout.get())) {
                layout->addWidget(createAnnotationSettingsLink(), 0, Qt::AlignRight);
                ToolTip::show(e->globalPos(), layout.release(), this);
                ToolTip::dismissOnKey(Qt::Key_Shift);
                return;
            }
        }
        if (item && !item->toolTip.isEmpty()) {
            ToolTip::show(e->globalPos(), item->toolTip, Qt::PlainText, this);
            ToolTip::dismissOnKey(Qt::Key_Shift);
        }
        return;
    }

    int markWidth = 0;
    extraAreaWidth(&markWidth);
    const bool inMarkArea = e->pos().x() <= markWidth && e->pos().x() >= 0;
    if (!inMarkArea)
        return;
    int line = cursor.blockNumber() + 1;
    if (d->extraAreaPreviousMarkTooltipRequestedLine != line) {
        if (auto data = static_cast<TextBlockUserData *>(cursor.block().userData())) {
            if (!data->marks().isEmpty())
                d->showTextMarksToolTip(mapToGlobal(e->pos()), data->marks());
        }
    }
    d->extraAreaPreviousMarkTooltipRequestedLine = line;
}

void TextEditorWidget::extraAreaMouseEvent(QMouseEvent *e)
{
    QTextCursor cursor = cursorForPosition(QPoint(0, e->pos().y()));

    const bool inAnnotationGutter = d->isInAnnotationGutter(e->pos().x()) && !d->m_markDragging;
    if (e->type() == QEvent::MouseMove) {
        const bool hovering = inAnnotationGutter && e->buttons() == Qt::NoButton
                              && d->m_extraArea->rect().contains(e->pos());
        d->updateAnnotationHover(hovering ? cursor.blockNumber() : -1);
    }
    if (inAnnotationGutter) {
        const auto *item = d->annotationGutterItem(cursor.blockNumber());
        const bool clickable = item && !item->id.isEmpty() && d->m_annotationGutter->activate;
        if (e->type() == QEvent::MouseMove && e->buttons() == Qt::NoButton) {
            d->m_extraArea->setCursor(clickable ? Qt::PointingHandCursor : Qt::ArrowCursor);
            return;
        }
        if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonDblClick) {
            if (clickable && e->type() == QEvent::MouseButtonPress && e->button() == Qt::LeftButton) {
                const auto activate = d->m_annotationGutter->activate;
                const QString id = item->id;
                activate(id);
            }
            return;
        }
    }

    int markWidth = 0;
    extraAreaWidth(&markWidth);
    const bool inMarkArea = e->pos().x() <= markWidth && e->pos().x() >= 0;

    if (d->m_codeFoldingVisible
            && e->type() == QEvent::MouseMove && e->buttons() == 0) { // mouse tracking
        updateFoldingHighlight(e->pos());
    }

    // Set whether the mouse cursor is a hand or normal arrow
    if (e->type() == QEvent::MouseMove) {
        if (inMarkArea) {
            // tool tips are shown in extraAreaToolTipEvent
            int line = cursor.blockNumber() + 1;
            if (d->extraAreaPreviousMarkTooltipRequestedLine != line) {
                if (auto data = static_cast<TextBlockUserData *>(cursor.block().userData())) {
                    if (data->marks().isEmpty())
                        ToolTip::hide();
                }
            }
        }

        if (!d->m_markDragging && e->buttons() & Qt::LeftButton && !d->m_markDragStart.isNull()) {
            int dist = (e->pos() - d->m_markDragStart).manhattanLength();
            if (dist > QApplication::startDragDistance()) {
                d->m_markDragging = true;
                const int height = fontMetrics().lineSpacing() - 1;
                d->m_markDragCursor = QCursor(d->m_dragMark->icon().pixmap({height, height}));
                d->m_dragMark->setVisible(false);
                QGuiApplication::setOverrideCursor(d->m_markDragCursor);
            }
        }

        if (d->m_markDragging) {
            QGuiApplication::changeOverrideCursor(inMarkArea ? d->m_markDragCursor
                                                             : QCursor(Qt::ForbiddenCursor));
        } else if (inMarkArea != (d->m_extraArea->cursor().shape() == Qt::PointingHandCursor)) {
            d->m_extraArea->setCursor(inMarkArea ? Qt::PointingHandCursor : Qt::ArrowCursor);
        }
    }

    if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonDblClick) {
        if (e->button() == Qt::LeftButton) {
            int boxWidth = 0;
            if (globalFontSettings().lineSpacing() == 100)
                boxWidth = foldBoxWidth(fontMetrics());
            else
                boxWidth = foldBoxWidth();
            if (d->m_codeFoldingVisible && e->pos().x() > extraArea()->width() - boxWidth) {
                if (!cursor.block().next().isVisible()) {
                    d->toggleBlockVisible(cursor.block());
                    d->moveCursorVisible(false);
                } else if (d->foldBox().contains(e->pos())) {
                    cursor.setPosition(
                            document()->findBlockByNumber(d->m_highlightBlocksInfo.open.last()).position()
                            );
                    QTextBlock c = cursor.block();
                    d->toggleBlockVisible(c);
                    d->moveCursorVisible(false);
                }
            } else if (d->m_lineNumbersVisible && !inMarkArea) {
                QTextCursor selection = cursor;
                selection.setVisualNavigation(true);
                d->extraAreaSelectionAnchorBlockNumber = selection.blockNumber();
                selection.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                selection.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor);
                setTextCursor(selection);
            } else {
                d->extraAreaToggleMarkBlockNumber = cursor.blockNumber();
                d->m_markDragging = false;
                QTextBlock block = cursor.document()->findBlockByNumber(d->extraAreaToggleMarkBlockNumber);
                if (auto data = static_cast<TextBlockUserData *>(block.userData())) {
                    TextMarks marks = data->marks();
                    for (int i = marks.size(); --i >= 0; ) {
                        TextMark *mark = marks.at(i);
                        if (mark->isDraggable()) {
                            d->m_markDragStart = e->pos();
                            d->m_dragMark = mark;
                            break;
                        }
                    }
                }
            }
        }
    } else if (d->extraAreaSelectionAnchorBlockNumber >= 0) {
        QTextCursor selection = cursor;
        selection.setVisualNavigation(true);
        if (e->type() == QEvent::MouseMove) {
            QTextBlock anchorBlock = document()->findBlockByNumber(d->extraAreaSelectionAnchorBlockNumber);
            selection.setPosition(anchorBlock.position());
            if (cursor.blockNumber() < d->extraAreaSelectionAnchorBlockNumber) {
                selection.movePosition(QTextCursor::EndOfBlock);
                selection.movePosition(QTextCursor::Right);
            }
            selection.setPosition(cursor.block().position(), QTextCursor::KeepAnchor);
            if (cursor.blockNumber() >= d->extraAreaSelectionAnchorBlockNumber) {
                selection.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                selection.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor);
            }

            if (e->pos().y() >= 0 && e->pos().y() <= d->m_extraArea->height())
                d->autoScrollTimer.stop();
            else if (!d->autoScrollTimer.isActive())
                d->autoScrollTimer.start(100, this);

        } else {
            d->autoScrollTimer.stop();
            d->extraAreaSelectionAnchorBlockNumber = -1;
            return;
        }
        setTextCursor(selection);
    } else if (d->extraAreaToggleMarkBlockNumber >= 0 && d->m_marksVisible && d->m_requestMarkEnabled) {
        if (e->type() == QEvent::MouseButtonRelease && e->button() == Qt::LeftButton) {
            int n = d->extraAreaToggleMarkBlockNumber;
            d->extraAreaToggleMarkBlockNumber = -1;
            const bool sameLine = cursor.blockNumber() == n;
            const bool wasDragging = d->m_markDragging;
            TextMark *dragMark = d->m_dragMark;
            d->m_dragMark = nullptr;
            d->m_markDragging = false;
            d->m_markDragStart = QPoint();
            if (dragMark)
                dragMark->setVisible(true);
            QGuiApplication::restoreOverrideCursor();
            if (wasDragging && dragMark) {
                dragMark->dragToLine(cursor.blockNumber() + 1);
                return;
            } else if (sameLine) {
                QTextBlock block = cursor.document()->findBlockByNumber(n);
                if (auto data = static_cast<TextBlockUserData *>(block.userData())) {
                    TextMarks marks = data->marks();
                    for (int i = marks.size(); --i >= 0; ) {
                        TextMark *mark = marks.at(i);
                        if (mark->isClickable()) {
                            mark->clicked();
                            return;
                        }
                    }
                }
            }
            int line = n + 1;
            if (QApplication::keyboardModifiers() & Qt::ShiftModifier) {
                if (!textDocument()->isTemporary())
                    bookmarkManager().toggleBookmark(textDocument()->filePath(), line);
            } else {
                emit markRequested(this, line, BreakpointRequest);
            }
        }
    }
}

void TextEditorWidget::ensureCursorVisible()
{
    ensureBlockIsUnfolded(textCursor().block());
    PlainTextEdit::ensureCursorVisible();
}

void TextEditorWidget::ensureBlockIsUnfolded(QTextBlock block)
{
    if (singleShotAfterHighlightingDone([this, block] { ensureBlockIsUnfolded(block); }))
        return;

    if (!block.isVisible()) {
        auto documentLayout = qobject_cast<TextDocumentLayout*>(document()->documentLayout());
        QTC_ASSERT(documentLayout, return);

        // Open all parent folds of current line.
        int indent = TextBlockUserData::foldingIndent(block);
        block = block.previous();
        while (block.isValid()) {
            const int indent2 = TextBlockUserData::foldingIndent(block);
            if (TextBlockUserData::canFold(block) && indent2 < indent) {
                TextBlockUserData::doFoldOrUnfold(block, /* unfold = */ true);
                if (block.isVisible())
                    break;
                indent = indent2;
            }
            block = block.previous();
        }

        documentLayout->requestUpdate();
        documentLayout->emitDocumentSizeChanged();
    }
}

void TextEditorWidgetPrivate::toggleBlockVisible(const QTextBlock &block)
{
    if (q->singleShotAfterHighlightingDone([this, block] { toggleBlockVisible(block); }))
        return;

    auto documentLayout = qobject_cast<TextDocumentLayout*>(q->document()->documentLayout());
    QTC_ASSERT(documentLayout, return);

    TextBlockUserData::doFoldOrUnfold(block, TextBlockUserData::isFolded(block));
    documentLayout->requestUpdate();
    documentLayout->emitDocumentSizeChanged();
}

void TextEditorWidget::setLanguageSettingsId(Id settingsId)
{
    d->m_tabSettingsId = settingsId;
    if (auto doc = textDocument())
        doc->setCodeStyle(codeStyleForLanguage(settingsId));
}

Id TextEditorWidget::languageSettingsId() const
{
    return d->m_tabSettingsId;
}

const DisplaySettingsData &TextEditorWidget::displaySettings() const
{
    return d->m_displaySettings;
}

const MarginSettingsData &TextEditorWidget::marginSettings() const
{
    return d->m_marginSettings;
}

const BehaviorSettingsData &TextEditorWidget::behaviorSettings() const
{
    return d->m_behaviorSettings;
}

void TextEditorWidgetPrivate::handleHomeKey(bool anchor, bool block)
{
    const QTextCursor::MoveMode mode = anchor ? QTextCursor::KeepAnchor
                                              : QTextCursor::MoveAnchor;

    MultiTextCursor cursor = q->multiTextCursor();
    for (QTextCursor &c : cursor) {
        const int initpos = c.position();
        int pos = c.block().position();

        if (!block) {
            // only go to the first non space if we are in the first line of the layout
            if (QTextLayout *layout = q->editorLayout()->blockLayout(c.block());
                layout->lineForTextPosition(initpos - pos).lineNumber() != 0) {
                q->editorLayout()->moveCursor(c, QTextCursor::StartOfLine, mode);
                continue;
            }
        }

        QChar character = q->document()->characterAt(pos);
        const QLatin1Char tab = QLatin1Char('\t');

        while (character == tab || character.category() == QChar::Separator_Space) {
            ++pos;
            if (pos == initpos)
                break;
            character = q->document()->characterAt(pos);
        }

        // Go to the start of the block when we're already at the start of the text
        if (pos == initpos)
            pos = c.block().position();

        c.setPosition(pos, mode);
    }
    q->setMultiTextCursor(cursor);
}

void TextEditorWidgetPrivate::handleBackspaceKey()
{
    QTC_ASSERT(!q->multiTextCursor().hasSelection(), return);
    MultiTextCursor cursor = m_cursors;
    cursor.beginEditBlock();

    const TabSettingsData tabSettings = m_document->tabSettings();
    const TypingSettingsData &typingSettings = m_document->typingSettings();

    auto behavior = typingSettings.m_smartBackspaceBehavior;
    if (cursor.hasMultipleCursors()) {
        if (behavior == TypingSettingsData::BackspaceFollowsPreviousIndents) {
            behavior = TypingSettingsData::BackspaceNeverIndents;
        } else if (behavior == TypingSettingsData::BackspaceUnindents) {
            for (QTextCursor &c : cursor) {
                if (c.positionInBlock() == 0
                    || c.positionInBlock() > TabSettingsData::firstNonSpace(c.block().text())) {
                    behavior = TypingSettingsData::BackspaceNeverIndents;
                    break;
                }
            }
        }
    }

    const bool removeAutoCompletedText = globalCompletionSettings().autoRemove();
    for (QTextCursor &c : cursor) {
        const int pos = c.position();
        if (!pos)
            continue;

        bool cursorWithinSnippet = false;
        if (m_snippetOverlay.isVisible()) {
            QTextCursor snippetCursor = c;
            snippetCursor.movePosition(QTextCursor::Left);
            cursorWithinSnippet = snippetCheckCursor(snippetCursor);
        }

        if (typingSettings.m_autoIndent && !m_autoCompleteHighlightPos.isNull()
            && m_autoCompleteHighlightPos == c && removeAutoCompletedText
            && m_autoCompleter->autoBackspace(c)) {
            continue;
        }

        bool handled = false;
        if (behavior == TypingSettingsData::BackspaceNeverIndents) {
            if (cursorWithinSnippet)
                c.beginEditBlock();
            c.deletePreviousChar();
            handled = true;
        } else if (behavior
                   == TypingSettingsData::BackspaceFollowsPreviousIndents) {
            QTextBlock currentBlock = c.block();
            int positionInBlock = pos - currentBlock.position();
            const QString blockText = currentBlock.text();
            if (c.atBlockStart() || TabSettingsData::firstNonSpace(blockText) < positionInBlock) {
                if (cursorWithinSnippet)
                    c.beginEditBlock();
                c.deletePreviousChar();
                handled = true;
            } else {
                if (cursorWithinSnippet)
                    m_snippetOverlay.accept();
                cursorWithinSnippet = false;
                int previousIndent = 0;
                const int indent = tabSettings.columnAt(blockText, positionInBlock);
                for (QTextBlock previousNonEmptyBlock = currentBlock.previous();
                     previousNonEmptyBlock.isValid();
                     previousNonEmptyBlock = previousNonEmptyBlock.previous()) {
                    QString previousNonEmptyBlockText = previousNonEmptyBlock.text();
                    if (previousNonEmptyBlockText.trimmed().isEmpty())
                        continue;
                    previousIndent = tabSettings.columnAt(previousNonEmptyBlockText,
                                                          TabSettingsData::firstNonSpace(
                                                              previousNonEmptyBlockText));
                    if (previousIndent < indent) {
                        c.beginEditBlock();
                        c.setPosition(currentBlock.position(), QTextCursor::KeepAnchor);
                        c.insertText(tabSettings.indentationString(previousNonEmptyBlockText));
                        c.endEditBlock();
                        handled = true;
                        break;
                    }
                }
            }
        } else if (behavior == TypingSettingsData::BackspaceUnindents) {
            if (c.positionInBlock() == 0
                || c.positionInBlock() > TabSettingsData::firstNonSpace(c.block().text())) {
                if (cursorWithinSnippet)
                    c.beginEditBlock();
                c.deletePreviousChar();
            } else {
                if (cursorWithinSnippet)
                    m_snippetOverlay.accept();
                cursorWithinSnippet = false;
                c = m_document->unindent(MultiTextCursor({c})).mainCursor();
            }
            handled = true;
        }

        if (!handled) {
            if (cursorWithinSnippet)
                c.beginEditBlock();
            c.deletePreviousChar();
        }

        if (cursorWithinSnippet) {
            c.endEditBlock();
            m_snippetOverlay.updateEquivalentSelections(c);
        }
    }
    cursor.endEditBlock();
    q->setMultiTextCursor(cursor);
}

void TextEditorWidget::wheelEvent(QWheelEvent *e)
{
    d->clearVisibleFoldedBlock();
    if (e->modifiers() & Qt::ControlModifier) {
        if (!scrollWheelZoomingEnabled()) {
            // When the setting is disabled globally,
            // we have to skip calling PlainTextEdit::wheelEvent()
            // that changes zoom in it.
            return;
        }

        const int deltaY = e->angleDelta().y();
        if (deltaY != 0)
            zoomF(deltaY / 120.f);
        return;
    }
    PlainTextEdit::wheelEvent(e);
}

static void showZoomIndicator(QWidget *editor, const int newZoom)
{
    Utils::FadingIndicator::showText(editor,
                                     Tr::tr("Zoom: %1%").arg(newZoom),
                                     Utils::FadingIndicator::SmallText);
}

void TextEditorWidget::increaseFontZoom()
{
    d->clearVisibleFoldedBlock();
    showZoomIndicator(this, globalFontSettings().increaseFontZoom());
}

void TextEditorWidget::decreaseFontZoom()
{
    d->clearVisibleFoldedBlock();
    showZoomIndicator(this, globalFontSettings().decreaseFontZoom());
}

void TextEditorWidget::zoomF(float delta)
{
    d->clearVisibleFoldedBlock();
    float step = 10.f * delta;
    // Ensure we always zoom a minimal step in-case the resolution is more than 16x
    if (step > 0 && step < 1)
        step = 1;
    else if (step < 0 && step > -1)
        step = -1;

    showZoomIndicator(this, globalFontSettings().increaseFontZoom(int(step)));
}

void TextEditorWidget::zoomReset()
{
    globalFontSettings().resetFontZoom();
    showZoomIndicator(this, 100);
}

void TextEditorWidget::findLinkAt(const QTextCursor &cursor,
                                  const Utils::LinkHandler &callback,
                                  bool resolveTarget,
                                  bool inNextSplit)
{
    if (!isSignalConnected(QMetaMethod::fromSignal(&TextEditorWidget::requestLinkAt))) {
        callback({});
        return;
    }
    emit requestLinkAt(cursor, callback, resolveTarget, inNextSplit);
}

void TextEditorWidget::findTypeAt(const QTextCursor &cursor,
                                  const Utils::LinkHandler &callback,
                                  bool resolveTarget,
                                  bool inNextSplit)
{
    emit requestTypeAt(cursor, callback, resolveTarget, inNextSplit);
}

bool TextEditorWidget::openLink(const Utils::Link &link, bool inNextSplit)
{
#ifdef WITH_TESTS
    struct Signaller {
        ~Signaller() { emit EditorManager::instance()->linkOpened(); }
    } s;
#endif

    QString url = link.targetFilePath.toUrlishString();
    if (url.startsWith(u"https://") || url.startsWith(u"http://")) {
        QDesktopServices::openUrl(url);
        return true;
    }

    if (!inNextSplit && textDocument()->filePath() == link.targetFilePath) {
        emit addCurrentStateToNavigationHistory();
        gotoLine(link.target.line, link.target.column, true, true);
        setFocus();
        return true;
    }
    if (!link.hasValidTarget())
        return false;
    EditorManager::OpenEditorFlags flags;
    if (inNextSplit)
        flags |= EditorManager::OpenInOtherSplit;

    return EditorManager::openEditorAt(link, Id(), flags);
}

bool TextEditorWidgetPrivate::isMouseNavigationEvent(QMouseEvent *e) const
{
    return q->mouseNavigationEnabled() && e->modifiers() & Qt::ControlModifier
           && !(e->modifiers() & Qt::ShiftModifier);
}

void TextEditorWidgetPrivate::requestUpdateLink(QMouseEvent *e)
{
    if (!isMouseNavigationEvent(e))
        return;
    // Link emulation behaviour for 'go to definition'
    const QTextCursor cursor = q->cursorForPosition(e->pos());

    // Avoid updating the link we already found
    if (cursor.position() >= m_currentLink.linkTextStart
        && cursor.position() <= m_currentLink.linkTextEnd)
        return;

    // Check that the mouse was actually on the text somewhere
    const int posX = e->position().x();
    bool onText = q->cursorRect(cursor).right() >= posX;
    if (!onText) {
        QTextCursor nextPos = cursor;
        nextPos.movePosition(QTextCursor::Right);
        onText = q->cursorRect(nextPos).right() >= posX;
    }

    if (onText) {
        m_pendingLinkUpdate = cursor;
        QMetaObject::invokeMethod(this, &TextEditorWidgetPrivate::updateLink, Qt::QueuedConnection);
        return;
    }

    clearLink();
}

void TextEditorWidgetPrivate::updateLink()
{
    if (m_pendingLinkUpdate.isNull())
        return;
    if (m_pendingLinkUpdate == m_lastLinkUpdate)
        return;

    m_lastLinkUpdate = m_pendingLinkUpdate;
    q->findLinkAt(m_pendingLinkUpdate,
                  [parent = QPointer<TextEditorWidget>(q), this](const Link &link) {
        if (!parent)
            return;

        if (link.hasValidLinkText())
            showLink(link);
        else
            clearLink();
    }, false);
}

void TextEditorWidgetPrivate::showLink(const Utils::Link &link)
{
    if (m_currentLink == link)
        return;

    QTextEdit::ExtraSelection sel;
    sel.cursor = q->textCursor();
    sel.cursor.setPosition(link.linkTextStart);
    sel.cursor.setPosition(link.linkTextEnd, QTextCursor::KeepAnchor);
    sel.format = m_document->fontSettings().toTextCharFormat(C_LINK);
    sel.format.setFontUnderline(true);
    q->setExtraSelections(TextEditorWidget::OtherSelection, QList<QTextEdit::ExtraSelection>() << sel);
    q->viewport()->setCursor(Qt::PointingHandCursor);
    m_currentLink = link;
}

void TextEditorWidgetPrivate::clearLink()
{
    m_pendingLinkUpdate = QTextCursor();
    m_lastLinkUpdate = QTextCursor();
    if (!m_currentLink.hasValidLinkText())
        return;

    q->setExtraSelections(TextEditorWidget::OtherSelection, QList<QTextEdit::ExtraSelection>());
    q->viewport()->setCursor(Qt::IBeamCursor);
    m_currentLink = Utils::Link();
}

void TextEditorWidgetPrivate::highlightSearchResultsSlot(const QString &txt, FindFlags findFlags)
{
    const QRegularExpression newExpression = BaseTextFindBase::regularExpression(txt, findFlags);
    if (m_searchExpr == newExpression)
        return;
    m_searchExpr = newExpression;
    m_multiLineMatchesRevision = -1;
    m_findText = txt;
    m_findFlags = findFlags;

    m_delayedUpdateTimer.start(50);

    if (m_highlightScrollBarController)
        m_scrollBarUpdateTimer.start(50);
}

void TextEditorWidgetPrivate::adjustScrollBarRanges()
{
    if (!m_highlightScrollBarController)
        return;
    const double lineSpacing = globalFontSettings().data().lineSpacing();
    if (lineSpacing == 0)
        return;

    m_highlightScrollBarController->setVisibleRange(q->viewport()->rect().height());
    m_highlightScrollBarController->setMargin(q->textDocument()->document()->documentMargin());
}

void TextEditorWidgetPrivate::highlightSearchResultsInScrollBar()
{
    if (!m_highlightScrollBarController)
        return;
    m_highlightScrollBarController->removeHighlights(Constants::SCROLL_BAR_SEARCH_RESULT);
    m_searchResults.clear();
    m_searchRunner.reset();
    const QString &txt = m_findText;
    if (txt.isEmpty())
        return;

    adjustScrollBarRanges();

    if (BaseTextFindBase::spansLines(m_searchExpr)) {
        for (const auto &[start, end] : multiLineMatches()) {
            if (m_find->inScope(start, end))
                m_searchResults << SearchResult{start, end - start};
        }
        addSearchResultsToScrollBar(m_searchResults);
        return;
    }

    const auto onSetup = [this, txt](Async<SearchResultItems> &task) {
        task.setConcurrentCallData(Utils::searchInContents, txt, m_findFlags,
                                   m_document->filePath(), m_document->plainText());
    };
    const auto onDone = [this](const Async<SearchResultItems> &task) {
        if (!task.isResultAvailable())
            return;

        const SearchResultItems result = task.result();
        for (const SearchResultItem &item : result) {
            int start = item.mainRange().begin.toPositionInDocument(m_document->document());
            if (start < 0)
                continue;
            int end = item.mainRange().end.toPositionInDocument(m_document->document());
            if (end < 0)
                continue;
            if (start > end)
                std::swap(start, end);
            if (m_find->inScope(start, end))
                m_searchResults << SearchResult{start, end - start};
        }
        addSearchResultsToScrollBar(m_searchResults);
    };
    m_searchRunner.start({AsyncTask<SearchResultItems>(onSetup, onDone)});
}

void TextEditorWidgetPrivate::scheduleUpdateHighlightScrollBar()
{
    if (m_scrollBarUpdateScheduled)
        return;

    m_scrollBarUpdateScheduled = true;
    QMetaObject::invokeMethod(this, &TextEditorWidgetPrivate::updateHighlightScrollBarNow,
                              Qt::QueuedConnection);
}

void TextEditorWidgetPrivate::slotFoldChanged(const int blockNumber, bool folded)
{
    if (folded)
        m_foldedBlockCache.insert(blockNumber);
    else
        m_foldedBlockCache.remove(blockNumber);
}

static Highlight::Priority textMarkPrioToScrollBarPrio(const TextMark::Priority &prio)
{
    switch (prio) {
    case TextMark::LowPriority:
        return Highlight::LowPriority;
    case TextMark::NormalPriority:
        return Highlight::NormalPriority;
    case TextMark::HighPriority:
        return Highlight::HighPriority;
    default:
        return Highlight::NormalPriority;
    }
}

void TextEditorWidgetPrivate::addSearchResultsToScrollBar(
    const Id &category,
    const QList<SearchResult> &results,
    Theme::Color color,
    Highlight::Priority prio)
{
    if (!m_highlightScrollBarController)
        return;
    for (const SearchResult &result : results) {
        const QTextBlock &block = q->document()->findBlock(result.start);
        if (block.isValid() && block.isVisible()) {
            const int lineSpacing = q->editorLayout()->lineSpacing();
            if (q->lineWrapMode() == PlainTextEdit::WidgetWidth) {
                auto blockLayout = q->editorLayout()->blockLayout(block);
                auto blockLine = q->editorLayout()->firstLineNumberOf(block);
                const int firstLine
                    = blockLayout->lineForTextPosition(result.start - block.position()).lineNumber();
                const int pos = q->editorLayout()->offsetForLine(
                    firstLine + blockLine);
                const int lastLine = blockLayout
                                         ->lineForTextPosition(
                                             result.start - block.position() + result.length)
                                         .lineNumber();
                const int length = q->editorLayout()->offsetForLine(
                                       lastLine + blockLine)
                                   - pos + lineSpacing;
                m_highlightScrollBarController->addHighlight({category, pos, length, color, prio});
            } else {
                const int firstLine = q->editorLayout()->firstLineNumberOf(block);
                const int pos = q->editorLayout()->offsetForLine(firstLine);
                m_highlightScrollBarController->addHighlight(
                    {category, pos, lineSpacing, color, prio});
            }
        }
    }
}

void TextEditorWidgetPrivate::addSearchResultsToScrollBar(const QList<SearchResult> &results)
{
    addSearchResultsToScrollBar(
        Constants::SCROLL_BAR_SEARCH_RESULT,
        results,
        Theme::TextEditor_SearchResult_ScrollBarColor,
        Highlight::HighPriority);
}

void TextEditorWidgetPrivate::addSelectionHighlightToScrollBar(const QList<SearchResult> &selections)
{
    addSearchResultsToScrollBar(
        Constants::SCROLL_BAR_SELECTION,
        selections,
        Theme::TextEditor_Selection_ScrollBarColor,
        Highlight::NormalPriority);
}

void TextEditorWidgetPrivate::updateHighlightScrollBarNow()
{
    m_scrollBarUpdateScheduled = false;
    if (!m_highlightScrollBarController)
        return;

    m_highlightScrollBarController->removeAllHighlights();

    updateCurrentLineInScrollbar();

    // update search results
    addSearchResultsToScrollBar(m_searchResults);

    addSearchResultsToScrollBar(decodingErrorScrollBarHighlight,
                                m_decodingErrorResults,
                                Theme::IconsErrorColor,
                                Highlight::HighPriority);

    // update search selection
    addSelectionHighlightToScrollBar(m_selectionResults);

    auto markToHighlight = [&](TextMark *mark, const QTextBlock &block) {
        const int line = q->editorLayout()->firstLineNumberOf(block);
        const int pos = q->editorLayout()->offsetForLine(line);
        const int lineSpacing = q->editorLayout()->lineSpacing();
        return Highlight(mark->category().id,
                         pos,
                         lineSpacing,
                         mark->color().value_or(Utils::Theme::TextColorNormal),
                         textMarkPrioToScrollBarPrio(mark->priority()));
    };

    // update text marks
    const TextMarks marks = m_document->marks();
    for (TextMark *mark : marks) {
        if (!mark->isVisible() || !mark->color().has_value())
            continue;
        const QTextBlock &block = q->document()->findBlockByNumber(mark->lineNumber() - 1);
        if (block.isValid() && block.isVisible())
            m_highlightScrollBarController->addHighlight(markToHighlight(mark, block));
    }

    // update the markers published by decorators, e.g. the inline diff
    TextEditorLayout *layout = q->editorLayout();
    for (auto it = m_scrollBarHighlights.cbegin(); it != m_scrollBarHighlights.cend(); ++it) {
        for (const TextEditorWidget::ScrollBarHighlight &highlight : it.value()) {
            const QTextBlock first = q->document()->findBlockByNumber(highlight.firstLine - 1);
            if (!first.isValid() || !first.isVisible())
                continue;
            const QTextBlock last = q->document()->findBlockByNumber(highlight.lastLine - 1);
            // the top of the first block, which is above the rows an inline
            // diff shows the removed lines on, down to the last one
            const int pos = layout->offsetForLine(layout->firstLineNumberOf(first));
            const QTextBlock bottom = last.isValid() && last.isVisible() ? last : first;
            const int end = layout->offsetForLine(layout->firstLineNumberOf(bottom))
                            + layout->lineSpacing();
            m_highlightScrollBarController->addHighlight(
                {it.key(),
                 pos,
                 qMax(end - pos, 1),
                 highlight.color,
                 highlight.priority == TextEditorWidget::ScrollBarHighlight::Priority::High
                     ? Highlight::HighPriority
                     : Highlight::NormalPriority});
        }
    }
}

void TextEditorWidget::setScrollBarHighlights(Utils::Id category,
                                              const QList<ScrollBarHighlight> &highlights)
{
    if (highlights.isEmpty()) {
        if (d->m_scrollBarHighlights.remove(category) == 0)
            return;
    } else {
        d->m_scrollBarHighlights.insert(category, highlights);
    }
    d->scheduleUpdateHighlightScrollBar();
}

MultiTextCursor TextEditorWidget::multiTextCursor() const
{
    return d->m_cursors;
}

void TextEditorWidget::setMultiTextCursor(const Utils::MultiTextCursor &cursor)
{
    if (cursor == d->m_cursors)
        return;

    const MultiTextCursor oldCursor = d->m_cursors;
    const_cast<MultiTextCursor &>(d->m_cursors) = cursor;
    doSetTextCursor(d->m_cursors.mainCursor(), /*keepMultiSelection*/ true);
    QRect updateRect = d->cursorUpdateRect(oldCursor);
    if (d->m_highlightCurrentLine)
        updateRect = QRect(0, updateRect.y(), viewport()->rect().width(), updateRect.height());
    updateRect |= d->cursorUpdateRect(d->m_cursors);
    viewport()->update(updateRect);
    emit cursorPositionChanged();
}

/*!
    Paints the cursor only at the position of the main cursor of
    multiTextCursor() if \a onlyMain is \c true. Selections of all
    cursors are still painted.
*/
void TextEditorWidget::setPaintOnlyMainCursor(bool onlyMain)
{
    if (d->m_paintOnlyMainCursor == onlyMain)
        return;
    d->m_paintOnlyMainCursor = onlyMain;
    viewport()->update(d->cursorUpdateRect(d->m_cursors));
}

QRegion TextEditorWidget::translatedLineRegion(int lineStart, int lineEnd) const
{
    QRegion region;
    for (int i = lineStart ; i <= lineEnd; i++) {
        QTextBlock block = document()->findBlockByNumber(i);
        QPoint topLeft = blockBoundingGeometry(block).translated(contentOffset()).topLeft().toPoint();

        if (block.isValid()) {
            QTextLayout *layout = editorLayout()->blockLayout(block);
            for (int i = 0; i < layout->lineCount();i++) {
                QTextLine line = layout->lineAt(i);
                region += line.naturalTextRect().translated(topLeft).toRect();
            }
        }
    }
    return region;
}

void TextEditorWidgetPrivate::setFindScope(const Utils::MultiTextCursor &scope)
{
    if (m_findScope != scope) {
        m_findScope = scope;
        q->viewport()->update();
        highlightSearchResultsInScrollBar();
    }
}

void TextEditorWidgetPrivate::_q_animateUpdate(const QTextCursor &cursor,
                                               QPointF lastPos, QRectF rect)
{
    q->viewport()->update(QRectF(q->cursorRect(cursor).topLeft() + rect.topLeft(), rect.size()).toAlignedRect());
    if (!lastPos.isNull())
        q->viewport()->update(QRectF(lastPos + rect.topLeft(), rect.size()).toAlignedRect());
}


TextEditorAnimator::TextEditorAnimator(QObject *parent)
    : QObject(parent), m_timeline(256)
{
    m_value = 0;
    m_timeline.setEasingCurve(QEasingCurve::SineCurve);
    connect(&m_timeline, &QTimeLine::valueChanged, this, &TextEditorAnimator::step);
    connect(&m_timeline, &QTimeLine::finished, this, &QObject::deleteLater);
    m_timeline.start();
}

void TextEditorAnimator::init(const QTextCursor &cursor, const QFont &f, const QPalette &pal)
{
    m_cursor = cursor;
    m_font = f;
    m_palette = pal;
    m_text = cursor.selectedText();
    QFontMetrics fm(m_font);
    m_size = QSizeF(fm.horizontalAdvance(m_text), fm.height());
}

void TextEditorAnimator::draw(QPainter *p, const QPointF &pos)
{
    m_lastDrawPos = pos;
    p->setPen(m_palette.text().color());
    QFont f = m_font;
    f.setPointSizeF(f.pointSizeF() * (1.0 + m_value/2));
    QFontMetrics fm(f);
    int width = fm.horizontalAdvance(m_text);
    QRectF r((m_size.width()-width)/2, (m_size.height() - fm.height())/2, width, fm.height());
    r.translate(pos);
    p->fillRect(r, m_palette.base());
    p->setFont(f);
    p->drawText(r, m_text);
}

bool TextEditorAnimator::isRunning() const
{
    return m_timeline.state() == QTimeLine::Running;
}

QRectF TextEditorAnimator::rect() const
{
    QFont f = m_font;
    f.setPointSizeF(f.pointSizeF() * (1.0 + m_value/2));
    QFontMetrics fm(f);
    int width = fm.horizontalAdvance(m_text);
    return QRectF((m_size.width()-width)/2, (m_size.height() - fm.height())/2, width, fm.height());
}

void TextEditorAnimator::step(qreal v)
{
    QRectF before = rect();
    m_value = v;
    QRectF after = rect();
    emit updateRequest(m_cursor, m_lastDrawPos, before.united(after));
}

void TextEditorAnimator::finish()
{
    m_timeline.stop();
    step(0);
    deleteLater();
}

void TextEditorWidgetPrivate::_q_matchParentheses()
{
    if (q->isReadOnly()
        || !(m_displaySettings.m_highlightMatchingParentheses
             || m_displaySettings.m_animateMatchingParentheses))
        return;

    QTextCursor backwardMatch = q->textCursor();
    QTextCursor forwardMatch = q->textCursor();
    if (q->overwriteMode())
        backwardMatch.movePosition(QTextCursor::Right);
    const TextBlockUserData::MatchType backwardMatchType = TextBlockUserData::matchCursorBackward(&backwardMatch);
    const TextBlockUserData::MatchType forwardMatchType = TextBlockUserData::matchCursorForward(&forwardMatch);

    QList<QTextEdit::ExtraSelection> extraSelections;

    if (backwardMatchType == TextBlockUserData::NoMatch && forwardMatchType == TextBlockUserData::NoMatch) {
        q->setExtraSelections(TextEditorWidget::ParenthesesMatchingSelection, extraSelections); // clear
        return;
    }

    const QTextCharFormat matchFormat = m_document->fontSettings().toTextCharFormat(C_PARENTHESES);
    const QTextCharFormat mismatchFormat = m_document->fontSettings().toTextCharFormat(
        C_PARENTHESES_MISMATCH);
    int animatePosition = -1;
    if (backwardMatch.hasSelection()) {
        QTextEdit::ExtraSelection sel;
        if (backwardMatchType == TextBlockUserData::Mismatch) {
            sel.cursor = backwardMatch;
            sel.format = mismatchFormat;
            extraSelections.append(sel);
        } else {

            sel.cursor = backwardMatch;
            sel.format = matchFormat;

            sel.cursor.setPosition(backwardMatch.selectionStart());
            sel.cursor.setPosition(sel.cursor.position() + 1, QTextCursor::KeepAnchor);
            extraSelections.append(sel);

            if (m_displaySettings.m_animateMatchingParentheses && sel.cursor.block().isVisible())
                animatePosition = backwardMatch.selectionStart();

            sel.cursor.setPosition(backwardMatch.selectionEnd());
            sel.cursor.setPosition(sel.cursor.position() - 1, QTextCursor::KeepAnchor);
            extraSelections.append(sel);
        }
    }

    if (forwardMatch.hasSelection()) {
        QTextEdit::ExtraSelection sel;
        if (forwardMatchType == TextBlockUserData::Mismatch) {
            sel.cursor = forwardMatch;
            sel.format = mismatchFormat;
            extraSelections.append(sel);
        } else {

            sel.cursor = forwardMatch;
            sel.format = matchFormat;

            sel.cursor.setPosition(forwardMatch.selectionStart());
            sel.cursor.setPosition(sel.cursor.position() + 1, QTextCursor::KeepAnchor);
            extraSelections.append(sel);

            sel.cursor.setPosition(forwardMatch.selectionEnd());
            sel.cursor.setPosition(sel.cursor.position() - 1, QTextCursor::KeepAnchor);
            extraSelections.append(sel);

            if (m_displaySettings.m_animateMatchingParentheses && sel.cursor.block().isVisible())
                animatePosition = forwardMatch.selectionEnd() - 1;
        }
    }


    if (animatePosition >= 0) {
        const QList<QTextEdit::ExtraSelection> selections = q->extraSelections(
            TextEditorWidget::ParenthesesMatchingSelection);
        for (const QTextEdit::ExtraSelection &sel : selections) {
            if (sel.cursor.selectionStart() == animatePosition
                || sel.cursor.selectionEnd() - 1 == animatePosition) {
                animatePosition = -1;
                break;
            }
        }
    }

    if (animatePosition >= 0) {
        cancelCurrentAnimations();// one animation is enough
        QPalette pal;
        pal.setBrush(QPalette::Text, matchFormat.foreground());
        pal.setBrush(QPalette::Base, matchFormat.background());
        QTextCursor cursor = q->textCursor();
        cursor.setPosition(animatePosition + 1);
        cursor.setPosition(animatePosition, QTextCursor::KeepAnchor);
        m_bracketsAnimator = new TextEditorAnimator(this);
        m_bracketsAnimator->init(cursor, q->font(), pal);
        connect(m_bracketsAnimator.data(), &TextEditorAnimator::updateRequest,
                this, &TextEditorWidgetPrivate::_q_animateUpdate);
    }
    if (m_displaySettings.m_highlightMatchingParentheses)
        q->setExtraSelections(TextEditorWidget::ParenthesesMatchingSelection, extraSelections);
}

void TextEditorWidgetPrivate::_q_highlightBlocks()
{
    TextEditorPrivateHighlightBlocks highlightBlocksInfo;

    QTextBlock block;
    if (extraAreaHighlightFoldedBlockNumber >= 0) {
        block = q->document()->findBlockByNumber(extraAreaHighlightFoldedBlockNumber);
        if (block.isValid()
            && block.next().isValid()
            && TextBlockUserData::foldingIndent(block.next())
            > TextBlockUserData::foldingIndent(block))
            block = block.next();
    }

    QTextBlock closeBlock = block;
    while (block.isValid()) {
        int foldingIndent = TextBlockUserData::foldingIndent(block);

        while (block.previous().isValid() && TextBlockUserData::foldingIndent(block) >= foldingIndent)
            block = block.previous();
        int nextIndent = TextBlockUserData::foldingIndent(block);
        if (nextIndent == foldingIndent)
            break;
        highlightBlocksInfo.open.prepend(block.blockNumber());
        while (closeBlock.next().isValid()
            && TextBlockUserData::foldingIndent(closeBlock.next()) >= foldingIndent )
            closeBlock = closeBlock.next();
        highlightBlocksInfo.close.append(closeBlock.blockNumber());
        int indent = qMin(visualIndent(block), visualIndent(closeBlock));
        highlightBlocksInfo.visualIndent.prepend(indent);
    }

#if 0
    if (block.isValid()) {
        QTextCursor cursor(block);
        if (extraAreaHighlightCollapseColumn >= 0)
            cursor.setPosition(cursor.position() + qMin(extraAreaHighlightCollapseColumn,
                                                        block.length()-1));
        QTextCursor closeCursor;
        bool firstRun = true;
        while (TextBlockUserData::findPreviousBlockOpenParenthesis(&cursor, firstRun)) {
            firstRun = false;
            highlightBlocksInfo.open.prepend(cursor.blockNumber());
            int visualIndent = visualIndent(cursor.block());
            if (closeCursor.isNull())
                closeCursor = cursor;
            if (TextBlockUserData::findNextBlockClosingParenthesis(&closeCursor)) {
                highlightBlocksInfo.close.append(closeCursor.blockNumber());
                visualIndent = qMin(visualIndent, visualIndent(closeCursor.block()));
            }
            highlightBlocksInfo.visualIndent.prepend(visualIndent);
        }
    }
#endif
    if (m_highlightBlocksInfo != highlightBlocksInfo) {
        m_highlightBlocksInfo = highlightBlocksInfo;
        q->viewport()->update();
        m_extraArea->update();
    }
}

void TextEditorWidgetPrivate::autocompleterHighlight(const QTextCursor &cursor)
{
    const bool animateAutoComplete = globalCompletionSettings().animateAutoComplete();
    const bool highlightAutoComplete = globalCompletionSettings().highlightAutoComplete();

    if ((!animateAutoComplete && !highlightAutoComplete)
            || q->isReadOnly() || !cursor.hasSelection()) {
        m_autoCompleteHighlightPos = QTextCursor();
    } else if (highlightAutoComplete) {
        if (m_autoCompleteHighlightPos.isNull())
            m_autoCompleteHighlightPos = cursor;
        else
            m_autoCompleteHighlightPos.setPosition(cursor.position(), QTextCursor::KeepAnchor);
    }
    if (animateAutoComplete) {
        const QTextCharFormat matchFormat = m_document->fontSettings().toTextCharFormat(
            C_AUTOCOMPLETE);
        cancelCurrentAnimations();// one animation is enough
        QPalette pal;
        pal.setBrush(QPalette::Text, matchFormat.foreground());
        pal.setBrush(QPalette::Base, matchFormat.background());
        m_autocompleteAnimator = new TextEditorAnimator(this);
        m_autocompleteAnimator->init(cursor, q->font(), pal);
        connect(m_autocompleteAnimator.data(), &TextEditorAnimator::updateRequest,
                this, &TextEditorWidgetPrivate::_q_animateUpdate);
    }
    updateAutoCompleteHighlight();
}

void TextEditorWidgetPrivate::updateAnimator(QPointer<TextEditorAnimator> animator,
                                             QPainter &painter)
{
    if (animator && animator->isRunning())
        animator->draw(&painter, q->cursorRect(animator->cursor()).topLeft());
}

void TextEditorWidgetPrivate::cancelCurrentAnimations()
{
    if (m_autocompleteAnimator)
        m_autocompleteAnimator->finish();
    if (m_bracketsAnimator)
        m_bracketsAnimator->finish();
}

void TextEditorWidget::changeEvent(QEvent *e)
{
    PlainTextEdit::changeEvent(e);
    if (e->type() == QEvent::ApplicationFontChange
        || e->type() == QEvent::FontChange) {
        if (d->m_extraArea) {
            QFont f = d->m_extraArea->font();
            f.setPointSizeF(font().pointSizeF());
            d->m_extraArea->setFont(f);
            d->slotUpdateExtraAreaWidth();
            d->m_extraArea->update();
        }
    } else if (e->type() == QEvent::PaletteChange) {
        applyFontSettings();
    }
}

void TextEditorWidget::focusInEvent(QFocusEvent *e)
{
    PlainTextEdit::focusInEvent(e);
    d->startCursorFlashTimer();
    d->updateHighlights();
}

void TextEditorWidget::focusOutEvent(QFocusEvent *e)
{
    PlainTextEdit::focusOutEvent(e);
    d->m_hoverHandlerRunner.abortHandlers();
    if (viewport()->cursor().shape() == Qt::BlankCursor)
        viewport()->setCursor(Qt::IBeamCursor);
    d->m_cursorFlashTimer.stop();
    if (d->m_cursorVisible) {
        d->m_cursorVisible = false;
        viewport()->update(d->cursorUpdateRect(d->m_cursors));
    }
    d->updateHighlights();
    if (!Utils::ToolTip::isVisible())
        d->clearCurrentSuggestion();
}

void TextEditorWidgetPrivate::maybeSelectLine()
{
    MultiTextCursor cursor = m_cursors;
    if (cursor.hasSelection())
        return;
    extendSelectionToLines();
}

void TextEditorWidgetPrivate::extendSelectionToLines()
{
    MultiTextCursor cursor = m_cursors;
    QTextDocument *document = m_document->document();
    for (QTextCursor &c : cursor) {
        const QTextBlock &block = document->findBlock(c.selectionStart());
        QTextBlock end = document->findBlock(c.selectionEnd());
        const bool endsAtLineStart = c.hasSelection() && end != block
                                     && end.position() == c.selectionEnd();
        if (!endsAtLineStart)
            end = end.next();
        c.setPosition(block.position());
        if (!end.isValid()) {
            c.movePosition(QTextCursor::PreviousCharacter);
            c.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        } else {
            c.setPosition(end.position(), QTextCursor::KeepAnchor);
        }
    }
    cursor.mergeCursors();
    q->setMultiTextCursor(cursor);
}

// shift+del
void TextEditorWidget::cutLine()
{
    d->maybeSelectLine();
    cut();
}

void TextEditorWidget::cutLines()
{
    d->extendSelectionToLines();
    cut();
}

// ctrl+ins
void TextEditorWidget::copyLine()
{
    d->maybeSelectLine();
    copy();
}

void TextEditorWidget::copyLines()
{
    d->extendSelectionToLines();
    copy();
}

void TextEditorWidget::copyWithHtml()
{
    // subclasses can have copyable text that is not in the document
    if (!multiTextCursor().hasSelection()) {
        copy();
        return;
    }
    QGuiApplication::clipboard()->setMimeData(createMimeDataFromSelection(true));
}

void TextEditorWidgetPrivate::addCursorsToLineEnds()
{
    MultiTextCursor multiCursor = q->multiTextCursor();
    MultiTextCursor newMultiCursor;
    const QList<QTextCursor> cursors = multiCursor.cursors();

    if (multiCursor.cursorCount() == 0)
        return;

    QTextDocument *document = q->document();

    for (const QTextCursor &cursor : cursors) {
        if (!cursor.hasSelection())
            continue;

        QTextBlock block = document->findBlock(cursor.selectionStart());

        while (block.isValid()) {
            int blockEnd = block.position() + block.length() - 1;
            if (blockEnd >= cursor.selectionEnd()) {
                break;
            }

            QTextCursor newCursor(document);
            newCursor.setPosition(blockEnd);
            newMultiCursor.addCursor(newCursor);

            block = block.next();
        }
    }

    if (!newMultiCursor.isNull()) {
        q->setMultiTextCursor(newMultiCursor);
    }
}

void TextEditorWidgetPrivate::addSelectionNextFindMatch()
{
    MultiTextCursor cursor = q->multiTextCursor();
    const QList<QTextCursor> cursors = cursor.cursors();

    if (cursor.cursorCount() == 0 || !cursors.first().hasSelection())
        return;

    const QTextCursor &firstCursor = cursors.first();
    const QString selection = firstCursor.selectedText();
    if (selection.contains(QChar::ParagraphSeparator))
        return;
    QTextDocument *document = firstCursor.document();

    if (Utils::anyOf(cursors, [selection = selection.toCaseFolded()](const QTextCursor &c) {
            return c.selectedText().toCaseFolded() != selection;
        })) {
        return;
    }

    const QTextDocument::FindFlags findFlags = Utils::textDocumentFlagsForFindFlags(m_findFlags);

    int searchFrom = cursors.last().selectionEnd();
    while (true) {
        QTextCursor next = document->find(selection, searchFrom, findFlags);
        if (next.isNull()) {
            QTC_ASSERT(searchFrom != 0, return);
            searchFrom = 0;
            continue;
        }
        if (next.selectionStart() == firstCursor.selectionStart())
            break;
        cursor.addCursor(next);
        q->setMultiTextCursor(cursor);
        break;
    }
}

void TextEditorWidgetPrivate::duplicateSelection(bool comment)
{
    if (comment && !m_commentDefinition.hasMultiLineStyle())
        return;

    MultiTextCursor cursor = q->multiTextCursor();
    cursor.beginEditBlock();
    for (QTextCursor &c : cursor) {
        if (c.hasSelection()) {
            // Cannot "duplicate and comment" files without multi-line comment

            QString dupText = c.selectedText().replace(QChar::ParagraphSeparator,
                                                            QLatin1Char('\n'));
            if (comment) {
                dupText = (m_commentDefinition.multiLineStart + dupText
                           + m_commentDefinition.multiLineEnd);
            }
            const int selStart = c.selectionStart();
            const int selEnd = c.selectionEnd();
            const bool cursorAtStart = (c.position() == selStart);
            c.setPosition(selEnd);
            c.insertText(dupText);
            c.setPosition(cursorAtStart ? selEnd : selStart);
            c.setPosition(cursorAtStart ? selStart : selEnd, QTextCursor::KeepAnchor);
        } else if (!m_cursors.hasMultipleCursors()) {
            const int curPos = c.position();
            const QTextBlock &block = c.block();
            QString dupText = block.text() + QLatin1Char('\n');
            if (comment && m_commentDefinition.hasSingleLineStyle())
                dupText.append(m_commentDefinition.singleLine);
            c.setPosition(block.position());
            c.insertText(dupText);
            c.setPosition(curPos);
        }
    }
    cursor.endEditBlock();
    q->setMultiTextCursor(cursor);
}

void TextEditorWidget::duplicateSelection()
{
    d->duplicateSelection(false);
}

void TextEditorWidget::addCursorsToLineEnds()
{
    d->addCursorsToLineEnds();
}

void TextEditorWidget::addSelectionNextFindMatch()
{
    d->addSelectionNextFindMatch();
}

void TextEditorWidget::duplicateSelectionAndComment()
{
    d->duplicateSelection(true);
}

void TextEditorWidget::deleteLine()
{
    d->maybeSelectLine();
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteLines()
{
    d->extendSelectionToLines();
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteEndOfLine()
{
    d->moveCursor(QTextCursor::EndOfLine, QTextCursor::KeepAnchor);
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteEndOfWord()
{
    d->moveCursor(QTextCursor::NextWord, QTextCursor::KeepAnchor);
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteEndOfWordCamelCase()
{
    MultiTextCursor cursor = multiTextCursor();
    CamelCaseCursor::right(&cursor, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteStartOfLine()
{
    d->moveCursor(QTextCursor::StartOfLine, QTextCursor::KeepAnchor);
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteStartOfWord()
{
    d->moveCursor(QTextCursor::PreviousWord, QTextCursor::KeepAnchor);
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::deleteStartOfWordCamelCase()
{
    MultiTextCursor cursor = multiTextCursor();
    CamelCaseCursor::left(&cursor, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
}

void TextEditorWidgetPrivate::setExtraSelections(Id kind, const QList<QTextEdit::ExtraSelection> &selections)
{
    if (selections.isEmpty() && m_extraSelections[kind].isEmpty())
        return;
    m_extraSelections[kind] = selections;

    if (kind == TextEditorWidget::CodeSemanticsSelection) {
        m_overlay.clear();
        for (const QTextEdit::ExtraSelection &selection : selections) {
            m_overlay.addOverlaySelection(selection.cursor,
                                              selection.format.background().color(),
                                              selection.format.background().color(),
                                              TextEditorOverlay::LockSize);
        }
        m_overlay.setVisible(!m_overlay.isEmpty());
    } else {
        QList<QTextEdit::ExtraSelection> all = m_extraSelections.value(
            TextEditorWidget::OtherSelection);

        for (auto i = m_extraSelections.constBegin(); i != m_extraSelections.constEnd(); ++i) {
            if (i.key() == TextEditorWidget::CodeSemanticsSelection
                || i.key() == TextEditorWidget::SnippetPlaceholderSelection
                || i.key() == TextEditorWidget::OtherSelection)
                continue;
            all += i.value();
        }
        q->PlainTextEdit::setExtraSelections(all);
    }
}

void TextEditorWidget::setExtraSelections(Id kind, const QList<QTextEdit::ExtraSelection> &selections)
{
    d->setExtraSelections(kind, selections);
}

QList<QTextEdit::ExtraSelection> TextEditorWidget::extraSelections(Id kind) const
{
    return d->m_extraSelections.value(kind);
}

QString TextEditorWidget::extraSelectionTooltip(int pos) const
{
    for (const QList<QTextEdit::ExtraSelection> &sel : std::as_const(d->m_extraSelections)) {
        for (const QTextEdit::ExtraSelection &s : sel) {
            if (s.cursor.selectionStart() <= pos
                && s.cursor.selectionEnd() >= pos
                && !s.format.toolTip().isEmpty())
                return s.format.toolTip();
        }
    }
    return QString();
}

void TextEditorWidget::autoIndent()
{
    MultiTextCursor cursor = multiTextCursor();
    cursor.beginEditBlock();
    // The order is important, since some indenter refer to previous indent positions.
    const QList<QTextCursor> cursors = Utils::sorted(cursor.cursors(),
            [](const QTextCursor &lhs, const QTextCursor &rhs) {
        return lhs.selectionStart() < rhs.selectionStart();
    });
    for (const QTextCursor &c : cursors)
        d->m_document->autoFormatOrIndent(c);
    cursor.mergeCursors();
    cursor.endEditBlock();
    setMultiTextCursor(cursor);
}

// A line with no word character at all - a blank line, but also the "/**", the
// bare "*" and the "*/" of a comment block - separates paragraphs and is part
// of none of them.
static bool carriesText(const QString &text)
{
    static const QRegularExpression anyLettersOrNumbers("\\w");
    return text.contains(anyLettersOrNumbers);
}

// The positions of the characters that make up the words of a paragraph,
// skipping the whitespace between them and the prefix that each line repeats.
static QList<int> wordCharacterPositions(const QString &text, const QString &linePrefix)
{
    QList<int> positions;
    for (int i = 0; i < text.size(); ++i) {
        if (!linePrefix.isEmpty() && (i == 0 || text.at(i - 1) == QChar::ParagraphSeparator)
                && QStringView(text).mid(i).startsWith(linePrefix)) {
            i += linePrefix.size() - 1;
            continue;
        }
        const QChar ch = text.at(i);
        if (!ch.isSpace() || ch == QChar::Nbsp)
            positions.append(i);
    }
    return positions;
}

// Reflows the paragraph that holds the cursor's block and returns the number of
// the block that paragraph starts at. A position given in \a position is mapped
// to where it lands in the reflowed text, or to -1 if outside the paragraph.
static int rewrapParagraphAt(QTextCursor cursor, int paragraphWidth, const TabSettingsData &ts,
                             int *position = nullptr)
{
    // The leader of a "///", "/**", or "/*!" comment, or of a "*"-led
    // continuation line inside one.
    static const QString doxygenPrefix("^\\s*(?:///|/\\*\\*|/\\*\\!|\\*)?[ *]+");

    // A single-line ("//") comment forms a paragraph on its own: it must not
    // be merged with adjacent code lines, which are not part of the comment
    // (QTCREATORBUG-31149).
    static const QRegularExpression lineCommentLeader("^\\s*//+[/!]*");
    const auto commentLeader = [](const QString &text) {
        return lineCommentLeader.match(text).captured(0);
    };
    const bool inLineComment = !commentLeader(cursor.block().text()).isEmpty();

    // Blank lines end a plain-text paragraph; a comment paragraph also ends
    // where the run of "//" comment lines does, and a paragraph of code ends
    // where such a run begins - the two are never one paragraph, whichever of
    // them the reflow started in.
    const auto isParagraphBoundary = [&](const QString &text) {
        if (inLineComment)
            return commentLeader(text).isEmpty();
        return !carriesText(text) || !commentLeader(text).isEmpty();
    };

    static const QRegularExpression immovableDoxygenCommand = [] {
        QRegularExpression re(doxygenPrefix + "[@\\\\][a-zA-Z]{2,}");
        QTC_CHECK(re.isValid());
        return re;
    }();
    const auto startsParagraph = [](const QString &text) {
        return immovableDoxygenCommand.match(text).hasMatch();
    };

    // Find start of paragraph. A doxygen command begins one of its own, so it
    // bounds this search as well: the paragraph of a "@param" line is that
    // line, not the "@brief" one above it.
    while (!startsParagraph(cursor.block().text())) {
        if (!cursor.movePosition(QTextCursor::PreviousBlock, QTextCursor::MoveAnchor))
            break;

        // If this block ends the paragraph, move marker back and terminate.
        if (isParagraphBoundary(cursor.block().text())) {
            cursor.movePosition(QTextCursor::NextBlock, QTextCursor::MoveAnchor);
            break;
        }
    }

    cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::MoveAnchor);
    const int firstBlockNumber = cursor.blockNumber();

    // Find indent level of current block.
    const QString text = cursor.block().text();
    int indentLevel = ts.indentationColumn(text);

    // If there is a common prefix, it should be kept and expanded to all lines.
    // this allows nice reflowing of doxygen style comments.
    QTextCursor nextBlock = cursor;
    QString commonPrefix;

    // Whitespace by which the paragraph's second line is indented past the
    // common prefix, aligning it under the text of a doxygen command rather
    // than under the command itself.
    QString hangingIndent;

    // Whether the paragraph extends past its first line with text of its own.
    // A line carrying no text, such as the bare leader separating paragraphs,
    // adds nothing and leaves the command alone on its line.
    bool paragraphContinues = false;

    // The whitespace by which a line is indented past the common prefix; empty
    // if it is not indented, or carries nothing but whitespace.
    const auto indentPastPrefix = [&commonPrefix](const QString &line) {
        qsizetype end = commonPrefix.size();
        while (end < line.size() && line.at(end).isSpace())
            ++end;
        if (end == commonPrefix.size() || end == line.size())
            return QString();
        return line.mid(commonPrefix.size(), end - commonPrefix.size());
    };

    if (nextBlock.movePosition(QTextCursor::NextBlock))
    {
         QString nText = nextBlock.block().text();
         int maxLength = qMin(text.size(), nText.size());

         const auto hasDoxygenPrefix = [&] {
             static const QRegularExpression pattern(doxygenPrefix);
             return pattern.match(commonPrefix).hasMatch();
         };

         // A quote that is closed on the line or followed by text opens a string
         // or character literal, which is content even where consecutive lines
         // start with one. Otherwise it is a comment leader, as in Vim script
         // or Visual Basic. An apostrophe inside a word or an escaped quote
         // does not close anything. A quote that opens a new quotation is not
         // a closing one either.
         const auto closesOnLine = [](const QString &line, qsizetype pos) {
             const QChar quote = line.at(pos);
             for (qsizetype j = line.indexOf(quote, pos + 1); j != -1;
                  j = line.indexOf(quote, j + 1)) {
                 const bool escaped = line.at(j - 1) == '\\';
                 const bool before = line.at(j - 1).isLetterOrNumber();
                 const bool after = j + 1 < line.size() && line.at(j + 1).isLetterOrNumber();
                 if (escaped || (before && after))
                     continue;
                 if (after)
                     return false;
                 return true;
             }
             return false;
         };
         for (int i = 0; i < maxLength; ++i) {
             const QChar ch = text.at(i);
             const bool opensLiteral = (ch == '"' || ch == '\'')
                     && (closesOnLine(text, i) || closesOnLine(nText, i)
                         || (i + 1 < text.size() && !text.at(i + 1).isSpace()));

             if (ch != nText[i] || ch.isLetterOrNumber() || opensLiteral
                     || ((ch == '@' || ch == '\\' ) && hasDoxygenPrefix())) {
                 break;
             }
             commonPrefix.append(ch);
         }

         // Such an indent is only recognized under a doxygen command, where it
         // has an unambiguous meaning; elsewhere an indented second line is
         // just as likely to be incidental. The line has to belong to the
         // paragraph for its indentation to say anything about it.
         paragraphContinues = !isParagraphBoundary(nText) && !startsParagraph(nText)
                              && carriesText(nText);
         if (startsParagraph(text) && paragraphContinues)
             hangingIndent = indentPastPrefix(nText);
    }

    // A lone "//" comment line has no following comment line to derive the
    // common prefix from; take it from the comment leader itself, so the
    // leader is preserved instead of being reflowed away.
    if (commonPrefix.isEmpty() && inLineComment) {
        static const QRegularExpression leaderWithSpace("^\\s*//+[/!]*\\s?");
        commonPrefix = leaderWithSpace.match(cursor.block().text()).captured(0);
    }

    // A command whose own paragraph is still one line has nothing to take an
    // indent from, so follow the style the comment block already shows and
    // reuse the indent of the nearest command above it. A paragraph that does
    // continue keeps its own layout, flush with the leader included. The
    // block's lines share the comment leader, but not the whitespace
    // separating it from the text: the line between two paragraphs carries
    // the leader alone.
    if (hangingIndent.isEmpty() && !paragraphContinues && startsParagraph(text)) {
        QString blockLeader = commonPrefix;
        while (!blockLeader.isEmpty() && blockLeader.back().isSpace())
            blockLeader.chop(1);

        // Without a leader there is nothing to delimit the block by, and an
        // indent from an unrelated paragraph must not leak in.
        if (!blockLeader.isEmpty()) {
            QTextCursor scan = cursor;
            QString below = text;
            while (scan.movePosition(QTextCursor::PreviousBlock)) {
                const QString line = scan.block().text();
                if (!line.startsWith(blockLeader))
                    break;
                if (startsParagraph(line)) {
                    // Two commands in a row say nothing about indentation.
                    if (!startsParagraph(below))
                        hangingIndent = indentPastPrefix(below);
                    break;
                }
                below = line;
            }
        }
    }

    // Find end of paragraph.
    while (cursor.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor)) {
        QString text = cursor.block().text();

        if (isParagraphBoundary(text) || startsParagraph(text))
            break;
    }


    QString selectedText = cursor.selectedText();
    const int paragraphStart = cursor.selectionStart();
    const int paragraphEnd = cursor.selectionEnd();
    const QString linePrefix = commonPrefix;
    const QList<int> wordCharsBefore = wordCharacterPositions(selectedText, linePrefix);

    // Preserve initial indent level.or common prefix.
    QString spacing;

    if (commonPrefix.isEmpty()) {
        spacing = ts.indentationString(0, indentLevel, 0);
    } else {
        spacing = commonPrefix;
        // The prefix reaches only as far as the line it was compared against,
        // and in a "/** */" block that is a bare "*" or the closing "*/". It
        // can therefore stop right before the space that separates the leader
        // from the text. That space is part of the leader, so write it out
        // again - but leave it out of the prefix that gets stripped, which the
        // remaining lines need not carry.
        const QChar separator = text.size() > spacing.size() ? text.at(spacing.size()) : QChar();
        if (!spacing.back().isSpace() && (separator == ' ' || separator == '\t'))
            spacing.append(separator);
        indentLevel = ts.columnCountForText(spacing);
    }

    // Continuation lines carry the hanging indent; the first one must not, as
    // it is the line the command itself is on.
    QString continuationSpacing = spacing;
    int continuationIndentLevel = indentLevel;
    if (!hangingIndent.isEmpty()) {
        // Measured against the common prefix, so rebuild from that rather than
        // from the possibly separator-extended spacing.
        continuationSpacing = commonPrefix + hangingIndent;
        continuationIndentLevel = ts.columnCountForText(continuationSpacing);
    }

    int currentLength = indentLevel;
    QString result;
    result.append(spacing);

    // Remove existing instances of any common prefix from paragraph to
    // reflow.
    selectedText.remove(0, commonPrefix.size());
    commonPrefix.prepend(QChar::ParagraphSeparator);
    selectedText.replace(commonPrefix, QLatin1String("\n"));

    // remove any repeated spaces, trim lines to PARAGRAPH_WIDTH width and
    // keep the same indentation level as first line in paragraph.
    QString currentWord;

    for (const QChar &ch : std::as_const(selectedText)) {
        if (ch.isSpace() && ch != QChar::Nbsp) {
            if (!currentWord.isEmpty()) {
                currentLength += currentWord.size() + 1;

                if (currentLength > paragraphWidth) {
                    currentLength = currentWord.size() + 1 + continuationIndentLevel;
                    result.chop(1); // remove trailing space
                    result.append(QChar::ParagraphSeparator);
                    result.append(continuationSpacing);
                }

                result.append(currentWord);
                result.append(QLatin1Char(' '));
                currentWord.clear();
            }

            continue;
        }

        currentWord.append(ch);
    }
    result.chop(1);
    result.append(QChar::ParagraphSeparator);

    cursor.insertText(result);

    // Keep the position at the same character of the same word. A position
    // right after a word character stays after it, any other one moves to the
    // start of the next word.
    if (position && *position >= paragraphStart && *position < paragraphEnd) {
        const int offset = *position - paragraphStart;
        const QList<int> wordCharsAfter = wordCharacterPositions(result, linePrefix);
        const auto it = std::lower_bound(wordCharsBefore.begin(), wordCharsBefore.end(), offset);
        const int index = int(it - wordCharsBefore.begin());
        int restored = 0;
        if (index > 0 && wordCharsBefore.at(index - 1) == offset - 1)
            restored = wordCharsAfter.value(index - 1) + 1;
        else if (index < wordCharsAfter.size())
            restored = wordCharsAfter.at(index);
        else if (!wordCharsAfter.isEmpty())
            restored = wordCharsAfter.last() + 1;
        *position = paragraphStart + restored;
    } else if (position) {
        *position = -1;
    }

    return firstBlockNumber;
}

void TextEditorWidget::rewrapParagraph()
{
    const int paragraphWidth = marginSettings().m_marginColumn;
    const TabSettingsData ts = d->m_document->tabSettings();
    const QTextCursor selection = textCursor();

    QTextCursor editBlock = selection;
    editBlock.beginEditBlock();

    if (selection.hasSelection()) {
        // Reflow every paragraph the selection touches, starting with the last
        // one, so that reflowing a paragraph does not move those still to come.
        QTextDocument * const doc = document();
        const int firstBlock = doc->findBlock(selection.selectionStart()).blockNumber();
        QTextBlock last = doc->findBlock(selection.selectionEnd());

        // A selection that ends where a line begins does not reach into it.
        if (last.blockNumber() > firstBlock && last.position() == selection.selectionEnd())
            last = last.previous();

        for (int number = last.blockNumber(); number >= firstBlock; --number) {
            const QTextBlock block = doc->findBlockByNumber(number);
            if (block.isValid() && carriesText(block.text()))
                number = rewrapParagraphAt(QTextCursor(block), paragraphWidth, ts);
        }
    } else {
        int position = selection.position();
        rewrapParagraphAt(selection, paragraphWidth, ts, &position);
        if (position >= 0) {
            QTextCursor restored = textCursor();
            restored.setPosition(position);
            setTextCursor(restored);
        }
    }

    editBlock.endEditBlock();
}

void TextEditorWidget::unCommentSelection()
{
    const bool singleLine = d->m_document->typingSettings().m_preferSingleLineComments;
    const MultiTextCursor cursor = Utils::unCommentSelection(multiTextCursor(),
                                                             d->m_commentDefinition,
                                                             singleLine);
    setMultiTextCursor(cursor);
}

void TextEditorWidget::autoFormat()
{
    QTextCursor cursor = textCursor();
    cursor.beginEditBlock();
    d->m_document->autoFormat(cursor);
    cursor.endEditBlock();
}

void TextEditorWidget::encourageApply()
{
    if (!d->m_snippetOverlay.isVisible() || d->m_snippetOverlay.isEmpty())
        return;
    d->m_snippetOverlay.updateEquivalentSelections(textCursor());
}

void TextEditorWidget::showEvent(QShowEvent* e)
{
    triggerPendingUpdates();
    // PlainTextEdit::showEvent scrolls to make the cursor visible on first show
    // which we don't want, since we restore previous states when
    // opening editors, and when splitting/duplicating.
    // So restore the previous state after that.
    QByteArray state;
    if (d->m_wasNotYetShown)
        state = saveState();
    PlainTextEdit::showEvent(e);
    if (d->m_wasNotYetShown) {
        restoreState(state);
        d->m_wasNotYetShown = false;
    }
}

void TextEditorWidgetPrivate::applyFontSettingsDelayed()
{
    m_fontSettingsNeedsApply = true;
    if (!m_isCombinedEditor)
        setBackgroundColor();
    if (q->isVisible())
        q->triggerPendingUpdates();
    updateActions();
}

void TextEditorWidgetPrivate::markRemoved(TextMark *mark)
{
    if (m_dragMark == mark) {
        m_dragMark = nullptr;
        m_markDragging = false;
        m_markDragStart = QPoint();
        QGuiApplication::restoreOverrideCursor();
    }

    auto it = m_annotationRects.find(mark->lineNumber() - 1);
    if (it == m_annotationRects.end())
        return;

    Utils::erase(it.value(), [mark](AnnotationRect rect) {
        return rect.mark == mark;
    });
}

void TextEditorWidget::triggerPendingUpdates()
{
    if (d->m_fontSettingsNeedsApply)
        applyFontSettings();
    textDocument()->triggerPendingUpdates();
}

void TextEditorWidget::applyFontSettings()
{
    d->m_fontSettingsNeedsApply = false;
    const FontSettingsData &fs = textDocument()->fontSettings();
    const QTextCharFormat textFormat = fs.toTextCharFormat(C_TEXT);
    const QTextCharFormat lineNumberFormat = fs.toTextCharFormat(C_LINE_NUMBER);
    QFont font(textFormat.font());

    if (font != this->font()) {
        setFont(font);
        d->updateTabStops(); // update tab stops, they depend on the font
    } else if (font != document()->defaultFont()) {
        // When the editor already have the correct font configured it wont generate a font change
        // signal. In turn the default font of the document wont get updated so we need to do that
        // manually here
        document()->setDefaultFont(font);
        if (auto documentLayout = qobject_cast<TextDocumentLayout*>(document()->documentLayout()))
            documentLayout->emitDocumentSizeChanged();
    }

    QPalette p = palette();
    p.setBrush(QPalette::Text, textFormat.foreground());
    p.setBrush(QPalette::Base, textFormat.background());
    setPalette(p);

    // Line numbers
    QPalette ep;
    ep.setColor(QPalette::Dark, lineNumberFormat.foreground().color());
    ep.setColor(QPalette::Window, lineNumberFormat.background().style() != Qt::NoBrush ?
                lineNumberFormat.background().color() : textFormat.background().color());
    if (ep != d->m_extraArea->palette()) {
        d->m_extraArea->setPalette(ep);
        d->slotUpdateExtraAreaWidth();   // Adjust to new font width
    }

    d->updateHighlights();
}

void TextEditorWidget::setDisplaySettings(const DisplaySettingsData &ds)
{
    const TextEditor::FontSettingsData fs = globalFontSettings().data();
    if (fs.relativeLineSpacing() == 100)
        setLineWrapMode(ds.m_textWrapping ? PlainTextEdit::WidgetWidth : PlainTextEdit::NoWrap);
    else
        setLineWrapMode(PlainTextEdit::NoWrap);

    QTC_ASSERT((fs.relativeLineSpacing() == 100) || (fs.relativeLineSpacing() != 100
        && lineWrapMode() == PlainTextEdit::NoWrap), setLineWrapMode(PlainTextEdit::NoWrap));

    const bool wrapping = lineWrapMode() != PlainTextEdit::NoWrap;
    editorLayout()->setBreakIndent(ds.m_breakindent && wrapping,
                                   ds.m_breakindentMin, ds.m_breakindentShift);
    editorLayout()->setShowBreak(wrapping ? ds.m_showBreak : QString(), ds.m_breakindentSbr);

    setLineNumbersVisible(ds.m_displayLineNumbers);
    setHighlightCurrentLine(ds.m_highlightCurrentLine);
    setRevisionsVisible(ds.m_markTextChanges);
    setCenterOnScroll(ds.m_centerCursorOnScroll);
    setParenthesesMatchingEnabled(ds.m_highlightMatchingParentheses);
    d->m_toolBarItems->setItemVisible(ENCODING_ID, ds.m_displayFileEncoding);

    const QTextOption::Flags currentOptionFlags = document()->defaultTextOption().flags();
    QTextOption::Flags optionFlags = currentOptionFlags;
    optionFlags.setFlag(QTextOption::AddSpaceForLineAndParagraphSeparators);
    optionFlags.setFlag(QTextOption::ShowTabsAndSpaces, ds.m_visualizeWhitespace);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    optionFlags.setFlag(QTextOption::ShowDefaultIgnorables, true);
#endif
    if (optionFlags != currentOptionFlags) {
        if (SyntaxHighlighter *highlighter = textDocument()->syntaxHighlighter())
            highlighter->rehighlight();
        QTextOption option = document()->defaultTextOption();
        option.setFlags(optionFlags);
        document()->setDefaultTextOption(option);
    }

    d->m_displaySettings = ds;
    if (!ds.m_displayScopeEnds || ds.m_scopeEndDisplay != ScopeEndDisplay::OnHover)
        d->updateHoveredBlock(-1);
    if (!ds.m_highlightBlocks) {
        d->extraAreaHighlightFoldedBlockNumber = -1;
        d->m_highlightBlocksInfo = TextEditorPrivateHighlightBlocks();
    }

    d->updateCodeFoldingVisible();
    d->updateFileLineEndingVisible();
    d->updateTabSettingsButtonVisible();
    d->updateHighlights();
    d->setupScrollBar();
    d->updateCursorSelections();
    // the +/- diff sign column may have appeared or disappeared
    d->slotUpdateExtraAreaWidth();
    viewport()->update();
    extraArea()->update();
}

void TextEditorWidget::setDiffChangeSigns(const QHash<int, QChar> &blockSigns, bool hasRemovedRows)
{
    if (d->m_diffChangeSigns == blockSigns && d->m_diffHasRemovedRows == hasRemovedRows)
        return;

    d->m_diffChangeSigns = blockSigns;
    d->m_diffHasRemovedRows = hasRemovedRows;

    // ghost rows are signed from the layout and have no entry in the map, so
    // their sign is added here
    QString glyphs = hasRemovedRows ? QString(TextEditor::Constants::DIFF_REMOVED_LINE_SIGN) : QString();
    for (const QChar sign : blockSigns) {
        if (!sign.isNull() && !glyphs.contains(sign))
            glyphs += sign;
    }
    if (d->m_diffSignGlyphs != glyphs) {
        d->m_diffSignGlyphs = glyphs;
        if (d->m_displaySettings.m_markDiffChangeSigns)
            d->slotUpdateExtraAreaWidth(); // the sign column appeared or resized
    }
    extraArea()->update();
}

void TextEditorWidget::setMarginSettings(const MarginSettingsData &ms)
{
    d->m_marginSettings = ms;
    updateVisualWrapColumn();

    viewport()->update();
    extraArea()->update();
    d->updateCenteringContentMargins();
}

/*!
    Sets the margin settings that come from the configuration, that is the
    global or project settings, with the settings of \c .editorconfig files
    for the document applied on top.

    Use setMarginSettings() for an explicit change of this editor's margin.
*/
void TextEditorWidget::setConfiguredMarginSettings(const MarginSettingsData &marginSettings)
{
    d->m_configuredMarginSettings = marginSettings;
    d->m_appliedMaxLineLength = textDocument()->editorConfig().maxLineLength;
    MarginSettingsData effective = marginSettings;
    textDocument()->editorConfig().applyTo(effective);
    setMarginSettings(effective);
}

void TextEditorWidget::setBehaviorSettings(const BehaviorSettingsData &bs)
{
    d->m_behaviorSettings = bs;
}

void TextEditorWidget::setTypingSettings(const TypingSettingsData &typingSettings)
{
    d->m_document->setTypingSettings(typingSettings);
    d->setupFromDefinition(d->currentDefinition());
}

void TextEditorWidget::setStorageSettings(const StorageSettingsData &storageSettings)
{
    d->m_document->setStorageSettings(storageSettings);
}

void TextEditorWidget::updateCompletionSettings()
{
    const CompletionSettings &s = globalCompletionSettings();
    d->m_autoCompleter->setAutoInsertBracketsEnabled(s.autoInsertBrackets());
    d->m_autoCompleter->setSurroundWithBracketsEnabled(s.surroundingAutoBrackets());
    d->m_autoCompleter->setAutoInsertQuotesEnabled(s.autoInsertQuotes());
    d->m_autoCompleter->setSurroundWithQuotesEnabled(s.surroundingAutoQuotes());
    d->m_autoCompleter->setOverwriteClosingCharsEnabled(s.overwriteClosingChars());
}

void TextEditorWidget::setExtraEncodingSettings(const ExtraEncodingSettingsData &extraEncodingSettings)
{
    d->m_document->setExtraEncodingSettings(extraEncodingSettings);
}

void TextEditorWidget::foldCurrentBlock()
{
    fold(textCursor().block());
}

void TextEditorWidget::fold(const QTextBlock &block, bool recursive)
{
    if (singleShotAfterHighlightingDone([this, block] { fold(block); }))
        return;

    QTextDocument *doc = document();
    auto documentLayout = qobject_cast<TextDocumentLayout*>(doc->documentLayout());
    QTC_ASSERT(documentLayout, return);
    QTextBlock b = block;
    if (!(TextBlockUserData::canFold(b) && b.next().isVisible())) {
        // find the closest previous block which can fold
        int indent = TextBlockUserData::foldingIndent(b);
        while (b.isValid() && (TextBlockUserData::foldingIndent(b) >= indent || !b.isVisible()))
            b = b.previous();
    }
    if (b.isValid()) {
        TextBlockUserData::doFoldOrUnfold(b, false, recursive);
        d->moveCursorVisible();
        documentLayout->requestUpdate();
        documentLayout->emitDocumentSizeChanged();
    }
}

void TextEditorWidget::unfold(const QTextBlock &block, bool recursive)
{
    if (singleShotAfterHighlightingDone([this, block] { unfold(block); }))
        return;

    QTextDocument *doc = document();
    auto documentLayout = qobject_cast<TextDocumentLayout*>(doc->documentLayout());
    QTC_ASSERT(documentLayout, return);
    QTextBlock b = block;
    while (b.isValid() && !b.isVisible())
        b = b.previous();
    TextBlockUserData::doFoldOrUnfold(b, true, recursive);
    d->moveCursorVisible();
    documentLayout->requestUpdate();
    documentLayout->emitDocumentSizeChanged();
}

void TextEditorWidget::unfoldCurrentBlock()
{
    unfold(textCursor().block());
}

void TextEditorWidget::toggleFoldAll()
{
    if (singleShotAfterHighlightingDone([this] { toggleFoldAll(); }))
        return;

    QTextDocument *doc = document();
    QTextBlock block = doc->firstBlock();

    bool makeVisible = true;
    while (block.isValid()) {
        if (block.isVisible() && TextBlockUserData::canFold(block) && block.next().isVisible()) {
            makeVisible = false;
            break;
        }
        block = block.next();
    }

    unfoldAll(makeVisible);
}

void TextEditorWidget::unfoldAll(bool unfold)
{
    if (singleShotAfterHighlightingDone([this, unfold] { unfoldAll(unfold); }))
        return;

    QTextDocument *doc = document();
    auto documentLayout = qobject_cast<TextDocumentLayout*>(doc->documentLayout());
    QTC_ASSERT(documentLayout, return);

    QTextBlock block = doc->firstBlock();

    while (block.isValid()) {
        if (TextBlockUserData::canFold(block))
            TextBlockUserData::doFoldOrUnfold(block, unfold);
        block = block.next();
    }

    d->moveCursorVisible();
    documentLayout->requestUpdate();
    documentLayout->emitDocumentSizeChanged();
    centerCursor();
}

void TextEditorWidget::cut()
{
    copy();
    MultiTextCursor cursor = multiTextCursor();
    cursor.removeSelectedText();
    setMultiTextCursor(cursor);
    d->collectToCircularClipboard();
}

void TextEditorWidget::selectAll()
{
    // Directly update the internal multi text cursor here to prevent calling setTextCursor.
    // This would indirectly make sure the cursor is visible which is not desired for select all.
    QTextCursor c = PlainTextEdit::textCursor();
    c.select(QTextCursor::Document);
    const_cast<MultiTextCursor &>(d->m_cursors).setCursors({c});
    PlainTextEdit::selectAll();
}

void TextEditorWidget::copy()
{
    PlainTextEdit::copy();
    d->collectToCircularClipboard();
}

void TextEditorWidget::paste()
{
    PlainTextEdit::paste();
    encourageApply();
}

void TextEditorWidgetPrivate::collectToCircularClipboard()
{
    const QMimeData *mimeData = QApplication::clipboard()->mimeData();
    if (!mimeData)
        return;
    CircularClipboard *circularClipBoard = CircularClipboard::instance();
    circularClipBoard->collect(TextEditorWidget::duplicateMimeData(mimeData));
    // We want the latest copied content to be the first one to appear on circular paste.
    circularClipBoard->toLastCollect();
}

void TextEditorWidget::circularPaste()
{
    CircularClipboard *circularClipBoard = CircularClipboard::instance();
    if (const QMimeData *clipboardData = QApplication::clipboard()->mimeData()) {
        circularClipBoard->collect(TextEditorWidget::duplicateMimeData(clipboardData));
        circularClipBoard->toLastCollect();
    }

    if (circularClipBoard->size() > 1) {
        invokeAssist(QuickFix, &clipboardAssistProvider());
        return;
    }

    if (const QMimeData *mimeData = circularClipBoard->next().get()) {
        QApplication::clipboard()->setMimeData(TextEditorWidget::duplicateMimeData(mimeData));
        paste();
    }
}

void TextEditorWidget::pasteWithoutFormat()
{
    d->m_skipFormatOnPaste = true;
    paste();
    d->m_skipFormatOnPaste = false;
}

void TextEditorWidget::switchUtf8bom()
{
    textDocument()->switchUtf8Bom();
}

QMimeData *TextEditorWidget::createMimeDataFromSelection() const
{
    return createMimeDataFromSelection(false);
}

QMimeData *TextEditorWidget::createMimeDataFromSelection(bool withHtml) const
{
    if (multiTextCursor().hasSelection()) {
        auto mimeData = new QMimeData;

        QString text = plainTextFromSelection(multiTextCursor());
        mimeData->setText(text);

        // Copy the selected text as HTML
        if (withHtml) {
            // Create a new document from the selected text document fragment
            auto tempDocument = new QTextDocument;
            QTextCursor tempCursor(tempDocument);
            for (const QTextCursor &cursor : multiTextCursor()) {
                if (!cursor.hasSelection())
                    continue;
                tempCursor.insertFragment(cursor.selection());

                // Apply the additional formats set by the syntax highlighter
                QTextBlock start = document()->findBlock(cursor.selectionStart());
                QTextBlock last = document()->findBlock(cursor.selectionEnd());
                QTextBlock end = last.next();

                const int selectionStart = cursor.selectionStart();
                const int endOfDocument = tempDocument->characterCount() - 1;
                int removedCount = 0;
                for (QTextBlock current = start; current.isValid() && current != end;
                     current = current.next()) {
                    if (selectionVisible(current.blockNumber())) {
                        const QTextLayout *layout = editorLayout()->blockLayout(current);
                        const QList<QTextLayout::FormatRange> ranges = layout->formats();
                        for (const QTextLayout::FormatRange &range : ranges) {
                            // only the editor paints the hints into the room reserved for them
                            if (isInlayHintFormat(range))
                                continue;
                            const int startPosition = current.position() + range.start
                                                      - selectionStart - removedCount;
                            const int endPosition = startPosition + range.length;
                            if (endPosition <= 0 || startPosition >= endOfDocument - removedCount)
                                continue;
                            tempCursor.setPosition(qMax(startPosition, 0));
                            tempCursor.setPosition(qMin(endPosition, endOfDocument - removedCount),
                                                   QTextCursor::KeepAnchor);
                            tempCursor.setCharFormat(range.format);
                        }
                    } else {
                        const int startPosition = current.position() - selectionStart
                                                  - removedCount;
                        int endPosition = startPosition + current.text().size();
                        if (current != last)
                            endPosition++;
                        removedCount += endPosition - startPosition;
                        tempCursor.setPosition(startPosition);
                        tempCursor.setPosition(endPosition, QTextCursor::KeepAnchor);
                        tempCursor.deleteChar();
                    }
                }
            }

            // Reset the user states since they are not interesting
            for (QTextBlock block = tempDocument->begin(); block.isValid(); block = block.next())
                block.setUserState(-1);

            // Make sure the text appears pre-formatted
            tempCursor.setPosition(0);
            tempCursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
            QTextBlockFormat blockFormat = tempCursor.blockFormat();
            blockFormat.setNonBreakableLines(true);
            tempCursor.setBlockFormat(blockFormat);

            mimeData->setHtml(tempCursor.selection().toHtml());
            delete tempDocument;
        }

        if (!multiTextCursor().hasMultipleCursors()) {
            /*
                Try to figure out whether we are copying an entire block, and store the
                complete block including indentation in the qtcreator.blocktext mimetype.
            */
            QTextCursor cursor = multiTextCursor().mainCursor();
            QTextCursor selstart = cursor;
            selstart.setPosition(cursor.selectionStart());
            QTextCursor selend = cursor;
            selend.setPosition(cursor.selectionEnd());

            bool startOk = TabSettingsData::cursorIsAtBeginningOfLine(selstart);
            bool multipleBlocks = (selend.block() != selstart.block());

            if (startOk && multipleBlocks) {
                selstart.movePosition(QTextCursor::StartOfBlock);
                if (TabSettingsData::cursorIsAtBeginningOfLine(selend))
                    selend.movePosition(QTextCursor::StartOfBlock);
                cursor.setPosition(selstart.position());
                cursor.setPosition(selend.position(), QTextCursor::KeepAnchor);
                text = plainTextFromSelection(cursor);
                mimeData->setData(QLatin1String(kTextBlockMimeType), text.toUtf8());
            }
        }
        return mimeData;
    }
    return nullptr;
}

bool TextEditorWidget::canInsertFromMimeData(const QMimeData *source) const
{
    return PlainTextEdit::canInsertFromMimeData(source);
}

struct MappedText
{
    MappedText(const QString text, MultiTextCursor &cursor)
        : text(text)
    {
        if (cursor.hasMultipleCursors()) {
            texts = text.split('\n');
            if (texts.last().isEmpty())
                texts.removeLast();
            if (texts.count() != cursor.cursorCount())
                texts.clear();
        }
    }

    QString textAt(int i) const
    {
        return texts.value(i, text);
    }

    QStringList texts;
    const QString text;
};

void TextEditorWidget::insertFromMimeData(const QMimeData *source)
{
    if (!source || isReadOnly())
        return;

    QString text = source->text();
    if (text.isEmpty())
        return;

    if (d->m_codeAssistant.hasContext())
        d->m_codeAssistant.destroyContext();

    if (d->m_snippetOverlay.isVisible() && (text.contains('\n') || text.contains('\t')))
        d->m_snippetOverlay.accept();

    const bool selectInsertedText = source->property(dropProperty).toBool();
    const TypingSettingsData &tps = d->m_document->typingSettings();
    MultiTextCursor cursor = multiTextCursor();
    if (!tps.m_autoIndent) {
        cursor.insertText(text, selectInsertedText);
        setMultiTextCursor(cursor);
        return;
    }

    if (source->hasFormat(QLatin1String(kTextBlockMimeType))) {
        text = QString::fromUtf8(source->data(QLatin1String(kTextBlockMimeType)));
        if (text.isEmpty())
            return;
    }

    MappedText mappedText(text, cursor);

    int index = 0;
    cursor.beginEditBlock();
    for (QTextCursor &cursor : cursor) {
        const QString textForCursor = mappedText.textAt(index++);

        cursor.removeSelectedText();

        bool insertAtBeginningOfLine = TabSettingsData::cursorIsAtBeginningOfLine(cursor);
        int reindentBlockStart = cursor.blockNumber() + (insertAtBeginningOfLine ? 0 : 1);

        bool hasFinalNewline = (textForCursor.endsWith(QLatin1Char('\n'))
                                || textForCursor.endsWith(QChar::ParagraphSeparator)
                                || textForCursor.endsWith(QLatin1Char('\r')));

        if (insertAtBeginningOfLine
            && hasFinalNewline) // since we'll add a final newline, preserve current line's indentation
            cursor.setPosition(cursor.block().position());

        int cursorPosition = cursor.position();
        cursor.insertText(textForCursor);
        const QTextCursor endCursor = cursor;
        QTextCursor startCursor = endCursor;
        startCursor.setPosition(cursorPosition);

        int reindentBlockEnd = cursor.blockNumber() - (hasFinalNewline ? 1 : 0);

        if (!d->m_skipFormatOnPaste
            && (reindentBlockStart < reindentBlockEnd
                || (reindentBlockStart == reindentBlockEnd
                    && (!insertAtBeginningOfLine || hasFinalNewline)))) {
            if (insertAtBeginningOfLine && !hasFinalNewline) {
                QTextCursor unnecessaryWhitespace = cursor;
                unnecessaryWhitespace.setPosition(cursorPosition);
                unnecessaryWhitespace.movePosition(QTextCursor::StartOfBlock,
                                                   QTextCursor::KeepAnchor);
                unnecessaryWhitespace.removeSelectedText();
            }
            QTextCursor c = cursor;
            c.setPosition(cursor.document()->findBlockByNumber(reindentBlockStart).position());
            c.setPosition(cursor.document()->findBlockByNumber(reindentBlockEnd).position(),
                          QTextCursor::KeepAnchor);
            d->m_document->autoReindent(c);
        }

        if (selectInsertedText) {
            cursor.setPosition(startCursor.position());
            cursor.setPosition(endCursor.position(), QTextCursor::KeepAnchor);
        }
    }
    cursor.endEditBlock();
    setMultiTextCursor(cursor);
}

void TextEditorWidget::dragLeaveEvent(QDragLeaveEvent *)
{
    const QRect rect = cursorRect(d->m_dndCursor);
    d->m_dndCursor = QTextCursor();
    if (!rect.isNull())
        viewport()->update(rect);
}

void TextEditorWidget::dragMoveEvent(QDragMoveEvent *e)
{
    const QRect rect = cursorRect(d->m_dndCursor);
    d->m_dndCursor = cursorForPosition(e->position().toPoint());
    if (!rect.isNull())
        viewport()->update(rect);
    viewport()->update(cursorRect(d->m_dndCursor));
}

void TextEditorWidget::dropEvent(QDropEvent *e)
{
    const QRect rect = cursorRect(d->m_dndCursor);
    d->m_dndCursor = QTextCursor();
    if (!rect.isNull())
        viewport()->update(rect);
    const QMimeData *mime = e->mimeData();
    if (!canInsertFromMimeData(mime))
        return;
    // Update multi text cursor before inserting data
    MultiTextCursor cursor = multiTextCursor();
    cursor.beginEditBlock();
    const QTextCursor eventCursor = cursorForPosition(e->position().toPoint());
    if (e->dropAction() == Qt::MoveAction && e->source() == viewport())
        cursor.removeSelectedText();
    cursor.setCursors({eventCursor});
    setMultiTextCursor(cursor);
    QMimeData *mimeOverwrite = nullptr;
    if (mime && (mime->hasText() || mime->hasHtml())) {
        mimeOverwrite = duplicateMimeData(mime);
        mimeOverwrite->setProperty(dropProperty, true);
        mime = mimeOverwrite;
    }
    insertFromMimeData(mime);
    delete mimeOverwrite;
    cursor.endEditBlock();
    e->acceptProposedAction();
}

QMimeData *TextEditorWidget::duplicateMimeData(const QMimeData *source)
{
    Q_ASSERT(source);

    auto mimeData = new QMimeData;
    mimeData->setText(source->text());
    mimeData->setHtml(source->html());
    if (source->hasFormat(QLatin1String(kTextBlockMimeType))) {
        mimeData->setData(QLatin1String(kTextBlockMimeType),
                          source->data(QLatin1String(kTextBlockMimeType)));
    }

    return mimeData;
}

QString TextEditorWidget::lineNumber(int blockNumber) const
{
    return QString::number(blockNumber + 1);
}

int TextEditorWidget::lineNumberDigits() const
{
    int digits = 2;
    int max = qMax(1, blockCount());
    while (max >= 100) {
        max /= 10;
        ++digits;
    }
    return digits;
}

bool TextEditorWidget::selectionVisible(int blockNumber) const
{
    Q_UNUSED(blockNumber)
    return true;
}

bool TextEditorWidget::replacementVisible(int blockNumber) const
{
    Q_UNUSED(blockNumber)
    return true;
}

QColor TextEditorWidget::replacementPenColor(int blockNumber) const
{
    Q_UNUSED(blockNumber)
    return {};
}

void TextEditorWidget::setupFallBackEditor(Id id)
{
    TextDocumentPtr doc(new TextDocument(id));
    doc->setFontSettings(globalFontSettings().data());
    setTextDocument(doc);
}

void TextEditorWidget::appendStandardContextMenuActions(QMenu *menu)
{
    if (optionalActions() & OptionalActions::FollowSymbolUnderCursor) {
        const auto action = ActionManager::command(Constants::FOLLOW_SYMBOL_UNDER_CURSOR)->action();
        if (!menu->actions().contains(action))
            menu->addAction(action);
    }
    if (optionalActions() & OptionalActions::FollowTypeUnderCursor) {
        const auto action = ActionManager::command(Constants::FOLLOW_SYMBOL_TO_TYPE)->action();
        if (!menu->actions().contains(action))
            menu->addAction(action);
    }
    if (optionalActions() & OptionalActions::FindUsage) {
        const auto action = ActionManager::command(Constants::FIND_USAGES)->action();
        if (!menu->actions().contains(action))
            menu->addAction(action);
    }
    if (optionalActions() & OptionalActions::RenameSymbol) {
        const auto action = ActionManager::command(Constants::RENAME_SYMBOL)->action();
        if (!menu->actions().contains(action))
            menu->addAction(action);
    }
    if (optionalActions() & OptionalActions::CallHierarchy) {
        const auto action = ActionManager::command(Constants::OPEN_CALL_HIERARCHY)->action();
        if (!menu->actions().contains(action))
            menu->addAction(action);
    }
    if (optionalActions() & OptionalActions::TypeHierarchy) {
        const auto action = ActionManager::command(Constants::OPEN_TYPE_HIERARCHY)->action();
        if (!menu->actions().contains(action))
            menu->addAction(action);
    }

    menu->addSeparator();
    appendMenuActionsFromContext(menu, Constants::M_STANDARDCONTEXTMENU);

    if (Command *bomCmd = ActionManager::command(Constants::SWITCH_UTF8BOM)) {
        QAction *a = bomCmd->action();
        TextDocument *doc = textDocument();
        if (doc->encoding().isUtf8() && doc->supportsUtf8Bom()) {
            a->setVisible(true);
            a->setText(doc->format().hasUtf8Bom ? Tr::tr("Delete UTF-8 BOM on Save")
                                                : Tr::tr("Add UTF-8 BOM on Save"));
        } else {
            a->setVisible(false);
        }
    }
}

uint TextEditorWidget::optionalActions()
{
    return d->m_optionalActionMask;
}

void TextEditorWidget::setOptionalActions(uint optionalActionMask)
{
    if (d->m_optionalActionMask == optionalActionMask)
        return;
    d->m_optionalActionMask = optionalActionMask;
    d->updateOptionalActions();
}

void TextEditorWidget::addOptionalActions( uint optionalActionMask)
{
    setOptionalActions(d->m_optionalActionMask | optionalActionMask);
}

BaseTextEditor::BaseTextEditor()
    : d(new BaseTextEditorPrivate)
{
    addContext(Constants::C_TEXTEDITOR);
    setContextHelpProvider([this](const HelpCallback &callback) {
        editorWidget()->contextHelpItem(callback);
    });
}

BaseTextEditor::~BaseTextEditor()
{
    delete m_widget;
    delete d;
}

TextDocument *BaseTextEditor::textDocument() const
{
    TextDocument *doc = editorWidget()->textDocument();
    QTC_CHECK(doc);
    return doc;
}

void BaseTextEditor::addContext(Id id)
{
    m_context.add(id);
}

IDocument *BaseTextEditor::document() const
{
    return textDocument();
}

QWidget *BaseTextEditor::toolBar()
{
    return nullptr;
}

Utils::StyledBarItemGroup *BaseTextEditor::toolBarItems()
{
    return editorWidget()->toolBarItems();
}

/*!
    Adds \a widget with the identifier \a id to the tool bar items of the
    editor at \a side. The user sees it as \a displayName when configuring
    the tool bar. The identifier must be unique among the items of all
    editors.

    Returns an action that shows or hides the widget. Deleting the action
    removes the widget and deletes it. Returns \nullptr and leaves \a widget
    to the caller if the editor already has an item with the identifier
    \a id.

    \sa removeExtraToolBarItem()
*/
QAction *TextEditorWidget::insertExtraToolBarWidget(Side side, const Key &id,
                                                    const QString &displayName, QWidget *widget)
{
    QTC_ASSERT(widget, return nullptr);
    auto action = new QAction(d.get());
    const Key before = side == Left ? d->m_leftToolBarItems.value(0, STRETCH_ID)
                                    : Key(EDITOR_TOOLS_ID);
    if (!d->addExtraToolBarItem(before, id, displayName, widget, action,
                                TextEditorWidgetPrivate::ActionOwnership::Owned)) {
        delete action;
        return nullptr;
    }
    if (side == Left)
        d->m_leftToolBarItems.prepend(id);
    return action;
}

/*!
    Adds a button for \a action with the identifier \a id to the tool bar
    items of the editor at \a side. The user sees it as \a displayName when
    configuring the tool bar. The identifier must be unique among the items
    of all editors.

    The button is shown while \a action is visible. Deleting the action
    removes the button.

    \sa removeExtraToolBarItem()
*/
void TextEditorWidget::insertExtraToolBarAction(Side side, const Key &id,
                                                const QString &displayName, QAction *action)
{
    QTC_ASSERT(action, return);
    auto button = new QToolButton;
    button->setDefaultAction(action);
    const Key before = side == Left ? d->m_leftToolBarItems.value(0, STRETCH_ID)
                                    : Key(EDITOR_TOOLS_ID);
    if (!d->addExtraToolBarItem(before, id, displayName, button, action,
                                TextEditorWidgetPrivate::ActionOwnership::External)) {
        delete button;
        return;
    }
    if (side == Left)
        d->m_leftToolBarItems.prepend(id);
}

/*!
    Removes the item \a id that was added with insertExtraToolBarWidget() or
    insertExtraToolBarAction() and deletes its widget.
*/
void TextEditorWidget::removeExtraToolBarItem(const Key &id)
{
    d->removeExtraToolBarItem(id);
}

void TextEditorWidget::setToolbarOutline(QWidget *widget)
{
    if (d->m_toolbarOutline == widget)
        return;
    d->removeExtraToolBarItem(OUTLINE_ID);
    d->m_toolbarOutline = nullptr;
    if (widget) {
        auto action = new QAction(d.get());
        if (d->addExtraToolBarItem(d->m_toolBarItems->itemIds().value(0), OUTLINE_ID,
                                   Tr::tr("Outline"), widget, action,
                                   TextEditorWidgetPrivate::ActionOwnership::Owned)) {
            d->m_toolbarOutline = widget;
        } else {
            delete action;
        }
    }
    emit toolbarOutlineChanged(d->m_toolbarOutline);
}

const QWidget *TextEditorWidget::toolbarOutlineWidget()
{
    return d->m_toolbarOutline;
}

void TextEditorWidget::keepAutoCompletionHighlight(bool keepHighlight)
{
    d->m_keepAutoCompletionHighlight = keepHighlight;
}

void TextEditorWidget::setAutoCompleteSkipPosition(const QTextCursor &cursor)
{
    QTextCursor tc = cursor;
    // Create a selection of the next character but keep the current position, otherwise
    // the cursor would be removed from the list of automatically inserted text positions
    tc.movePosition(QTextCursor::NextCharacter);
    tc.movePosition(QTextCursor::PreviousCharacter, QTextCursor::KeepAnchor);
    d->autocompleterHighlight(tc);
}

int BaseTextEditor::currentLine() const
{
    return editorWidget()->textCursor().blockNumber() + 1;
}

int BaseTextEditor::currentColumn() const
{
    return editorWidget()->textCursor().positionInBlock() + 1;
}

void BaseTextEditor::gotoLine(int line, int column, bool centerLine)
{
    editorWidget()->gotoLine(line, column, centerLine);
}

int BaseTextEditor::columnCount() const
{
    return editorWidget()->columnCount();
}

int BaseTextEditor::rowCount() const
{
    return editorWidget()->rowCount();
}

int BaseTextEditor::position() const
{
    return editorWidget()->position();
}

void BaseTextEditor::convertPosition(int pos, int *line, int *column) const
{
    editorWidget()->convertPosition(pos, line, column);
}

QString BaseTextEditor::selectedText() const
{
    return editorWidget()->selectedText();
}

void BaseTextEditor::remove(int length)
{
    editorWidget()->remove(length);
}

void TextEditorWidget::remove(int length)
{
    QTextCursor tc = textCursor();
    tc.setPosition(tc.position() + length, QTextCursor::KeepAnchor);
    tc.removeSelectedText();
}

void BaseTextEditor::insert(const QString &string)
{
    editorWidget()->multiTextCursor().insertText(string);
}

void BaseTextEditor::replace(int length, const QString &string)
{
    editorWidget()->replace(length, string);
}

void TextEditorWidget::replace(int length, const QString &string)
{
    QTextCursor tc = textCursor();
    tc.setPosition(tc.position() + length, QTextCursor::KeepAnchor);
    tc.insertText(string);
}

void TextEditorWidget::replace(int pos, int length, const QString &string)
{
    if (length == string.size()) {
        bool different = false;
        for (int i = 0; !different && i < length; ++i)
            different = document()->characterAt(pos + i) != string.at(i);
        if (!different)
            return;
    }

    QTextCursor tc = textCursor();
    tc.setPosition(pos);
    tc.setPosition(pos + length, QTextCursor::KeepAnchor);
    tc.insertText(string);
}

void BaseTextEditor::setCursorPosition(int pos)
{
    editorWidget()->setCursorPosition(pos);
}

void TextEditorWidget::setCursorPosition(int pos)
{
    QTextCursor tc = textCursor();
    tc.setPosition(pos);
    setTextCursor(tc);
}

/*!
    Returns the items that the editor adds to the tool bar above it.

    \sa toolBarWidget()
*/
Utils::StyledBarItemGroup *TextEditorWidget::toolBarItems() const
{
    return d->m_toolBarItems;
}

/*!
    Returns a tool bar showing the toolBarItems(), for editors that are not
    shown in an editor view. Creating it takes the items from any other bar.
*/
QWidget *TextEditorWidget::toolBarWidget() const
{
    if (!d->m_toolBarWidget) {
        d->m_toolBarWidget = new Utils::StyledBar;
        d->m_toolBarWidget->setItemGroup(d->m_toolBarItems);
        d->m_toolBarWidget->setSettingsKey("TextEditor/ToolBar");
    }
    return d->m_toolBarWidget;
}

QToolBar *TextEditorWidget::toolBar() const
{
    return d->m_toolBar;
}

void BaseTextEditor::select(int toPos)
{
    QTextCursor tc = editorWidget()->textCursor();
    tc.setPosition(toPos, QTextCursor::KeepAnchor);
    editorWidget()->setTextCursor(tc);
}

void BaseTextEditor::saveCurrentStateForNavigationHistory()
{
    d->m_savedNavigationState = saveState();
}

void BaseTextEditor::addSavedStateToNavigationHistory()
{
    if (EditorManager::currentEditor() == this)
        EditorManager::addCurrentPositionToNavigationHistory(d->m_savedNavigationState);
}

void BaseTextEditor::addCurrentStateToNavigationHistory()
{
    if (EditorManager::currentEditor() == this)
        EditorManager::addCurrentPositionToNavigationHistory();
}

void TextEditorWidgetPrivate::updateCursorPosition()
{
    m_contextHelpItem = HelpItem();
    if (!q->textCursor().block().isVisible())
        q->ensureCursorVisible();
}

void TextEditorWidget::contextHelpItem(const IContext::HelpCallback &callback)
{
    if (!d->m_contextHelpItem.isEmpty()) {
        callback(d->m_contextHelpItem);
        return;
    }
    const QString fallbackWordUnderCursor = Text::wordUnderCursor(textCursor());
    const auto hoverHandlerCallback = [fallbackWordUnderCursor, callback](
            TextEditorWidget *widget, BaseHoverHandler *handler, int position) {
        handler->contextHelpId(widget, position,
                               [fallbackWordUnderCursor, callback](const HelpItem &item) {
            if (item.isEmpty())
                callback(fallbackWordUnderCursor);
            else
                callback(item);
        });

    };
    const auto fallback = [callback, fallbackWordUnderCursor](TextEditorWidget *) {
        callback(fallbackWordUnderCursor);
    };

    d->m_hoverHandlerRunner.startChecking(textCursor(), hoverHandlerCallback, fallback);
}

void TextEditorWidget::setContextHelpItem(const HelpItem &item)
{
    d->m_contextHelpItem = item;
}

RefactorMarkers TextEditorWidget::refactorMarkers() const
{
    return d->m_refactorOverlay.markers();
}

void TextEditorWidget::setRefactorMarkers(const RefactorMarkers &markers)
{
    const QList<RefactorMarker> oldMarkers = d->m_refactorOverlay.markers();
    for (const RefactorMarker &marker : oldMarkers)
        emit requestBlockUpdate(marker.cursor.block());
    d->m_refactorOverlay.setMarkers(markers);
    for (const RefactorMarker &marker : markers)
        emit requestBlockUpdate(marker.cursor.block());
}

void TextEditorWidget::setRefactorMarkers(const RefactorMarkers &newMarkers, const Id &type)
{
    RefactorMarkers markers = d->m_refactorOverlay.markers();
    auto first = std::partition(markers.begin(),
                                markers.end(),
                                [type](const RefactorMarker &marker) {
                                    return marker.type == type;
                                });

    for (auto it = markers.begin(); it != first; ++it)
        emit requestBlockUpdate(it->cursor.block());
    markers.erase(markers.begin(), first);
    markers.append(newMarkers);
    d->m_refactorOverlay.setMarkers(markers);
    for (const RefactorMarker &marker : newMarkers)
        emit requestBlockUpdate(marker.cursor.block());
}

void TextEditorWidget::clearRefactorMarkers(const Id &type)
{
    RefactorMarkers markers = d->m_refactorOverlay.markers();
    for (auto it = markers.begin(); it != markers.end();) {
        if (it->type == type) {
            emit requestBlockUpdate(it->cursor.block());
            it = markers.erase(it);
        } else {
            ++it;
        }
    }
    d->m_refactorOverlay.setMarkers(markers);
}

bool TextEditorWidget::inFindScope(const QTextCursor &cursor) const
{
    return d->m_find->inScope(cursor);
}

void TextEditorWidget::updateVisualWrapColumn()
{
    auto calcMargin = [this] {
        const auto &ms = d->m_marginSettings;

        if (!ms.m_showMargin) {
            return 0;
        }
        if (ms.m_useIndenter) {
            if (auto margin = d->m_document->indenter()->margin()) {
                return *margin;
            }
        }
        return ms.m_marginColumn;
    };
    setVisibleWrapColumn(calcMargin());
}

void TextEditorWidgetPrivate::updateTabStops()
{
    // Although the tab stop is stored as qreal the API from PlainTextEdit only allows it
    // to be set as an int. A work around is to access directly the QTextOption.
    QTextOption option = q->document()->defaultTextOption();
    option.setTabStopDistance(tabStopDistance());
    q->document()->setDefaultTextOption(option);
    if (TextSuggestion *suggestion = TextBlockUserData::suggestion(m_suggestionBlock)) {
        QTextOption option = suggestion->replacementDocument()->defaultTextOption();
        option.setTabStopDistance(option.tabStopDistance());
        suggestion->replacementDocument()->setDefaultTextOption(option);
    }
}

void TextEditorWidgetPrivate::applyTabSettings()
{
    updateTabStops();
    m_autoCompleter->setTabSettings(m_document->tabSettings());
    emit q->tabSettingsChanged();
}

int TextEditorWidget::columnCount() const
{
    return int(viewport()->rect().width() / d->charWidth());
}

int TextEditorWidget::rowCount() const
{
    int height = viewport()->rect().height();
    int lineCount = 0;
    QTextBlock block = firstVisibleBlock();
    while (block.isValid()) {
        height -= blockBoundingRect(block).height();
        QTextLayout *blockLayout = editorLayout()->blockLayout(block);
        if (height < 0) {
            const int blockLineCount = blockLayout->lineCount();
            for (int i = 0; i < blockLineCount; ++i) {
                ++lineCount;
                const QTextLine line = blockLayout->lineAt(i);
                height += line.rect().height();
                if (height >= 0)
                    break;
            }
            return lineCount;
        }
        lineCount += blockLayout->lineCount();
        block = block.next();
    }
    return lineCount;
}

/**
  Helper function to transform a selected text. If nothing is selected at the moment
  the word under the cursor is used.
  The type of the transformation is determined by the function pointer given.

  @param method     pointer to the QString function to use for the transformation

  @see uppercaseSelection, lowercaseSelection
*/
void TextEditorWidgetPrivate::transformSelection(TransformationMethod method)
{
    MultiTextCursor cursor = m_cursors;
    cursor.beginEditBlock();
    for (QTextCursor &c : cursor) {
        int pos = c.position();
        int anchor = c.anchor();

        if (!c.hasSelection() && !m_cursors.hasMultipleCursors()) {
            // if nothing is selected, select the word under the cursor
            c.select(QTextCursor::WordUnderCursor);
        }

        QString text = c.selectedText();
        QString transformedText = method(text);

        if (transformedText == text)
            continue;

        c.insertText(transformedText);

        // (re)select the changed text
        // Note: this assumes the transformation did not change the length,
        c.setPosition(anchor);
        c.setPosition(pos, QTextCursor::KeepAnchor);
    }
    cursor.endEditBlock();
    q->setMultiTextCursor(cursor);
}

void TextEditorWidget::inSnippetMode(bool *active)
{
    *active = d->m_snippetOverlay.isVisible();
}

void TextEditorWidget::inInlineRename(bool *active)
{
    *active = false;
}

QTextBlock TextEditorWidget::blockForVisibleRow(int row) const
{
    const int count = rowCount();
    if (row < 0 && row >= count)
        return QTextBlock();

    QTextBlock block = firstVisibleBlock();
    for (int i = 0; i < count;) {
        if (!block.isValid() || i >= row)
            return block;

        i += editorLayout()->blockLineCount(block);
        block = d->nextVisibleBlock(block);
    }
    return QTextBlock();

}

QTextBlock TextEditorWidget::blockForVerticalOffset(int offset) const
{
    QTextBlock block = firstVisibleBlock();
    while (block.isValid()) {
        offset -= blockBoundingRect(block).height();
        if (offset < 0)
            return block;
        block = block.next();
    }
    return block;
}

void TextEditorWidget::invokeAssist(AssistKind kind, IAssistProvider *provider)
{
    if (multiTextCursor().hasMultipleCursors())
        return;

    if (kind == QuickFix && d->m_snippetOverlay.isVisible())
        d->m_snippetOverlay.accept();

    bool previousMode = overwriteMode();
    setOverwriteMode(false);
    ensureCursorVisible();
    d->m_codeAssistant.invoke(kind, provider);
    setOverwriteMode(previousMode);
}

void TextEditorWidget::setCompletionTriggerOverride(CompletionTrigger trigger)
{
    d->m_codeAssistant.setCompletionTriggerOverride(trigger);
}

std::unique_ptr<AssistInterface> TextEditorWidget::createAssistInterface(AssistKind kind,
                                                                         AssistReason reason) const
{
    Q_UNUSED(kind)
    return std::make_unique<AssistInterface>(textCursor(), d->m_document->filePath(), reason);
}

QString TextEditorWidget::foldReplacementText(const QTextBlock &) const
{
    return QLatin1String("...");
}

/*!
    Returns the position in the document of the opening brace of the scope that ends
    at the closing brace or bracket at \a bracePosition in \a endBlock, or -1 if it
    does not end one.

    The closing braces and brackets in a line are only scope ends if they are the only
    code in it, apart from what can follow the end of a scope, like the \c {);} of a call
    with a trailing lambda. If there are several, the annotation shows the label of the
    last one for which this function returns a start. It is called for the others only
    if the ones after them end no scope, or when the mouse hovers over them.

    The default implementation matches a closing brace with the parentheses the
    highlighter stored. Editors that know where the scopes of their language end
    reimplement it.
*/
int TextEditorWidget::scopeStartPosition(const QTextBlock &endBlock, int bracePosition) const
{
    if (endBlock.text().at(bracePosition) != '}')
        return -1;
    QTextCursor cursor(endBlock);
    cursor.setPosition(endBlock.position() + bracePosition + 1);
    if (TextBlockUserData::checkClosedParenthesis(&cursor, '}') != TextBlockUserData::Match)
        return -1;
    return cursor.position();
}

/*!
    Returns the label shown next to a closing brace that is the only code in its line,
    apart from other closing braces.

    \a openBlock contains the matching opening brace at position \a openBracePosition
    in the block. An empty string shows no label.

    The default implementation returns the code in front of the opening brace, or the
    previous line of code if the brace starts its line, joined with the lines of a
    parameter list, condition or capture list that continues over several lines. It
    counts the parentheses and brackets in comments and literals, too, so editors that
    know the syntax of their language reimplement it.
*/
QString TextEditorWidget::scopeLabelText(const QTextBlock &openBlock, int openBracePosition) const
{
    static const int maximumHeaderLines = 8;

    // "} else {" closes one scope and opens the next.
    const auto withoutClosingBraces = [](QString text) {
        text = text.trimmed();
        while (text.startsWith('}'))
            text.remove(0, 1);
        return text.trimmed();
    };
    const auto unclosed = [](const QString &text, QChar open, QChar close) {
        return text.count(open) - text.count(close);
    };

    QString label = withoutClosingBraces(openBlock.text().left(openBracePosition));

    QTextBlock block = openBlock;
    while (label.isEmpty() && (block = block.previous()).isValid())
        label = block.text().trimmed();

    // A line that ends the scope of a sibling, like "}," in a list, is no header.
    if (label.startsWith('}') && !hasLetterOrDigit(withoutClosingBraces(label)))
        return {};

    // A label that closes more parentheses or brackets than it opens continues the lines in
    // front of it, and so does a condition that continues over several lines. Lines that
    // end with a comma are only part of the header once they turn out to be in an open call
    // or capture list, as siblings in a list end with one, too. The label itself does not
    // tell, as it can open a call of its own.
    QString pending;
    for (int i = 0; i < maximumHeaderLines && (block = block.previous()).isValid(); ++i) {
        const QString previous = block.text().trimmed();
        const QString lines = previous + ' ' + pending;
        if (unclosed(label, '(', ')') < 0 || unclosed(label, '[', ']') < 0
            || previous.endsWith('(') || previous.endsWith("&&") || previous.endsWith("||")
            || label.startsWith("&&") || label.startsWith("||")
            || (previous.endsWith(',')
                && (unclosed(lines, '(', ')') > 0 || unclosed(lines, '[', ']') > 0))) {
            label = lines + label;
            pending.clear();
        } else if (previous.endsWith(',')) {
            pending = lines;
        } else {
            break;
        }
    }
    return withoutClosingBraces(label).simplified();
}

/*!
    Returns the block that starts the conditional preprocessor block that
    \a endBlock ends, or an invalid block if \a endBlock does not end one or the
    language has no such blocks. It is labeled with the text of that block.
*/
QTextBlock TextEditorWidget::conditionalStartBlock(const QTextBlock &endBlock) const
{
    Q_UNUSED(endBlock)
    return {};
}

QByteArray BaseTextEditor::saveState() const
{
    return editorWidget()->saveState();
}

void BaseTextEditor::restoreState(const QByteArray &state)
{
    editorWidget()->restoreState(state);
}

BaseTextEditor *BaseTextEditor::currentTextEditor()
{
    return qobject_cast<BaseTextEditor *>(EditorManager::currentEditor());
}

QList<BaseTextEditor *> BaseTextEditor::openedTextEditors()
{
    return qobject_container_cast<BaseTextEditor *>(DocumentModel::editorsForOpenedDocuments());
}

QList<BaseTextEditor *> BaseTextEditor::textEditorsForDocument(TextDocument *doc)
{
    return qobject_container_cast<BaseTextEditor *>(DocumentModel::editorsForDocument(doc));
}

QList<BaseTextEditor *> BaseTextEditor::textEditorsForFilePath(const FilePath &path)
{
    return qobject_container_cast<BaseTextEditor *>(DocumentModel::editorsForFilePath(path));
}

TextEditorWidget *BaseTextEditor::editorWidget() const
{
    auto textEditorWidget = TextEditorWidget::fromEditor(this);
    QTC_CHECK(textEditorWidget);
    return textEditorWidget;
}

void BaseTextEditor::setTextCursor(const QTextCursor &cursor)
{
    editorWidget()->setTextCursor(cursor);
}

QTextCursor BaseTextEditor::textCursor() const
{
    return editorWidget()->textCursor();
}

QChar BaseTextEditor::characterAt(int pos) const
{
    return textDocument()->characterAt(pos);
}

QString BaseTextEditor::textAt(int from, int to) const
{
    return textDocument()->textAt(from, to);
}

QChar TextEditorWidget::characterAt(int pos) const
{
    return textDocument()->characterAt(pos);
}

QString TextEditorWidget::textAt(int from, int to) const
{
    return textDocument()->textAt(from, to);
}

void TextEditorWidget::configureGenericHighlighter()
{
    const HighlighterHelper::Definitions definitions = HighlighterHelper::definitionsForDocument(textDocument());
    d->configureGenericHighlighter(definitions.isEmpty() ? HighlighterHelper::Definition()
                                                         : definitions.first());
    d->updateSyntaxInfoBar(definitions, textDocument()->filePath().fileName());
}

void TextEditorWidget::configureGenericHighlighter(const Utils::MimeType &mimeType)
{
    const HighlighterHelper::Definitions definitions = HighlighterHelper::definitionsForMimeType(mimeType.name());
    d->configureGenericHighlighter(definitions.isEmpty() ? HighlighterHelper::Definition()
                                                         : definitions.first());
    d->removeSyntaxInfoBar();
}

Result<> TextEditorWidget::configureGenericHighlighter(const QString &definitionName)
{
    const HighlighterHelper::Definition definition = TextEditor::HighlighterHelper::definitionForName(definitionName);
    if (!definition.isValid())
        return make_unexpected(Tr::tr("Could not find definition."));

    d->configureGenericHighlighter(definition);
    d->removeSyntaxInfoBar();
    return {};
}

int TextEditorWidget::blockNumberForVisibleRow(int row) const
{
    QTextBlock block = blockForVisibleRow(row);
    return block.isValid() ? block.blockNumber() : -1;
}

int TextEditorWidget::firstVisibleBlockNumber() const
{
    return blockNumberForVisibleRow(0);
}

int TextEditorWidget::lastVisibleBlockNumber() const
{
    QTextBlock block = blockForVerticalOffset(viewport()->height() - 1);
    if (!block.isValid()) {
        block = document()->lastBlock();
        while (block.isValid() && !block.isVisible())
            block = block.previous();
    }
    return block.isValid() ? block.blockNumber() : -1;
}

int TextEditorWidget::centerVisibleBlockNumber() const
{
    QTextBlock block = blockForVerticalOffset(viewport()->height() / 2);
    if (!block.isValid())
        block.previous();
    return block.isValid() ? block.blockNumber() : -1;
}

HighlightScrollBarController *TextEditorWidget::highlightScrollBarController() const
{
    return d->m_highlightScrollBarController;
}

MinimapController *TextEditorWidget::minimapController() const
{
    return d->m_minimapController;
}

void TextEditorWidget::setMinimapVisible(bool visible)
{
    if (d->m_minimapVisible == visible)
        return;
    d->m_minimapVisible = visible;
    d->setupScrollBar();
}

bool TextEditorWidget::minimapVisible() const
{
    return d->m_minimapVisible.value_or(d->m_displaySettings.m_displayMinimap);
}

// The remnants of PlainTextEditor.
void TextEditorWidget::setupGenericHighlighter()
{
    setLineSeparatorsAllowed(true);

    connect(textDocument(), &IDocument::filePathChanged,
            d.get(), &TextEditorWidgetPrivate::reconfigure);
    connect(textDocument(), &IDocument::mimeTypeChanged, this, [this] {
        configureGenericHighlighter();
    });
}

//
// TextEditorLinkLabel
//
TextEditorLinkLabel::TextEditorLinkLabel(QWidget *parent)
    : Utils::ElidingLabel(parent)
{
    setElideMode(Qt::ElideMiddle);
}

void TextEditorLinkLabel::setLink(Utils::Link link)
{
    m_link = link;
}

Utils::Link TextEditorLinkLabel::link() const
{
    return m_link;
}

void TextEditorLinkLabel::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        m_dragStartPosition = event->pos();
}

void TextEditorLinkLabel::mouseMoveEvent(QMouseEvent *event)
{
    if (!(event->buttons() & Qt::LeftButton))
        return;
    if ((event->pos() - m_dragStartPosition).manhattanLength() < QApplication::startDragDistance())
        return;

    auto data = new DropMimeData;
    data->addFile(m_link.targetFilePath, m_link.target.line, m_link.target.column);
    auto drag = new QDrag(this);
    drag->setMimeData(data);
    drag->exec(Qt::CopyAction);
}

void TextEditorLinkLabel::mouseReleaseEvent(QMouseEvent *event)
{
    Q_UNUSED(event)
    if (!m_link.hasValidTarget())
        return;

    EditorManager::openEditorAt(m_link);
}

//
// BaseTextEditorFactory
//

namespace Internal {

class TextEditorFactoryPrivate
{
public:
    TextEditorFactoryPrivate(TextEditorFactory *parent)
        : q(parent)
        , m_widgetCreator([]() { return new TextEditorWidget; })
    {}

    BaseTextEditor *duplicateTextEditor(BaseTextEditor *other)
    {
        BaseTextEditor *editor = createEditorHelper(other->editorWidget()->textDocumentPtr());
        editor->editorWidget()->finalizeInitializationAfterDuplication(other->editorWidget());
        return editor;
    }

    BaseTextEditor *createEditorHelper(const TextDocumentPtr &doc);

    TextEditorFactory *q;
    TextEditorFactory::DocumentCreator m_documentCreator;
    TextEditorFactory::EditorWidgetCreator m_widgetCreator;
    TextEditorFactory::EditorCreator m_editorCreator;
    TextEditorFactory::AutoCompleterCreator m_autoCompleterCreator;
    TextEditorFactory::IndenterCreator m_indenterCreator;
    TextEditorFactory::SyntaxHighLighterCreator m_syntaxHighlighterCreator;
    CommentDefinition m_commentDefinition;
    QList<BaseHoverHandler *> m_hoverHandlers; // not owned
    std::unique_ptr<CompletionAssistProvider> m_completionAssistProvider; // owned
    int m_optionalActionMask = 0;
    bool m_useGenericHighlighter = false;
    bool m_duplicatedSupported = true;
    bool m_codeFoldingSupported = false;
    bool m_paranthesesMatchinEnabled = false;
    bool m_marksVisible = true;
};

} /// namespace Internal

TextEditorFactory::TextEditorFactory()
    : d(new TextEditorFactoryPrivate(this))
{
    setEditorCreator([]() { return new BaseTextEditor; });
    addHoverHandler(&suggestionHoverHandler());
}

TextEditorFactory::~TextEditorFactory()
{
    delete d;
}

void TextEditorFactory::setDocumentCreator(const DocumentCreator &creator)
{
    d->m_documentCreator = creator;
}

void TextEditorFactory::setEditorWidgetCreator(const EditorWidgetCreator &creator)
{
    d->m_widgetCreator = creator;
}

void TextEditorFactory::setEditorCreator(const EditorCreator &creator)
{
    d->m_editorCreator = creator;
    IEditorFactory::setEditorCreator([this] {
        static DocumentContentCompletionProvider basicSnippetProvider;
        TextDocumentPtr doc(d->m_documentCreator());

        if (d->m_indenterCreator)
            doc->setIndenter(d->m_indenterCreator(doc->document()));

        if (d->m_syntaxHighlighterCreator)
            doc->resetSyntaxHighlighter(d->m_syntaxHighlighterCreator);

        doc->setCompletionAssistProvider(d->m_completionAssistProvider
                                             ? d->m_completionAssistProvider.get()
                                             : &basicSnippetProvider);

        return d->createEditorHelper(doc);
    });
}

void TextEditorFactory::setIndenterCreator(const IndenterCreator &creator)
{
    d->m_indenterCreator = creator;
}

void TextEditorFactory::setSyntaxHighlighterCreator(const SyntaxHighLighterCreator &creator)
{
    d->m_syntaxHighlighterCreator = creator;
}

void TextEditorFactory::setUseGenericHighlighter(bool enabled)
{
    d->m_useGenericHighlighter = enabled;
}

void TextEditorFactory::setAutoCompleterCreator(const AutoCompleterCreator &creator)
{
    d->m_autoCompleterCreator = creator;
}

void TextEditorFactory::setOptionalActionMask(int optionalActions)
{
    d->m_optionalActionMask = optionalActions;
}

void TextEditorFactory::addHoverHandler(BaseHoverHandler *handler)
{
    d->m_hoverHandlers.append(handler);
}

void TextEditorFactory::setCompletionAssistProvider(CompletionAssistProvider *provider)
{
    d->m_completionAssistProvider.reset(provider);
}

void TextEditorFactory::setCommentDefinition(CommentDefinition definition)
{
    d->m_commentDefinition = definition;
}

void TextEditorFactory::setDuplicatedSupported(bool on)
{
    d->m_duplicatedSupported = on;
}

void TextEditorFactory::setMarksVisible(bool on)
{
    d->m_marksVisible = on;
}

void TextEditorFactory::setCodeFoldingSupported(bool on)
{
    d->m_codeFoldingSupported = on;
}

void TextEditorFactory::setParenthesesMatchingEnabled(bool on)
{
    d->m_paranthesesMatchinEnabled = on;
}

BaseTextEditor *TextEditorFactoryPrivate::createEditorHelper(const TextDocumentPtr &document)
{
    QWidget *widget = m_widgetCreator();
    TextEditorWidget *textEditorWidget = Aggregation::query<TextEditorWidget>(widget);
    QTC_ASSERT(textEditorWidget, return nullptr);
    textEditorWidget->setMarksVisible(m_marksVisible);
    textEditorWidget->setParenthesesMatchingEnabled(m_paranthesesMatchinEnabled);
    textEditorWidget->setCodeFoldingSupported(m_codeFoldingSupported);
    textEditorWidget->setOptionalActions(m_optionalActionMask);

    BaseTextEditor *editor = m_editorCreator();
    editor->setDuplicateSupported(m_duplicatedSupported);
    editor->addContext(q->id());
    editor->d->m_origin = this;

    editor->m_widget = widget;

    // Needs to go before setTextDocument as this copies the current settings.
    if (m_autoCompleterCreator)
        textEditorWidget->setAutoCompleter(m_autoCompleterCreator());

    textEditorWidget->setTextDocument(document);
    textEditorWidget->autoCompleter()->setTabSettings(document->tabSettings());
    textEditorWidget->d->m_hoverHandlers = m_hoverHandlers;

    textEditorWidget->d->m_commentDefinition = m_commentDefinition;
    textEditorWidget->d->m_commentDefinition.isAfterWhitespace
        = document->typingSettings().m_commentPosition != TypingSettingsData::StartOfLine;

    QObject::connect(textEditorWidget,
                     &TextEditorWidget::activateEditor,
                     textEditorWidget,
                     [editor](EditorManager::OpenEditorFlags flags) {
                         EditorManager::activateEditor(editor, flags);
                     });
    QObject::connect(
        textEditorWidget,
        &TextEditorWidget::saveCurrentStateForNavigationHistory,
        editor,
        &BaseTextEditor::saveCurrentStateForNavigationHistory);
    QObject::connect(
        textEditorWidget,
        &TextEditorWidget::addSavedStateToNavigationHistory,
        editor,
        &BaseTextEditor::addSavedStateToNavigationHistory);
    QObject::connect(
        textEditorWidget,
        &TextEditorWidget::addCurrentStateToNavigationHistory,
        editor,
        &BaseTextEditor::addCurrentStateToNavigationHistory);

    if (m_useGenericHighlighter)
        textEditorWidget->setupGenericHighlighter();
    textEditorWidget->finalizeInitialization();

    // Toolbar: Actions to show minimized info bars
    document->minimizableInfoBars()->createShowInfoBarActions(
        [textEditorWidget](const Id &id, const QString &displayName, QWidget *w) {
            return textEditorWidget->insertExtraToolBarWidget(TextEditorWidget::Left,
                                                              Key("TextEditor.InfoBar." + id.name()),
                                                              displayName, w);
        });

    editor->finalizeInitialization();
    return editor;
}

BaseTextEditor *BaseTextEditor::duplicate()
{
    // Use new standard setup if that's available.
    if (d->m_origin) {
        BaseTextEditor *dup = d->m_origin->duplicateTextEditor(this);
        emit editorDuplicated(dup);
        return dup;
    }

    // If neither is sufficient, you need to implement 'YourEditor::duplicate'.
    QTC_CHECK(false);
    return nullptr;
}

} // namespace TextEditor

#include "texteditor.moc"
