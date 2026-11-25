// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "acpmessageview.h"

#include "acpclienttr.h"
#include "acpelicitationhandler.h"
#include "acpsettings.h"
#include "chatfontscale.h"
#include "collapsibleframe.h"
#include "contextitem.h"
#include "sessionpickerwidget.h"
#include "toolcalldetailwidget.h"

#include <coreplugin/coreconstants.h>
#include <coreplugin/coreicons.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/find/ifindsupport.h>
#include <coreplugin/icore.h>

#include <utils/aggregate.h>
#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/elidinglabel.h>
#include <utils/fsengine/fileiconprovider.h>
#include <utils/mimeutils.h>
#include <utils/infolabel.h>
#include <utils/layoutbuilder.h>
#include <utils/markdownbrowser.h>
#include <utils/progressindicator.h>
#include <utils/qtcassert.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stylehelper.h>
#include <utils/theme/theme.h>
#include <utils/utilsicons.h>

#include <algorithm>
#include <cmath>
#include <limits>

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMouseEvent>
#include <QtMath>
#include <QPushButton>
#include <QResizeEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QScrollBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextDocument>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <QElapsedTimer>

using namespace Acp::V2;
using namespace Utils::StyleHelper::SpacingTokens;

namespace AcpClient::Internal {

static void applyChatStatsFormat(QLabel *label);

// ---------------------------------------------------------------------------
// AvatarWidget — circular avatar for agent messages
// ---------------------------------------------------------------------------

class AvatarWidget : public QWidget
{
public:
    explicit AvatarWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(28, 28);
    }

    void setIcon(const QIcon &icon) { m_icon = icon; update(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(2, 2, -2, -2);

        if (!m_icon.isNull()) {
            m_icon.paint(&p, r.toAlignedRect());
        } else {
            QRadialGradient gradient(r.center(), r.width() / 2.0);
            gradient.setColorAt(0, QColor(0x5e, 0xea, 0x8d));
            gradient.setColorAt(0.6, QColor(0x22, 0xc5, 0x5e));
            gradient.setColorAt(1.0, QColor(0x16, 0xa3, 0x4a));
            p.setBrush(gradient);
            p.setPen(Qt::NoPen);
            p.drawEllipse(r);
        }
    }

private:
    QIcon m_icon;
};

// ---------------------------------------------------------------------------
// UserMessageWidget — bubble for user messages, plain text via QLabel
// ---------------------------------------------------------------------------

class UserMessageWidget : public QFrame
{
public:
    explicit UserMessageWidget(QWidget *parent = nullptr)
        : QFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(PrimitiveL, PrimitiveM, PrimitiveL, PrimitiveM);
        layout->setSpacing(0);

        m_label = new QLabel(this);
        m_label->setObjectName("userMessageText");
        m_label->setTextFormat(Qt::PlainText);
        m_label->setWordWrap(true);
        m_label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        m_label->setMinimumWidth(1);
        QPalette pal = m_label->palette();
        pal.setColor(QPalette::WindowText,
                     Utils::creatorColor(Utils::Theme::Token_Text_Default));
        m_label->setPalette(pal);
        layout->addWidget(m_label);
    }

    void setText(const QString &text)
    {
        m_label->setText(text);
        updateGeometry();
    }

    void appendText(const QString &text) { setText(m_label->text() + text); }

    // The context of the prompt is shown as chips above its text, like in the input.
    void addAttachment(const UserMessageAttachment &attachment)
    {
        if (!m_chipRow) {
            m_chipRow = new QWidget(this);
            m_chipRow->setObjectName("userMessageContextChips");
            Layouting::Flow{}.attachTo(m_chipRow);
            m_chipRow->layout()->setContentsMargins(0, 0, 0, 0);
            m_chipRow->layout()->setSpacing(GapHS);
            auto box = static_cast<QVBoxLayout *>(layout());
            box->insertWidget(0, m_chipRow);
            box->insertSpacing(1, GapVXs);
        }
        auto chip = new ContextItem(attachment.title, chipIcon(attachment), m_chipRow, true,
                                    chipIconSize);
        chip->setObjectName("userMessageContextChip");
        chip->setRemovable(false);
        switch (attachment.kind) {
        case UserMessageAttachment::Text: {
            chip->setToolTip(attachment.text.left(maxToolTipChars));
            const QString title = attachment.title;
            const QByteArray contents = attachment.text.toUtf8();
            // Clicking again shows the scratch editor that is open already.
            const QString uniqueId = QUuid::createUuid().toString();
            connect(chip, &ContextItem::clicked, chip, [title, contents, uniqueId] {
                // Without an editor, the title picks one, and a title without
                // a known extension would get the binary editor.
                QString titlePattern = title;
                Core::IEditor *editor = Core::EditorManager::openEditorWithContents(
                    Core::Constants::K_DEFAULT_TEXT_EDITOR_ID, &titlePattern, contents, uniqueId);
                // Highlights the text when its content tells what it is, such as code.
                const Utils::MimeType mimeType = Utils::mimeTypeForData(contents);
                if (editor && mimeType.inherits("text/plain")
                    && !mimeType.matchesName("text/plain")) {
                    editor->document()->setMimeType(mimeType.name());
                }
            });
            break;
        }
        case UserMessageAttachment::Image:
            chip->setPreviewImage(attachment.image);
            chip->setCursor(Qt::ArrowCursor);
            break;
        case UserMessageAttachment::File:
            if (attachment.filePath.isEmpty()) {
                chip->setCursor(Qt::ArrowCursor);
                break;
            }
            chip->setToolTip(attachment.filePath.toUserOutput());
            connect(chip, &ContextItem::clicked, chip, [filePath = attachment.filePath] {
                Core::EditorManager::openEditor(filePath);
            });
            break;
        }
        m_chipRow->layout()->addWidget(chip);
        m_chips.append(chip);
        updateGeometry();
    }

    QSize sizeHint() const override
    {
        const QFontMetrics fm = m_label->fontMetrics();
        const QMargins lm = layout()->contentsMargins();
        const QMargins cm = m_label->contentsMargins();
        int maxLineWidth = 0;
        for (const QString &line : m_label->text().split(QLatin1Char('\n')))
            maxLineWidth = qMax(maxLineWidth, fm.horizontalAdvance(line));
        int w = maxLineWidth + lm.left() + lm.right() + cm.left() + cm.right();
        int chipsWidth = 0;
        for (const ContextItem *chip : m_chips)
            chipsWidth += chip->sizeHint().width() + (chipsWidth > 0 ? GapHS : 0);
        w = qMax(w, chipsWidth + lm.left() + lm.right());
        return QSize(w, QFrame::sizeHint().height());
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor bg = Utils::creatorColor(Utils::Theme::Token_Foreground_Default);
        Utils::StyleHelper::drawCardBg(&p, rect(), bg, Qt::NoPen, chatRadius(RadiusS));
    }

private:
    static QIcon chipIcon(const UserMessageAttachment &attachment)
    {
        switch (attachment.kind) {
        case UserMessageAttachment::Text:
            return Core::Icons::MODE_EDIT_FLAT.icon();
        case UserMessageAttachment::Image:
            // Scaled for the highest DPI the chip may be rendered at.
            return QIcon(QPixmap::fromImage(attachment.image.scaled(
                chipIconSize * 2, chipIconSize * 2, Qt::KeepAspectRatio,
                Qt::SmoothTransformation)));
        case UserMessageAttachment::File:
            break;
        }
        return attachment.filePath.isEmpty() ? QIcon()
                                             : Utils::FileIconProvider::icon(attachment.filePath);
    }

    static constexpr int chipIconSize = 16;
    // The tooltip of a text chip only previews the text, the editor shows all of it.
    static constexpr int maxToolTipChars = 500;

    QLabel *m_label = nullptr;
    QWidget *m_chipRow = nullptr;
    QList<ContextItem *> m_chips;
};

// ---------------------------------------------------------------------------
// AgentMessageWidget — rendered via MarkdownBrowsers
// ---------------------------------------------------------------------------

// Shows prose in word-wrapping browsers and each code block in its own
// browser that scrolls horizontally instead of wrapping.
class AgentMessageWidget : public QWidget
{
public:
    explicit AgentMessageWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        m_layout = new QVBoxLayout(this);
        m_layout->setContentsMargins(0, 0, 0, 0);
        m_layout->setSpacing(0);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMinimumWidth(1);

        m_renderTimer = new QTimer(this);
        m_renderTimer->setSingleShot(true);
        m_renderTimer->setInterval(100);
        connect(m_renderTimer, &QTimer::timeout, this, &AgentMessageWidget::render);
    }

    void appendText(const QString &text)
    {
        m_rawText += text;
        m_renderTimer->start();
    }

    void flush()
    {
        if (m_renderTimer->isActive()) {
            m_renderTimer->stop();
            render();
        }
    }

private:
    struct SegmentView
    {
        MarkdownSegment segment;
        ChatMarkdownBrowser *browser = nullptr;
    };

    ChatMarkdownBrowser *createBrowser(bool isCode)
    {
        auto *browser = new ChatMarkdownBrowser(this);
        browser->setOpenExternalLinks(true);
        browser->setTextColor(Utils::creatorColor(Utils::Theme::Token_Text_Default));
        browser->setMinimumWidth(1);
        browser->setContentWidthHint(true);
        browser->setScrollHorizontally(isCode);
        return browser;
    }

    void render()
    {
        const QList<MarkdownSegment> segments = splitCodeBlocks(m_rawText);

        // Keep the leading views whose kind still matches; while streaming,
        // usually only the last segment changes.
        int i = 0;
        for (; i < segments.size() && i < m_views.size(); ++i) {
            SegmentView &view = m_views[i];
            if (view.segment.isCode != segments[i].isCode)
                break;
            if (view.segment.text != segments[i].text) {
                view.segment = segments[i];
                view.browser->setMarkdown(view.segment.text);
            }
        }
        while (m_views.size() > i)
            delete m_views.takeLast().browser;
        for (; i < segments.size(); ++i) {
            SegmentView view{segments[i], createBrowser(segments[i].isCode)};
            m_layout->addWidget(view.browser);
            view.browser->setMarkdown(view.segment.text);
            m_views.append(view);
        }
        updateGeometry();
    }

    QVBoxLayout *m_layout = nullptr;
    QTimer *m_renderTimer = nullptr;
    QString m_rawText;
    QList<SegmentView> m_views;
};

// ---------------------------------------------------------------------------
// ThoughtWidget
// ---------------------------------------------------------------------------

class ThoughtWidget : public CollapsibleFrame
{
public:
    explicit ThoughtWidget(const QString &text, QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsible(true);

        auto *header = new QLabel(QStringLiteral("<i>Thought</i>"), this);
        QPalette hpal = header->palette();
        hpal.setColor(QPalette::WindowText,
                      Utils::creatorColor(Utils::Theme::Token_Text_Subtle));
        setIndicatorColor(Utils::Theme::Token_Text_Subtle);
        header->setPalette(hpal);
        m_headerLayout->addWidget(header, 1);

        m_label = new QLabel(this);
        m_label->setWordWrap(true);
        m_label->setTextFormat(Qt::PlainText);
        m_label->setText(text);
        QPalette pal = m_label->palette();
        pal.setColor(QPalette::WindowText,
                     Utils::creatorColor(Utils::Theme::Token_Text_Subtle));
        m_label->setPalette(pal);
        QFont f = QApplication::font();
        f.setItalic(true);
        f.setPointSizeF(f.pointSizeF() * 0.9);
        setChatFont(m_label, f);
        m_bodyLayout->addWidget(m_label);
    }

    void appendText(const QString &text)
    {
        m_label->setText(m_label->text() + text);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);
        QPen pen(Utils::creatorColor(Utils::Theme::Token_Stroke_Subtle), 2, Qt::SolidLine);
        pen.setCapStyle(Qt::FlatCap);
        p.setPen(pen);
        p.drawLine(QPointF(1, 0), QPointF(1, height()));
    }

private:
    QLabel *m_label = nullptr;
};

// A browser that grows with its document instead of scrolling.
static void setupAutoHeightBrowser(Utils::MarkdownBrowser *browser)
{
    browser->setFrameShape(QFrame::NoFrame);
    browser->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    browser->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    browser->setMargins({0, 0, 0, 0});
    browser->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setupChatBrowser(browser);
    QObject::connect(browser->document()->documentLayout(),
                     &QAbstractTextDocumentLayout::documentSizeChanged,
                     browser, [browser] {
        const int h = qCeil(browser->document()->size().height())
                      + browser->contentsMargins().top()
                      + browser->contentsMargins().bottom();
        browser->setFixedHeight(qMax(h, browser->fontMetrics().height()));
    });
}

// ---------------------------------------------------------------------------
// TerminalDisplayWidget — read-only view of an agent-owned display terminal
// ---------------------------------------------------------------------------

class TerminalDisplayWidget : public CollapsibleFrame
{
public:
    explicit TerminalDisplayWidget(const QString &terminalId, QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsible(true);

        m_titleLabel = new Utils::ElidingLabel(Tr::tr("Terminal %1").arg(terminalId), this);
        m_titleLabel->setElideMode(Qt::ElideRight);
        m_headerLayout->addWidget(m_titleLabel, 1);

        m_cancelButton = new Utils::QtcButton(Tr::tr("Cancel"), Utils::QtcButton::SmallTertiary,
                                              this);
        m_cancelButton->setToolTip(Tr::tr("Cancel the command running in this terminal."));
        m_cancelButton->hide();
        m_headerLayout->addWidget(m_cancelButton);
        connect(m_cancelButton, &QAbstractButton::clicked, this, [this] {
            m_cancelRequested = true;
            updateCancelButton();
        });

        m_browser = new Utils::MarkdownBrowser(this);
        setupAutoHeightBrowser(m_browser);
        m_bodyLayout->addWidget(m_browser);
    }

    void setCommand(const QString &command)
    {
        m_titleLabel->setText(command);
    }

    void setOutput(const QByteArray &output)
    {
        m_output = output;
        renderOutput();
    }

    void appendOutput(const QByteArray &output)
    {
        m_output += output;
        renderOutput();
    }

    void setExited(const std::optional<int> &exitCode)
    {
        if (!m_exitLabel) {
            m_exitLabel = new QLabel(this);
            m_headerLayout->addWidget(m_exitLabel);
        }
        m_exitLabel->setText(exitCode ? Tr::tr("Exited (%1)").arg(*exitCode)
                                      : Tr::tr("Exited"));
        m_exited = true;
        updateCancelButton();
    }

    // Capabilities describe what the terminal supports right now, so a
    // cancellation that was asked for may be offered again by a later update.
    void setCancellable(bool cancellable)
    {
        m_cancellable = cancellable;
        m_cancelRequested = false;
        updateCancelButton();
    }

    void setSize(const std::optional<TerminalSize> &size)
    {
        m_titleLabel->setAdditionalToolTip(size ? Tr::tr("%1 columns, %2 rows")
                                                      .arg(size->cols())
                                                      .arg(size->rows())
                                                : QString());
        m_titleLabel->update();
    }

    QAbstractButton *cancelButton() const { return m_cancelButton; }

private:
    void renderOutput()
    {
        const QString text = QString::fromUtf8(m_output);
        // Terminal output is arbitrary, so the fence has to outrun the longest
        // backtick run in it.
        int longestRun = 0;
        int run = 0;
        for (const QChar c : text) {
            run = (c == QLatin1Char('`')) ? run + 1 : 0;
            longestRun = qMax(longestRun, run);
        }
        const QString fence(qMax(3, longestRun + 1), QLatin1Char('`'));
        m_browser->setMarkdown(fence + QLatin1Char('\n') + text + QLatin1Char('\n') + fence);
    }

    void updateCancelButton()
    {
        m_cancelButton->setVisible(m_cancellable && !m_cancelRequested && !m_exited);
    }

    Utils::ElidingLabel *m_titleLabel = nullptr;
    QLabel *m_exitLabel = nullptr;
    QAbstractButton *m_cancelButton = nullptr;
    Utils::MarkdownBrowser *m_browser = nullptr;
    QByteArray m_output;
    bool m_cancellable = false;
    bool m_cancelRequested = false;
    bool m_exited = false;
};

// ---------------------------------------------------------------------------
// CompactionWidget — a context compaction and its summary
// ---------------------------------------------------------------------------

class CompactionWidget : public CollapsibleFrame
{
public:
    explicit CompactionWidget(QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsible(true);
        setCollapsed(true);

        m_titleLabel = new Utils::ElidingLabel(this);
        m_titleLabel->setElideMode(Qt::ElideRight);
        m_headerLayout->addWidget(m_titleLabel, 1);

        m_browser = new Utils::MarkdownBrowser(this);
        setupAutoHeightBrowser(m_browser);
        m_bodyLayout->addWidget(m_browser);

        setStatus(CompactionStatus::in_progress);
    }

    CompactionStatus status() const { return m_status; }

    void setError(const QString &error)
    {
        m_error = error;
        setStatus(m_status);
    }

    void setStatus(CompactionStatus status)
    {
        m_status = status;
        ToolCallStatus iconStatus = ToolCallStatus::in_progress;
        QString title;
        switch (status) {
        case CompactionStatus::in_progress:
            title = Tr::tr("Compacting context...");
            break;
        case CompactionStatus::completed:
            iconStatus = ToolCallStatus::completed;
            title = Tr::tr("Context compacted");
            break;
        case CompactionStatus::failed:
            iconStatus = ToolCallStatus::failed;
            title = m_error.isEmpty() ? Tr::tr("Context compaction failed")
                                      : Tr::tr("Context compaction failed: %1").arg(m_error);
            break;
        case CompactionStatus::cancelled:
            iconStatus = ToolCallStatus::cancelled;
            title = Tr::tr("Context compaction cancelled");
            break;
        }
        QWidget *statusWidget = toolCallStatusWidget(iconStatus, this);
        if (m_statusWidget) {
            delete m_headerLayout->replaceWidget(m_statusWidget, statusWidget);
            delete m_statusWidget;
        } else {
            m_headerLayout->insertWidget(0, statusWidget);
        }
        m_statusWidget = statusWidget;
        m_titleLabel->setText(title);
        m_titleLabel->setAdditionalToolTip(m_error);
        m_titleLabel->update();
    }

    QString summary() const { return m_summary; }

    void setSummary(const QString &summary)
    {
        m_summary = summary;
        m_browser->setMarkdown(m_summary);
    }

    void appendSummary(const QString &text)
    {
        setSummary(m_summary + text);
    }

private:
    QWidget *m_statusWidget = nullptr;
    Utils::ElidingLabel *m_titleLabel = nullptr;
    Utils::MarkdownBrowser *m_browser = nullptr;
    CompactionStatus m_status = CompactionStatus::in_progress;
    QString m_error;
    QString m_summary;
};

// ---------------------------------------------------------------------------
// LineClampedLabel — word-wrapped plain text label limited to a line count
// ---------------------------------------------------------------------------

class LineClampedLabel : public QLabel
{
public:
    using QLabel::QLabel;

    // 0 shows all lines.
    void setMaxLines(int maxLines)
    {
        if (m_maxLines == maxLines)
            return;
        m_maxLines = maxLines;
        updateGeometry();
        update();
    }

    int heightForWidth(int width) const override
    {
        return clampHeight(QLabel::heightForWidth(width));
    }

    QSize sizeHint() const override
    {
        const QSize size = QLabel::sizeHint();
        return {size.width(), clampHeight(size.height())};
    }

    QSize minimumSizeHint() const override
    {
        const QSize size = QLabel::minimumSizeHint();
        return {size.width(), clampHeight(size.height())};
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        const QRect contents = contentsRect();
        QTextLayout layout;
        if (m_maxLines <= 0 || !layoutLines(layout, contents.width())) {
            QLabel::paintEvent(event);
            return;
        }

        const QFontMetrics fm = fontMetrics();
        QPainter p(this);
        p.setPen(palette().color(foregroundRole()));
        for (int i = 0; i < layout.lineCount(); ++i) {
            const QTextLine line = layout.lineAt(i);
            const bool last = i == layout.lineCount() - 1;
            QString lineText = last ? layout.text().mid(line.textStart())
                                    : layout.text().mid(line.textStart(), line.textLength());
            lineText.replace(QChar::LineSeparator, QLatin1Char(' '));
            if (last)
                lineText = fm.elidedText(lineText, Qt::ElideRight, contents.width());
            p.drawText(QPointF(contents.left(), contents.top() + line.y() + line.ascent()),
                       lineText);
        }
    }

private:
    // Returns whether text remains beyond m_maxLines lines.
    bool layoutLines(QTextLayout &layout, int width) const
    {
        QString t = text();
        t.replace(QLatin1Char('\n'), QChar::LineSeparator);
        layout.setText(t);
        layout.setFont(font());
        QTextOption option;
        option.setWrapMode(QTextOption::WordWrap);
        layout.setTextOption(option);

        bool truncated = false;
        qreal y = 0;
        layout.beginLayout();
        while (true) {
            QTextLine line = layout.createLine();
            if (!line.isValid())
                break;
            line.setLineWidth(width);
            line.setPosition(QPointF(0, y));
            y += line.height();
            if (layout.lineCount() == m_maxLines) {
                truncated = line.textStart() + line.textLength() < t.size();
                break;
            }
        }
        layout.endLayout();
        return truncated;
    }

    int clampHeight(int height) const
    {
        if (m_maxLines <= 0)
            return height;
        const QMargins margins = contentsMargins();
        return qMin(height,
                    m_maxLines * fontMetrics().height() + margins.top() + margins.bottom());
    }

    int m_maxLines = 0;
};

// ---------------------------------------------------------------------------
// ToolCallGroupWidget — groups consecutive tool calls into one collapsible
// ---------------------------------------------------------------------------

class ToolCallGroupWidget : public CollapsibleFrame
{
public:
    explicit ToolCallGroupWidget(QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsed(true);

        auto *headerVBox = new QVBoxLayout;
        headerVBox->setContentsMargins(0, 0, 0, 0);
        headerVBox->setSpacing(0);

        // Summary row: main icon + "N tool calls" + per-status icon+count pairs
        auto *summaryRow = new QHBoxLayout;
        summaryRow->setContentsMargins(0, 0, 0, 0);
        summaryRow->setSpacing(GapHXs);

        m_summaryIcon = new Utils::QtcIconDisplay(this);
        summaryRow->addWidget(m_summaryIcon);

        m_summaryLabel = new QLabel(this);
        summaryRow->addWidget(m_summaryLabel);

        // Per-status icon + count widgets (hidden by default)
        static constexpr ToolCallStatus statusMap[StatusCount] = {
            ToolCallStatus::completed,
            ToolCallStatus::in_progress,
            ToolCallStatus::failed,
            ToolCallStatus::pending,
            ToolCallStatus::cancelled,
            ToolCallStatus::paused,
        };
        for (int i = 0; i < StatusCount; ++i) {
            m_statusIcons[i] = toolCallStatusWidget(statusMap[i], this);
            m_statusIcons[i]->setVisible(false);
            summaryRow->addWidget(m_statusIcons[i]);

            m_statusLabels[i] = new QLabel(this);
            m_statusLabels[i]->setVisible(false);
            summaryRow->addWidget(m_statusLabels[i]);
        }

        summaryRow->addStretch(1);
        headerVBox->addLayout(summaryRow);

        // Running-tools row
        auto *runningRow = new QHBoxLayout;
        runningRow->setContentsMargins(0, 0, 0, 0);
        runningRow->setSpacing(GapHXs);

        m_runningIcon = toolCallStatusWidget(ToolCallStatus::in_progress, this);
        m_runningIcon->setVisible(false);
        runningRow->addWidget(m_runningIcon);

        m_runningLabel = new LineClampedLabel(this);
        m_runningLabel->setTextFormat(Qt::PlainText);
        m_runningLabel->setWordWrap(true);
        m_runningLabel->setVisible(false);
        m_runningLabel->setMaxLines(CollapsedRunningLines);
        connect(this, &CollapsibleFrame::collapsedChanged, m_runningLabel, [this](bool collapsed) {
            m_runningLabel->setMaxLines(collapsed ? CollapsedRunningLines : 0);
        });
        setChatFont(m_runningLabel, 0.9);
        runningRow->addWidget(m_runningLabel, 1);
        headerVBox->addLayout(runningRow);

        m_headerLayout->addLayout(headerVBox, 1);

        m_innerLayout = new QVBoxLayout;
        m_innerLayout->setContentsMargins(0, 0, 0, 0);
        m_innerLayout->setSpacing(GapVXs);
        m_bodyLayout->addLayout(m_innerLayout);

        updateSummary();
    }

    void addChildWidget(QWidget *widget)
    {
        m_innerLayout->addWidget(widget);
        updateSummary();
    }

    void trackStatus(const QString &toolCallId, ToolCallStatus status)
    {
        m_statuses[toolCallId] = status;
        updateSummary();
    }

    void trackTitle(const QString &toolCallId, const QString &title)
    {
        m_titles[toolCallId] = title;
        updateSummary();
    }

    void updateSummary()
    {
        const int total = m_statuses.size();

        int counts[StatusCount] = {};
        QStringList runningNames;
        for (auto it = m_statuses.cbegin(); it != m_statuses.cend(); ++it) {
            switch (it.value()) {
            case ToolCallStatus::completed:   ++counts[Completed]; break;
            case ToolCallStatus::failed:      ++counts[Failed]; break;
            case ToolCallStatus::in_progress:
                ++counts[InProgress];
                if (const QString title = m_titles.value(it.key()); !title.isEmpty())
                    runningNames << title;
                break;
            case ToolCallStatus::pending:
                ++counts[Pending];
                if (const QString title = m_titles.value(it.key()); !title.isEmpty())
                    runningNames << title;
                break;
            case ToolCallStatus::cancelled:
                ++counts[Cancelled];
                break;
            case ToolCallStatus::paused:
                ++counts[Paused];
                break;
            }
        }

        m_summaryIcon->setIcon(Utils::Icons::PROJECT); // wrench icon
        m_summaryLabel->setText(QStringLiteral("<b>%1 tool call%2</b>")
                                    .arg(total)
                                    .arg(total != 1 ? QStringLiteral("s") : QString()));

        for (int i = 0; i < StatusCount; ++i) {
            const bool visible = counts[i] > 0;
            m_statusIcons[i]->setVisible(visible);
            m_statusLabels[i]->setVisible(visible);
            if (visible)
                m_statusLabels[i]->setText(QString::number(counts[i]));
        }

        // Show currently running / pending tool names on a separate line
        const bool hasRunning = !runningNames.isEmpty();
        m_runningIcon->setVisible(hasRunning);
        m_runningLabel->setVisible(hasRunning);
        if (hasRunning)
            m_runningLabel->setText(runningNames.join(QStringLiteral(", ")));
    }

private:
    enum StatusIndex { Completed, InProgress, Failed, Pending, Cancelled, Paused, StatusCount };
    static constexpr int CollapsedRunningLines = 3;

    Utils::QtcIconDisplay *m_summaryIcon = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QWidget *m_statusIcons[StatusCount] = {};
    QLabel *m_statusLabels[StatusCount] = {};
    QWidget *m_runningIcon = nullptr;
    LineClampedLabel *m_runningLabel = nullptr;
    QVBoxLayout *m_innerLayout = nullptr;
    QHash<QString, ToolCallStatus> m_statuses;
    QHash<QString, QString> m_titles;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        Utils::StyleHelper::drawCardBg(&p, rect(),
            Utils::creatorColor(Utils::Theme::ChatToolCallBackground), Qt::NoPen,
            chatRadius(RadiusS));
    }
};

static QString contentText(const ContentBlock &block)
{
    if (const auto *text = std::get_if<TextContent>(&block))
        return text->text();
    return {};
}

static QString joinedContentText(const QList<ContentBlock> &content)
{
    QString text;
    for (const ContentBlock &block : content)
        text += contentText(block);
    return text;
}

// ---------------------------------------------------------------------------
// PlanWidget
// ---------------------------------------------------------------------------

class PlanWidget : public CollapsibleFrame
{
public:
    explicit PlanWidget(QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);

        auto *header = new QLabel(QStringLiteral("<b>Approach</b>"), this);
        m_headerLayout->addWidget(header, 1);

        m_openButton = new Utils::QtcButton(Tr::tr("Open"), Utils::QtcButton::SmallTertiary,
                                            this);
        m_openButton->setToolTip(Tr::tr("Open the file that holds this plan."));
        m_openButton->hide();
        m_headerLayout->addWidget(m_openButton);
        connect(m_openButton, &QAbstractButton::clicked, this, [this] {
            if (m_path.exists())
                Core::EditorManager::openEditor(m_path);
        });
    }

    void setPlan(const PlanUpdateContent &plan)
    {
        delete m_content;
        m_content = nullptr;
        m_path = {};
        if (const auto *items = std::get_if<PlanItems>(&plan)) {
            m_content = createItemList(items->entries());
        } else if (const auto *markdown = std::get_if<PlanMarkdown>(&plan)) {
            auto *browser = new ChatMarkdownBrowser(this);
            // The card paints the background.
            browser->viewport()->setAutoFillBackground(false);
            browser->setMarkdown(markdown->content());
            m_content = browser;
            // The agent's working directory is not known here.
            const Utils::FilePath path = Utils::FilePath::fromUserInput(
                markdown->path().asOptional().value_or(QString()));
            if (path.isAbsolutePath())
                m_path = path;
        }
        if (m_content)
            m_bodyLayout->addWidget(m_content);
        m_openButton->setVisible(!m_path.isEmpty());
    }

private:
    QWidget *createItemList(const QList<PlanEntry> &entries)
    {
        QString listHtml = QStringLiteral(
            "<ul style='margin-top:2px; margin-bottom:2px; list-style-type:none; padding-left:4px;'>");
        for (const PlanEntry &entry : entries) {
            QString icon;
            switch (entry.status()) {
            case PlanEntryStatus::completed:
                icon = QStringLiteral("<span style='color:green'>\u2713</span>");
                break;
            case PlanEntryStatus::in_progress:
                icon = QStringLiteral("<span style='color:dodgerblue'>\u25D4</span>");
                break;
            case PlanEntryStatus::pending:
                icon = QStringLiteral("<span style='color:gray'>\u25CB</span>");
                break;
            case PlanEntryStatus::cancelled:
                icon = QStringLiteral("<span style='color:gray'>\u2717</span>");
                break;
            }
            listHtml += QStringLiteral("<li style='margin-bottom:3px;'>%1 %2</li>")
                            .arg(icon, entry.content().toHtmlEscaped());
        }
        listHtml += QStringLiteral("</ul>");

        auto *list = new QLabel(listHtml, this);
        list->setTextFormat(Qt::RichText);
        list->setWordWrap(true);
        return list;
    }

    Utils::QtcButton *m_openButton = nullptr;
    QWidget *m_content = nullptr;
    Utils::FilePath m_path;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        Utils::StyleHelper::drawCardBg(&p, rect(),
            Utils::creatorColor(Utils::Theme::ChatPlanBackground), Qt::NoPen,
            chatRadius(RadiusS));
    }
};

// ---------------------------------------------------------------------------
// Subagents - child sessions the agent created. They are listed above the
// input, and the chat switches to the transcript of one of them on request.
// ---------------------------------------------------------------------------

static std::pair<ToolCallStatus, QString> idleStateText(const IdleStateUpdate &idle)
{
    const QString stopReason = idle.stopReason().asOptional().value_or(QString());
    if (stopReason == QLatin1String("cancelled"))
        return {ToolCallStatus::cancelled, Tr::tr("Cancelled")};
    if (stopReason == QLatin1String("error")) {
        const QString message
            = idle.additionalProperties().value("error").toObject().value("message").toString();
        return {ToolCallStatus::failed,
                message.isEmpty() ? Tr::tr("Failed") : Tr::tr("Failed: %1").arg(message)};
    }
    if (stopReason == QLatin1String("max_tokens"))
        return {ToolCallStatus::failed, Tr::tr("Stopped at its token limit")};
    if (stopReason == QLatin1String("max_turn_requests"))
        return {ToolCallStatus::failed, Tr::tr("Stopped at its request limit")};
    if (stopReason == QLatin1String("refusal"))
        return {ToolCallStatus::failed, Tr::tr("Refused to continue")};
    return {ToolCallStatus::completed, Tr::tr("Finished")};
}

static bool hasBackgroundWork(const StateUpdate &state)
{
    return std::visit(
        [](const auto &s) {
            if constexpr (std::is_same_v<std::decay_t<decltype(s)>, QJsonObject>)
                return false;
            else
                return s.background().has_value() && !s.background()->isEmpty();
        },
        state);
}

class SubagentEntry
{
public:
    QString displayTitle() const { return title.isEmpty() ? Tr::tr("Subagent") : title; }

    // Idle in the foreground. Work may still run in the background.
    bool isIdle() const
    {
        return !unknown && state && std::holds_alternative<IdleStateUpdate>(*state);
    }

    // The subagent lists work of its own, or its parent lists it as running.
    bool runsInBackground() const
    {
        return inBackground || (!unknown && state && hasBackgroundWork(*state));
    }

    bool isRunning() const
    {
        const bool foreground = !unknown && state
                                && (std::holds_alternative<RunningStateUpdate>(*state)
                                    || std::holds_alternative<RequiresActionStateUpdate>(*state));
        return foreground || runsInBackground();
    }

    bool canCancel() const
    {
        return cancellable && (!isIdle() || runsInBackground()) && !cancelRequested;
    }

    // Without a state, the activity is not confirmed. An unknown state keeps
    // the last confirmed one as last known.
    ToolCallStatus status(QString *text, QString *toolTip) const
    {
        ToolCallStatus status = ToolCallStatus::pending;
        QString stateText;
        if (state) {
            if (std::holds_alternative<RunningStateUpdate>(*state)) {
                status = ToolCallStatus::in_progress;
                stateText = inBackground ? Tr::tr("Running in the background")
                                         : Tr::tr("Running");
            } else if (const auto *idle = std::get_if<IdleStateUpdate>(&*state)) {
                if (runsInBackground()) {
                    status = ToolCallStatus::in_progress;
                    stateText = Tr::tr("Running in the background");
                } else {
                    std::tie(status, stateText) = idleStateText(*idle);
                }
            } else if (std::holds_alternative<RequiresActionStateUpdate>(*state)) {
                status = ToolCallStatus::paused;
                stateText = Tr::tr("Waiting for your action");
            }
        }
        toolTip->clear();
        if (unknown) {
            if (!stateText.isEmpty())
                *toolTip = Tr::tr("Last known: %1").arg(stateText);
            status = ToolCallStatus::pending;
            stateText = Tr::tr("Activity unknown");
        }
        *text = stateText;
        return status;
    }

    QString title;
    QString description;
    std::optional<StateUpdate> state;
    bool unknown = false;
    bool inBackground = false;
    bool cancellable = false;
    bool cancelRequested = false;
    AcpMessageView *parentView = nullptr;
    QPointer<AcpMessageView> view;
    QPointer<QWidget> row;
};

// Shows the status icon, title and state of a subagent in a header row.
class SubagentHeader
{
public:
    SubagentHeader(QHBoxLayout *layout, QWidget *parent, const QString &namePrefix)
        : m_layout(layout)
        , m_parent(parent)
    {
        m_titleLabel = new Utils::ElidingLabel(parent);
        m_titleLabel->setObjectName(namePrefix + "Title");
        m_titleLabel->setElideMode(Qt::ElideRight);
        layout->addWidget(m_titleLabel, 1);

        m_stateLabel = new QLabel(parent);
        m_stateLabel->setObjectName(namePrefix + "State");
        layout->addWidget(m_stateLabel);
    }

    void setEntry(const SubagentEntry &entry)
    {
        QString text;
        QString toolTip;
        const ToolCallStatus status = entry.status(&text, &toolTip);
        QWidget *statusWidget = toolCallStatusWidget(status, m_parent);
        const int index = m_layout->indexOf(m_titleLabel);
        if (m_statusWidget) {
            delete m_layout->replaceWidget(m_statusWidget, statusWidget);
            delete m_statusWidget;
        } else {
            m_layout->insertWidget(index, statusWidget);
        }
        m_statusWidget = statusWidget;
        m_titleLabel->setText(entry.displayTitle());
        m_stateLabel->setText(text);
        m_stateLabel->setToolTip(toolTip);
    }

private:
    QHBoxLayout *m_layout = nullptr;
    QWidget *m_parent = nullptr;
    QWidget *m_statusWidget = nullptr;
    Utils::ElidingLabel *m_titleLabel = nullptr;
    QLabel *m_stateLabel = nullptr;
};

// A row in the list of subagents. Clicking it opens the subagent.
class SubagentRow : public QFrame
{
public:
    SubagentRow(const std::function<void()> &onClicked, QWidget *parent)
        : QFrame(parent)
        , m_onClicked(onClicked)
    {
        setObjectName("subagentRow");
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(PaddingHXs, PaddingVXxs, PaddingHXs, PaddingVXxs);
        layout->setSpacing(GapHS);
        m_header = std::make_unique<SubagentHeader>(layout, this, "subagent");
        setToolTip(Tr::tr("Show the transcript of this subagent."));
    }

    void setEntry(const SubagentEntry &entry) { m_header->setEntry(entry); }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()))
            m_onClicked();
        QFrame::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter
            || event->key() == Qt::Key_Space) {
            m_onClicked();
            return;
        }
        QFrame::keyPressEvent(event);
    }

private:
    std::function<void()> m_onClicked;
    std::unique_ptr<SubagentHeader> m_header;
};

// A single item that tells how many subagents there are and expands to list
// them.
class SubagentList : public CollapsibleFrame
{
public:
    explicit SubagentList(QWidget *parent)
        : CollapsibleFrame(parent)
    {
        setObjectName("subagentList");
        setFrameShape(QFrame::NoFrame);
        setCollapsible(true);
        setCollapsed(true);
        m_summaryLabel = new Utils::ElidingLabel(this);
        m_summaryLabel->setObjectName("subagentSummary");
        m_summaryLabel->setElideMode(Qt::ElideRight);
        m_headerLayout->addWidget(m_summaryLabel, 1);
        hide();
    }

    void addRow(QWidget *row) { m_bodyLayout->addWidget(row); }

    void updateSummary(int total, int running)
    {
        m_summaryLabel->setText(running > 0
                                    ? Tr::tr("%n subagent(s) running", nullptr, running)
                                    : Tr::tr("%n subagent(s)", nullptr, total));
        setVisible(total > 0);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        Utils::StyleHelper::drawCardBg(&p, rect(),
            Utils::creatorColor(Utils::Theme::ChatToolCallBackground),
            Utils::creatorColor(Utils::Theme::Token_Foreground_Subtle),
            chatRadius(RadiusS));
    }

private:
    Utils::ElidingLabel *m_summaryLabel = nullptr;
};

// Takes the place of the transcript of the main agent while a subagent is
// shown, with a way back.
class SubagentPage : public QWidget
{
public:
    explicit SubagentPage(QWidget *parent)
        : QWidget(parent)
    {
        setObjectName("subagentPage");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        auto *headerWidget = new QWidget(this);
        auto *header = new QHBoxLayout(headerWidget);
        header->setContentsMargins(PaddingHXl, PaddingVXxs, PaddingHXl, PaddingVXxs);
        header->setSpacing(GapHS);
        m_backButton = new QToolButton(headerWidget);
        m_backButton->setObjectName("subagentBack");
        m_backButton->setAutoRaise(true);
        m_backButton->setIcon(Utils::Icons::PREV_TOOLBAR.icon());
        m_backButton->setToolTip(Tr::tr("Back to the main agent"));
        header->addWidget(m_backButton);
        m_header = std::make_unique<SubagentHeader>(header, headerWidget, "subagentPage");
        m_cancelButton = new Utils::QtcButton(Tr::tr("Cancel"), Utils::QtcButton::SmallTertiary,
                                              headerWidget);
        m_cancelButton->setToolTip(
            Tr::tr("Cancel the work of this subagent. The agent can give it more work later."));
        m_cancelButton->hide();
        header->addWidget(m_cancelButton);
        layout->addWidget(headerWidget);

        m_description = new QLabel(this);
        m_description->setObjectName("subagentPageDescription");
        m_description->setTextFormat(Qt::MarkdownText);
        m_description->setWordWrap(true);
        m_description->setContentsMargins(PaddingHXl, 0, PaddingHXl, 0);
        m_description->hide();
        layout->addWidget(m_description);

        m_views = new QStackedWidget(this);
        layout->addWidget(m_views, 1);
    }

    QAbstractButton *backButton() const { return m_backButton; }
    QAbstractButton *cancelButton() const { return m_cancelButton; }
    QWidget *viewParent() const { return m_views; }
    void addView(QWidget *view) { m_views->addWidget(view); }

    void showEntry(const SubagentEntry &entry)
    {
        if (entry.view)
            m_views->setCurrentWidget(entry.view);
        setEntry(entry);
    }

    void setEntry(const SubagentEntry &entry)
    {
        m_header->setEntry(entry);
        m_description->setText(entry.description);
        m_description->setVisible(!entry.description.isEmpty());
        m_cancelButton->setVisible(entry.canCancel());
    }

private:
    QToolButton *m_backButton = nullptr;
    Utils::QtcButton *m_cancelButton = nullptr;
    QLabel *m_description = nullptr;
    QStackedWidget *m_views = nullptr;
    std::unique_ptr<SubagentHeader> m_header;
};

// ---------------------------------------------------------------------------
// SessionMessageWidget - a message one session sent to another
// ---------------------------------------------------------------------------

class SessionMessageWidget : public CollapsibleFrame
{
public:
    explicit SessionMessageWidget(QWidget *parent)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsible(true);
        setCollapsed(true);

        m_headerLabel = new Utils::ElidingLabel(this);
        m_headerLabel->setObjectName("sessionMessageHeader");
        m_headerLabel->setElideMode(Qt::ElideRight);
        // The preview gives way to who the message is to or from.
        m_headerLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
        m_headerLayout->addWidget(m_headerLabel);

        // While collapsed, the start of the message stands in for it.
        m_previewLabel = new Utils::ElidingLabel(this);
        m_previewLabel->setObjectName("sessionMessagePreview");
        m_previewLabel->setElideMode(Qt::ElideRight);
        QPalette previewPalette = m_previewLabel->palette();
        previewPalette.setColor(QPalette::WindowText,
                                Utils::creatorColor(Utils::Theme::Token_Text_Muted));
        m_previewLabel->setPalette(previewPalette);
        m_headerLayout->addWidget(m_previewLabel, 1);

        m_openButton = new QToolButton(this);
        m_openButton->setObjectName("sessionMessageOpen");
        m_openButton->setAutoRaise(true);
        m_openButton->setIcon(Utils::Icons::NEXT_TOOLBAR.icon());
        m_openButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        m_openButton->setToolTip(Tr::tr("Show the transcript of this subagent."));
        m_openButton->hide();
        m_headerLayout->addWidget(m_openButton);

        m_browser = new ChatMarkdownBrowser(this);
        // The card paints the background.
        m_browser->viewport()->setAutoFillBackground(false);
        m_bodyLayout->addWidget(m_browser);

        // The header label takes the room of the preview, the button keeps its size.
        connect(this, &CollapsibleFrame::collapsedChanged, this, [this](bool collapsed) {
            m_previewLabel->setVisible(collapsed);
            m_headerLayout->setStretchFactor(m_headerLabel, collapsed ? 0 : 1);
        });
    }

    QString senderSessionId;
    QString recipientSessionId;

    QAbstractButton *openButton() const { return m_openButton; }
    QString subagent() const { return m_subagent; }

    void setHeader(const QString &header) { m_headerLabel->setText(header); }

    // The subagent the message was sent to or received from, if any.
    void setSubagent(const QString &sessionId)
    {
        m_subagent = sessionId;
        m_openButton->setVisible(!sessionId.isEmpty());
    }

    void setText(const QString &text)
    {
        m_text = text;
        m_browser->setMarkdown(m_text);
        m_previewLabel->setText(m_text.simplified());
    }

    void appendText(const QString &text) { setText(m_text + text); }

    // A word wider than the view would widen the whole transcript otherwise.
    void setContentMaxWidth(int width) { m_browser->setMaximumWidth(width); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        Utils::StyleHelper::drawCardBg(&p, rect(),
            Utils::creatorColor(Utils::Theme::ChatToolCallBackground), Qt::NoPen,
            chatRadius(RadiusS));
    }

private:
    Utils::ElidingLabel *m_headerLabel = nullptr;
    Utils::ElidingLabel *m_previewLabel = nullptr;
    QToolButton *m_openButton = nullptr;
    ChatMarkdownBrowser *m_browser = nullptr;
    QString m_subagent;
    QString m_text;
};

// ---------------------------------------------------------------------------
// AuthenticationWidget — inline widget for authentication flow
// ---------------------------------------------------------------------------

class AuthenticationWidget : public CollapsibleFrame
{
    Q_OBJECT

public:
    explicit AuthenticationWidget(const QList<Acp::V2::AuthMethod> &methods,
                                  QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsible(false);

        auto *icon = new QLabel(QStringLiteral("\U0001F512"), this); // 🔒
        m_headerLayout->addWidget(icon);

        auto *label = new QLabel(QStringLiteral("<b>Authentication Required</b>"), this);
        label->setTextFormat(Qt::RichText);
        m_headerLayout->addWidget(label, 1);

        // Method selector (only shown if multiple methods)
        m_methodCombo = new QComboBox(this);
        for (const Acp::V2::AuthMethod &method : methods) {
            const auto *agent = std::get_if<Acp::V2::AuthMethodAgent>(&method);
            QTC_ASSERT(agent, continue);
            m_methodCombo->addItem(agent->name(), agent->methodId());
        }
        m_methodCombo->setVisible(methods.size() > 1);
        m_bodyLayout->addWidget(m_methodCombo);

        // Description label
        m_descriptionLabel = new QLabel(this);
        m_descriptionLabel->setWordWrap(true);
        QPalette descPal = m_descriptionLabel->palette();
        descPal.setColor(QPalette::WindowText, descPal.color(QPalette::PlaceholderText));
        m_descriptionLabel->setPalette(descPal);
        m_descriptionLabel->hide();
        m_bodyLayout->addWidget(m_descriptionLabel);

        // Error label
        m_errorLabel = new Utils::InfoLabel({}, Utils::InfoLabelType::Error, this);
        m_errorLabel->setFilled(true);
        m_errorLabel->setElideMode(Qt::ElideNone);
        m_errorLabel->setWordWrap(true);
        m_errorLabel->hide();
        m_bodyLayout->addWidget(m_errorLabel);

        // Buttons
        auto *buttonLayout = new QHBoxLayout;
        buttonLayout->setSpacing(6);

        m_authButton = new QPushButton(Tr::tr("Authenticate"), this);
        buttonLayout->addWidget(m_authButton);
        buttonLayout->addStretch();
        m_bodyLayout->addLayout(buttonLayout);

        // Status label (shown after resolution)
        m_statusLabel = new QLabel(this);
        m_statusLabel->setTextFormat(Qt::RichText);
        m_statusLabel->hide();
        m_bodyLayout->addWidget(m_statusLabel);

        // Update description when method changes
        auto updateDescription = [this, methods] {
            const int idx = m_methodCombo->currentIndex();
            if (idx >= 0 && idx < methods.size()) {
                const auto *agent = std::get_if<Acp::V2::AuthMethodAgent>(&methods.at(idx));
                QTC_ASSERT(agent, return);
                const auto &desc = agent->description();
                if (desc.has_value() && !desc->isEmpty()) {
                    m_descriptionLabel->setText(*desc);
                    m_descriptionLabel->show();
                    return;
                }
            }
            m_descriptionLabel->hide();
        };
        updateDescription();
        QObject::connect(m_methodCombo, &QComboBox::currentIndexChanged,
                         this, updateDescription);

        QObject::connect(m_authButton, &QPushButton::clicked, this, [this] {
            m_errorLabel->hide();
            const QString methodId = m_methodCombo->currentData().toString();
            if (!methodId.isEmpty())
                emit authenticateRequested(methodId);
        });
    }

    void showError(const QString &error)
    {
        m_errorLabel->setText(error);
        m_errorLabel->show();
        m_authButton->setEnabled(true);
    }

    void setResolved()
    {
        m_authButton->setEnabled(false);
        m_methodCombo->setEnabled(false);
        m_errorLabel->hide();
        m_statusLabel->setText(
            QStringLiteral("<i>%1</i>").arg(Tr::tr("Authenticated").toHtmlEscaped()));
        m_statusLabel->show();
    }

signals:
    void authenticateRequested(const QString &methodId);

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const QColor bg = Utils::creatorColor(Utils::Theme::ChatToolCallBackground);
        Utils::StyleHelper::drawCardBg(&p, rect(), bg, Qt::NoPen, chatRadius(RadiusS));
        QRect clipRect = rect();
        clipRect.setWidth(3);
        p.setClipRect(clipRect);
        const QColor accent = Utils::creatorColor(Utils::Theme::Token_Notification_Neutral_Muted);
        Utils::StyleHelper::drawCardBg(&p, rect(), accent, Qt::NoPen, chatRadius(RadiusS));
    }

private:
    QComboBox *m_methodCombo = nullptr;
    QLabel *m_descriptionLabel = nullptr;
    Utils::InfoLabel *m_errorLabel = nullptr;
    QPushButton *m_authButton = nullptr;
    QLabel *m_statusLabel = nullptr;
};

// ---------------------------------------------------------------------------
// ElicitationWidget — form or URL input requested by the agent
// ---------------------------------------------------------------------------

// Digits a number field offers even when the schema names no fractional value,
// and the ceiling beyond which a double carries no further decimal digit.
constexpr int NumberFieldDecimals = 6;
constexpr int MaxFieldDecimals = 17;

class ElicitationWidget : public CollapsibleFrame
{
    Q_OBJECT

public:
    explicit ElicitationWidget(const ElicitationRequest &request, QWidget *parent = nullptr)
        : CollapsibleFrame(parent)
    {
        setFrameShape(QFrame::NoFrame);
        setCollapsible(false);

        auto *icon = new QLabel(QStringLiteral("\U0001F4DD"), this); // 📝
        m_headerLayout->addWidget(icon);
        auto *title = new QLabel(
            QStringLiteral("<b>%1</b>").arg(Tr::tr("Input Requested").toHtmlEscaped()), this);
        title->setTextFormat(Qt::RichText);
        m_headerLayout->addWidget(title, 1);

        if (!request.message.isEmpty()) {
            auto *message = new QLabel(request.message, this);
            message->setTextFormat(Qt::PlainText);
            message->setWordWrap(true);
            m_bodyLayout->addWidget(message);
        }

        if (request.mode == ElicitationRequest::Mode::Form)
            buildForm(request.requestedSchema);
        else
            buildUrl(request.url);

        m_errorLabel = new Utils::InfoLabel({}, Utils::InfoLabelType::Error, this);
        m_errorLabel->setFilled(true);
        m_errorLabel->setElideMode(Qt::ElideNone);
        m_errorLabel->setWordWrap(true);
        m_errorLabel->hide();
        m_bodyLayout->addWidget(m_errorLabel);

        auto *buttonLayout = new QHBoxLayout;
        buttonLayout->setSpacing(GapHS);
        // The buttons act on the form above them rather than belonging to its
        // last field, so they are set off from it by more than a row gap.
        buttonLayout->setContentsMargins(0, GapVM, 0, 0);
        m_submitButton = new Utils::QtcButton(
            request.mode == ElicitationRequest::Mode::Form ? Tr::tr("Submit") : Tr::tr("Done"),
            Utils::QtcButton::SmallPrimary, this);
        m_declineButton = new Utils::QtcButton(Tr::tr("Decline"),
                                               Utils::QtcButton::SmallSecondary, this);
        if (isWizard()) {
            m_backButton = new Utils::QtcButton(Tr::tr("Back"),
                                                Utils::QtcButton::SmallSecondary, this);
            m_nextButton = new Utils::QtcButton(Tr::tr("Next"),
                                                Utils::QtcButton::SmallPrimary, this);
            buttonLayout->addWidget(m_backButton);
            buttonLayout->addWidget(m_nextButton);
        }
        buttonLayout->addWidget(m_submitButton);
        buttonLayout->addWidget(m_declineButton);
        buttonLayout->addStretch();
        m_bodyLayout->addLayout(buttonLayout);

        // A required field this client cannot render can never be filled in,
        // so the form can only be declined.
        if (m_hasUnsupportedRequiredField) {
            m_submitButton->setEnabled(false);
            m_submitButton->setToolTip(
                Tr::tr("A required field has an unsupported type."));
        }

        m_statusLabel = new QLabel(this);
        m_statusLabel->setTextFormat(Qt::RichText);
        m_statusLabel->hide();
        m_bodyLayout->addWidget(m_statusLabel);

        QObject::connect(m_submitButton, &Utils::QtcButton::clicked, this, [this] {
            if (!reportMissing(missingRequiredFields()))
                return;
            resolve(Tr::tr("Submitted"));
            emit accepted(collectContent());
        });
        QObject::connect(m_declineButton, &Utils::QtcButton::clicked, this, [this] {
            resolve(Tr::tr("Declined"));
            emit declined();
        });

        if (isWizard()) {
            QObject::connect(m_backButton, &Utils::QtcButton::clicked, this, [this] {
                showPage(m_currentPage - 1);
            });
            QObject::connect(m_nextButton, &Utils::QtcButton::clicked, this, [this] {
                const int current = m_currentPage;
                if (reportMissing(missingRequiredFields(current)))
                    showPage(current + 1);
            });
            showPage(0);
        }
    }

    // More than one question is walked with Back and Next; a single one is a
    // plain form.
    bool isWizard() const { return m_questionPages.size() > 1; }

    // Which question is shown, and which of the buttons that question needs:
    // the last one is submitted rather than followed by another.
    void showPage(int requested)
    {
        const int count = m_questionPages.size();
        const int page = std::clamp(requested, 0, count - 1);
        m_currentPage = page;
        for (int index = 0; index < count; ++index)
            m_questionPages.at(index)->setVisible(index == page);
        m_stepLabel->setText(Tr::tr("Question %1 of %2").arg(page + 1).arg(count));
        m_errorLabel->hide();

        const bool last = page == count - 1;
        m_backButton->setVisible(page > 0);
        m_nextButton->setVisible(!last);
        m_submitButton->setVisible(last);
        // Hiding the button is what the eye goes by, but clicking it is not
        // the only way to reach it, so an unanswered question also cannot be
        // submitted past.
        m_submitButton->setEnabled(last && !m_hasUnsupportedRequiredField);
    }

    bool reportMissing(const QStringList &missing)
    {
        if (missing.isEmpty())
            return true;
        m_errorLabel->setText(Tr::tr("Required: %1").arg(missing.join(QStringLiteral(", "))));
        m_errorLabel->show();
        return false;
    }

    void resolve(const QString &statusText)
    {
        m_submitButton->setEnabled(false);
        m_declineButton->setEnabled(false);
        if (isWizard()) {
            m_backButton->setEnabled(false);
            m_nextButton->setEnabled(false);
        }
        for (QWidget *input : std::as_const(m_inputs))
            input->setEnabled(false);
        m_errorLabel->hide();
        m_statusLabel->setText(QStringLiteral("<i>%1</i>").arg(statusText.toHtmlEscaped()));
        m_statusLabel->show();
    }

signals:
    void accepted(const QJsonObject &content);
    void declined();

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const QColor bg = Utils::creatorColor(Utils::Theme::ChatToolCallBackground);
        Utils::StyleHelper::drawCardBg(&p, rect(), bg, Qt::NoPen, chatRadius(RadiusS));
        QRect clipRect = rect();
        clipRect.setWidth(3);
        p.setClipRect(clipRect);
        const QColor accent = Utils::creatorColor(Utils::Theme::Token_Notification_Neutral_Muted);
        Utils::StyleHelper::drawCardBg(&p, rect(), accent, Qt::NoPen, chatRadius(RadiusS));
    }

private:
    struct Field
    {
        QString key;
        QString label;
        bool required = false;
        int page = 0;
        std::function<bool()> hasValue;
        std::function<QJsonValue()> value;
        // Set on a question that an answer of one's own replaces, and true
        // while that answer holds text.
        std::function<bool()> replaced;
    };

    static bool isReplaced(const Field &field)
    {
        return field.replaced && field.replaced();
    }

    static QString propertyLabel(const std::optional<QString> &title, const QString &key)
    {
        return title.value_or(key);
    }

    // A question reads top to bottom: what is asked, in bold; what it means,
    // below that; the answer last. The three belong together, so they sit in a
    // block of their own, tighter than the questions are apart.
    void addField(QVBoxLayout *layout, const QString &label, const QString &description,
                  QWidget *input, Field field)
    {
        auto *block = new QWidget(this);
        auto *blockLayout = new QVBoxLayout(block);
        blockLayout->setContentsMargins(0, 0, 0, 0);
        blockLayout->setSpacing(GapVXxs);

        auto *title = new QLabel(label, block);
        title->setObjectName("elicitationTitle");
        QFont titleFont = QApplication::font();
        titleFont.setBold(true);
        setChatFont(title, titleFont);
        blockLayout->addWidget(title);

        if (!description.isEmpty()) {
            auto *descriptionLabel = new QLabel(description, block);
            descriptionLabel->setObjectName("elicitationDescription");
            descriptionLabel->setTextFormat(Qt::PlainText);
            descriptionLabel->setWordWrap(true);
            QPalette pal = descriptionLabel->palette();
            pal.setColor(QPalette::WindowText,
                         Utils::creatorColor(Utils::Theme::Token_Text_Muted));
            descriptionLabel->setPalette(pal);
            blockLayout->addWidget(descriptionLabel);
        }

        blockLayout->addWidget(input);
        layout->addWidget(block);
        m_inputs.append(input);
        m_inputOfProperty.insert(field.key, input);
        m_fields.append(std::move(field));
    }

    // An answer of one's own replaces the ones that were offered, so those are
    // out of reach while it holds text, and are not reported either: a
    // single-select always has one of its options checked, so taking it out of
    // reach alone would still answer the question twice.
    void linkCustomAnswers(const QMap<QString, ElicitationPropertySchema> &properties)
    {
        for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
            const QString owner = customAnswerOwner(it.key(), properties);
            if (owner.isEmpty())
                continue;
            auto *custom = qobject_cast<QLineEdit *>(m_inputOfProperty.value(it.key()));
            QWidget *offered = m_inputOfProperty.value(owner);
            if (!custom || !offered)
                continue;
            QObject::connect(custom, &QLineEdit::textChanged, offered,
                             [offered](const QString &text) {
                                 offered->setEnabled(text.isEmpty());
                             });
            offered->setEnabled(custom->text().isEmpty());
            for (Field &field : m_fields) {
                if (field.key == owner)
                    field.replaced = [custom] { return !custom->text().isEmpty(); };
            }
        }
    }

    // The option widgets pad themselves above and below their text, which
    // reads as another gap between the options of one question - three times
    // the gaps this card is otherwise built from. Pinning them to their text
    // height puts the options on the same rhythm as everything around them.
    // The text and the padding grow with the chat, so the height is pinned
    // again whenever the scale changes; it would cut the text off otherwise.
    static void compactOptionRow(QAbstractButton *option)
    {
        const auto applyHeight = [option] {
            const int text = option->fontMetrics().lineSpacing();
            const int padding = qRound(2 * PaddingVXxs * ChatFontScale::scale());
            option->setFixedHeight(qMax(text + padding, option->minimumSizeHint().height()));
        };
        applyHeight();
        QObject::connect(&ChatFontScale::instance(), &ChatFontScale::scaleChanged, option,
                         applyHeight);
    }

    static QVBoxLayout *newQuestionLayout()
    {
        auto *layout = new QVBoxLayout;
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(GapVS);
        return layout;
    }

    // The question a property answers, when it is not one of its own: an
    // askUserQuestion custom answer names the question it belongs to, and is
    // asked next to it rather than on a page of its own. Agents that leave
    // out that note still name the answer after the question whose choices
    // it replaces.
    static QString customAnswerOwner(const QString &key,
                                     const QMap<QString, ElicitationPropertySchema> &properties)
    {
        const ElicitationPropertySchema property = properties.value(key);
        const QJsonObject meta = std::visit(
            [](const auto &schema) -> QJsonObject {
                if constexpr (requires { schema._meta(); })
                    return schema._meta().asOptional().value_or(QJsonObject());
                else
                    return {};
            },
            property);
        if (meta.contains("_askUserQuestionCustomAnswer")) {
            const QJsonObject custom = meta.value("_askUserQuestionCustomAnswer").toObject();
            if (!custom.value("isCustomAnswer").toBool())
                return {};
            return custom.value("questionId").toString();
        }

        static const QLatin1StringView suffix("_custom");
        if (!key.endsWith(suffix))
            return {};
        const auto *str = std::get_if<StringPropertySchema>(&property);
        if (!str || !singleSelectOptions(*str).isEmpty())
            return {};
        const QString owner = key.chopped(suffix.size());
        const auto ownerIt = properties.constFind(owner);
        if (ownerIt == properties.constEnd())
            return {};
        const auto *ownerStr = std::get_if<StringPropertySchema>(&*ownerIt);
        const bool offersChoices = (ownerStr && !singleSelectOptions(*ownerStr).isEmpty())
                                   || std::holds_alternative<MultiSelectPropertySchema>(*ownerIt);
        return offersChoices ? owner : QString();
    }

    // The order the agent wrote its questions in is gone by the time the
    // schema is parsed: the properties are a QMap, and a QJsonObject sorts its
    // keys as well. The required array survives as written, so it leads, and
    // whatever it does not name follows.
    static QStringList orderedKeys(const QMap<QString, ElicitationPropertySchema> &properties,
                                   const QStringList &required)
    {
        QStringList keys;
        for (const QString &key : required) {
            if (properties.contains(key) && !keys.contains(key))
                keys.append(key);
        }
        for (auto it = properties.constBegin(); it != properties.constEnd(); ++it) {
            if (!keys.contains(it.key()))
                keys.append(it.key());
        }
        return keys;
    }

    // The properties of the schema, grouped into the questions the wizard
    // walks. Properties keep their order within a question.
    static QList<QStringList> questionsOf(
        const QMap<QString, ElicitationPropertySchema> &properties,
        const QStringList &required)
    {
        const QStringList keys = orderedKeys(properties, required);
        QList<QStringList> questions;
        QHash<QString, int> pageOfQuestion;
        for (const QString &key : keys) {
            if (!customAnswerOwner(key, properties).isEmpty())
                continue;
            pageOfQuestion.insert(key, questions.size());
            questions.append({key});
        }
        for (const QString &key : keys) {
            const QString owner = customAnswerOwner(key, properties);
            if (owner.isEmpty())
                continue;
            // A custom answer for a question that is not in the schema still
            // has to be answerable, so it becomes a question of its own.
            const auto page = pageOfQuestion.constFind(owner);
            if (page != pageOfQuestion.constEnd())
                questions[*page].append(key);
            else
                questions.append({key});
        }
        return questions;
    }

    void buildForm(const ElicitationSchema &schema)
    {
        QStringList required;
        for (const QJsonValue &entry : schema.required().asOptional().value_or(QJsonArray()))
            required.append(entry.toString());

        const QMap<QString, ElicitationPropertySchema> properties = schema.properties();
        const QList<QStringList> questions = questionsOf(properties, required);

        if (questions.size() < 2) {
            QVBoxLayout *form = newQuestionLayout();
            m_bodyLayout->addLayout(form);
            for (const QStringList &question : questions) {
                for (const QString &key : question)
                    addProperty(form, key, properties.value(key), required, 0);
            }
            linkCustomAnswers(properties);
            return;
        }

        // More than one question is asked one at a time, so a long list of
        // them does not have to be read before the first can be answered.
        m_stepLabel = new QLabel(this);
        applyChatStatsFormat(m_stepLabel);
        m_bodyLayout->addWidget(m_stepLabel);

        // The questions are shown one at a time by hiding the others rather
        // than by stacking them: a stack is as tall as its tallest page, which
        // would leave a short question padded out to the longest one.
        for (int page = 0; page < questions.size(); ++page) {
            auto *pageWidget = new QWidget(this);
            pageWidget->setObjectName("elicitationQuestion");
            QVBoxLayout *form = newQuestionLayout();
            pageWidget->setLayout(form);
            for (const QString &key : questions.at(page))
                addProperty(form, key, properties.value(key), required, page);
            m_bodyLayout->addWidget(pageWidget);
            m_questionPages.append(pageWidget);
        }
        linkCustomAnswers(properties);
    }

    void addProperty(QVBoxLayout *form, const QString &key,
                     const ElicitationPropertySchema &property, const QStringList &required,
                     int page)
    {
        {
            Field field;
            field.key = key;
            field.required = required.contains(key);
            field.page = page;

            if (const auto *str = std::get_if<StringPropertySchema>(&property)) {
                field.label = propertyLabel(str->title().asOptional(), key);
                const QString description = str->description().asOptional().value_or(QString());
                const QJsonArray options = singleSelectOptions(*str);
                if (!options.isEmpty()) {
                    addSingleSelectField(form, options, str->default_().asOptional(), description,
                                         field);
                } else {
                    auto *edit = new Utils::QtcLineEdit(this);
                    edit->setText(str->default_().asOptional().value_or(QString()));
                    field.hasValue = [edit] { return !edit->text().isEmpty(); };
                    field.value = [edit] { return QJsonValue(edit->text()); };
                    addField(form, field.label, description, edit, field);
                }
            } else if (const auto *num = std::get_if<NumberPropertySchema>(&property)) {
                field.label = propertyLabel(num->title().asOptional(), key);
                const double minimum = num->minimum().asOptional().value_or(
                    std::numeric_limits<double>::lowest());
                const double maximum = num->maximum().asOptional().value_or(
                    std::numeric_limits<double>::max());
                const double defaultValue = num->default_().asOptional().value_or(0.0);
                auto *spin = new Utils::QtcDoubleSpinBox(this);
                spin->setDecimals(std::max({NumberFieldDecimals,
                                            requiredDecimals(defaultValue),
                                            requiredDecimals(minimum),
                                            requiredDecimals(maximum)}));
                spin->setRange(minimum, maximum);
                spin->setValue(defaultValue);
                field.hasValue = [] { return true; };
                field.value = [spin] { return QJsonValue(spin->value()); };
                addField(form, field.label, num->description().asOptional().value_or(QString()),
                         spin, field);
            } else if (const auto *integer = std::get_if<IntegerPropertySchema>(&property)) {
                field.label = propertyLabel(integer->title().asOptional(), key);
                auto *spin = new Utils::QtcSpinBox(this);
                spin->setRange(integer->minimum().asOptional().value_or(
                                   std::numeric_limits<int>::min()),
                               integer->maximum().asOptional().value_or(
                                   std::numeric_limits<int>::max()));
                spin->setValue(integer->default_().asOptional().value_or(0));
                field.hasValue = [] { return true; };
                field.value = [spin] { return QJsonValue(spin->value()); };
                addField(form, field.label,
                         integer->description().asOptional().value_or(QString()), spin, field);
            } else if (const auto *boolean = std::get_if<BooleanPropertySchema>(&property)) {
                field.label = propertyLabel(boolean->title().asOptional(), key);
                auto *check = new Utils::QtcCheckBox({}, this);
                check->setChecked(boolean->default_().asOptional().value_or(false));
                field.hasValue = [] { return true; };
                field.value = [check] { return QJsonValue(check->isChecked()); };
                addField(form, field.label,
                         boolean->description().asOptional().value_or(QString()), check, field);
            } else if (const auto *multi = std::get_if<MultiSelectPropertySchema>(&property)) {
                field.label = propertyLabel(multi->title().asOptional(), key);
                addMultiSelectField(form, *multi, field);
            } else {
                auto *label = new QLabel(Tr::tr("Unsupported field type"), this);
                label->setEnabled(false);
                field.label = propertyLabel({}, key);
                // Nothing can be entered, so the field never holds a value.
                field.hasValue = [] { return false; };
                field.value = [] { return QJsonValue(); };
                addField(form, field.label, {}, label, field);
                if (field.required)
                    m_hasUnsupportedRequiredField = true;
            }
        }
    }

    // QDoubleSpinBox quantizes to decimals(), whose default of 2 would turn a
    // JSON number the agent named into a different one and make it unenterable.
    static int requiredDecimals(double value)
    {
        if (!std::isfinite(value))
            return 0;
        for (int decimals = 0; decimals < MaxFieldDecimals; ++decimals) {
            if (QString::number(value, 'f', decimals).toDouble() == value)
                return decimals;
        }
        return MaxFieldDecimals;
    }
    // A single-select enum is a string property with enum (plain values) or
    // oneOf (titled options); both are normalized to {value, label} pairs.
    static QJsonArray singleSelectOptions(const StringPropertySchema &schema)
    {
        QJsonArray result;
        for (const QJsonValue &value : schema.enum_().asOptional().value_or(QJsonArray())) {
            result.append(QJsonObject{{"value", value.toString()},
                                      {"label", value.toString()}});
        }
        for (const EnumOption &option :
             schema.oneOf().asOptional().value_or(QList<EnumOption>())) {
            result.append(QJsonObject{{"value", option.const_()},
                                      {"label", option.title()},
                                      {"description",
                                       option.description().asOptional().value_or(QString())}});
        }
        return result;
    }

    // One radio button per option, so every answer stays readable without
    // opening anything. Radio buttons sharing a parent are exclusive, and the
    // container is what the form row and the resolved state operate on.
    void addSingleSelectField(QVBoxLayout *form, const QJsonArray &options,
                              const std::optional<QString> &defaultValue,
                              const QString &description, Field field)
    {
        auto *group = new QWidget(this);
        auto *layout = new QVBoxLayout(group);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(GapVXxs);

        auto buttons = std::make_shared<QList<QPair<QString, Utils::QtcRadioButton *>>>();
        Utils::QtcRadioButton *defaultButton = nullptr;
        for (const QJsonValue &entry : options) {
            const QJsonObject option = entry.toObject();
            const QString value = option.value("value").toString();
            auto *button = new Utils::QtcRadioButton(option.value("label").toString(), group);
            button->setToolTip(option.value("description").toString());
            compactOptionRow(button);
            layout->addWidget(button);
            buttons->append({value, button});
            if (defaultValue && value == *defaultValue)
                defaultButton = button;
        }
        if (!defaultButton && !buttons->isEmpty())
            defaultButton = buttons->first().second;
        if (defaultButton)
            defaultButton->setChecked(true);

        field.hasValue = [buttons] {
            return Utils::anyOf(*buttons, [](const QPair<QString, Utils::QtcRadioButton *> &option) {
                return option.second->isChecked();
            });
        };
        field.value = [buttons] {
            for (const auto &[value, button] : *buttons) {
                if (button->isChecked())
                    return QJsonValue(value);
            }
            return QJsonValue();
        };
        addField(form, field.label, description, group, field);
    }

    void addMultiSelectField(QVBoxLayout *form, const MultiSelectPropertySchema &schema,
                             Field field)
    {
        auto *group = new QWidget(this);
        auto *layout = new QVBoxLayout(group);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(GapVXxs);

        auto boxes = std::make_shared<QList<QPair<QString, Utils::QtcCheckBox *>>>();
        const QJsonArray defaults = schema.default_().asOptional().value_or(QJsonArray());
        const auto addBox = [&](const QString &value, const QString &label,
                                const QString &description) {
            auto *box = new Utils::QtcCheckBox(label, group);
            box->setChecked(defaults.contains(QJsonValue(value)));
            box->setToolTip(description);
            compactOptionRow(box);
            layout->addWidget(box);
            boxes->append({value, box});
        };
        if (const auto *plain = std::get_if<StringMultiSelectItems>(&schema.items())) {
            for (const QString &value : plain->enum_())
                addBox(value, value, {});
        } else if (const auto *titled = std::get_if<TitledMultiSelectItems>(&schema.items())) {
            for (const EnumOption &option : titled->anyOf()) {
                addBox(option.const_(), option.title(),
                       option.description().asOptional().value_or(QString()));
            }
        }

        const int minItems = schema.minItems().asOptional().value_or(field.required ? 1 : 0);
        field.hasValue = [boxes, minItems] {
            int selected = 0;
            for (const auto &[value, box] : *boxes)
                selected += box->isChecked() ? 1 : 0;
            return selected >= minItems;
        };
        field.value = [boxes] {
            QJsonArray selected;
            for (const auto &[value, box] : *boxes) {
                if (box->isChecked())
                    selected.append(value);
            }
            return QJsonValue(selected);
        };
        addField(form, field.label, schema.description().asOptional().value_or(QString()),
                 group, field);
    }

    void buildUrl(const QString &url)
    {
        auto *link = new Utils::ElidingLabel(this);
        link->setElideMode(Qt::ElideMiddle);
        link->setTextFormat(Qt::RichText);
        link->setOpenExternalLinks(true);
        link->setTextInteractionFlags(Qt::TextBrowserInteraction);
        const QColor linkColor = Utils::creatorColor(Utils::Theme::TextColorLink);
        QPalette pal = link->palette();
        pal.setColor(QPalette::WindowText, linkColor);
        link->setPalette(pal);
        link->setText(QStringLiteral("<a href=\"%1\" style=\"color:%2;\">%1</a>")
                          .arg(url.toHtmlEscaped(), linkColor.name()));
        m_bodyLayout->addWidget(link);
    }

    // The required fields left empty, of one question or of all of them.
    QStringList missingRequiredFields(std::optional<int> page = {}) const
    {
        QStringList missing;
        for (const Field &field : m_fields) {
            if (page && field.page != *page)
                continue;
            if (field.required && !field.hasValue() && !isReplaced(field))
                missing.append(field.label);
        }
        return missing;
    }

    QJsonObject collectContent() const
    {
        QJsonObject content;
        for (const Field &field : m_fields) {
            if (field.hasValue() && !isReplaced(field))
                content.insert(field.key, field.value());
        }
        return content;
    }

    QList<Field> m_fields;
    QList<QWidget *> m_inputs;
    QHash<QString, QWidget *> m_inputOfProperty;
    bool m_hasUnsupportedRequiredField = false;
    Utils::InfoLabel *m_errorLabel = nullptr;
    Utils::QtcButton *m_submitButton = nullptr;
    Utils::QtcButton *m_declineButton = nullptr;
    // Only set when the schema asks more than one question.
    QList<QWidget *> m_questionPages;
    int m_currentPage = 0;
    QLabel *m_stepLabel = nullptr;
    Utils::QtcButton *m_backButton = nullptr;
    Utils::QtcButton *m_nextButton = nullptr;
    QLabel *m_statusLabel = nullptr;
};

// ---------------------------------------------------------------------------
// MessageViewFindSupport searches across all MarkdownBrowser widgets
// ---------------------------------------------------------------------------

class MessageViewFindSupport : public Core::IFindSupport
{
public:
    explicit MessageViewFindSupport(AcpMessageView *view)
        : m_view(view)
    {}

    bool supportsReplace() const override { return false; }

    Utils::FindFlags supportedFindFlags() const override
    {
        return Utils::FindCaseSensitively | Utils::FindWholeWords
               | Utils::FindRegularExpression;
    }

    void resetIncrementalSearch() override { m_incrementalStart = {nullptr, {}}; }

    void highlightAll(const QString &txt, Utils::FindFlags findFlags) override
    {
        if (txt.isEmpty()) {
            clearHighlights();
            return;
        }
        const QTextDocument::FindFlags flags = toDocFlags(findFlags);
        QTextCharFormat format;
        format.setBackground(
            Utils::creatorColor(Utils::Theme::OutputPanes_SearchResultBackgroundColor));
        for (auto *browser : browsers()) {
            QList<QTextEdit::ExtraSelection> selections;
            int pos = 0;
            QTextCursor found = findInBrowser(browser, txt, pos, findFlags, flags);
            while (!found.isNull()) {
                selections.append({found, format});
                pos = found.selectionEnd();
                if (found.position() == found.anchor())
                    ++pos; // Avoid infinite loop on zero-length matches
                found = findInBrowser(browser, txt, pos, findFlags, flags);
            }
            browser->setExtraSelections(selections);
        }
    }

    void clearHighlights() override
    {
        for (auto *browser : browsers())
            browser->setExtraSelections({});
    }

    QString currentFindString() const override { return {}; }
    QString completedFindString() const override { return {}; }

    Result findIncremental(const QString &txt, Utils::FindFlags findFlags) override
    {
        if (txt.isEmpty()) {
            clearHighlights();
            return NotFound;
        }

        if (m_incrementalStart.first == nullptr) {
            if (auto *browser = topmostVisibleBrowser()) {
                QWidget *viewport = m_view->viewport();
                const int browserTopInViewport = browser->mapTo(viewport, QPoint(0, 0)).y();
                const QPoint visibleTopInBrowser(0, qMax(0, -browserTopInViewport));
                m_incrementalStart = {browser, browser->cursorForPosition(visibleTopInBrowser)};
            }
        }

        Result result = findText(txt, findFlags, true);
        highlightAll(result == Found ? txt : QString(), findFlags);
        return result;
    }

    Result findStep(const QString &txt, Utils::FindFlags findFlags) override
    {
        if (txt.isEmpty())
            return NotFound;
        return findText(txt, findFlags, false);
    }

private:
    QList<Utils::MarkdownBrowser *> browsers() const
    {
        return m_view->findChildren<Utils::MarkdownBrowser *>();
    }

    Utils::MarkdownBrowser *topmostVisibleBrowser() const
    {
        QWidget *viewport = m_view->viewport();
        const QRect viewportRect = viewport->rect();
        Utils::MarkdownBrowser *topmost = nullptr;
        int topmostY = std::numeric_limits<int>::max();
        for (auto *browser : browsers()) {
            const QRect browserRect(browser->mapTo(viewport, QPoint(0, 0)), browser->size());
            if (browserRect.intersects(viewportRect) && browserRect.top() < topmostY) {
                topmostY = browserRect.top();
                topmost = browser;
            }
        }
        return topmost;
    }

    static QRegularExpression searchRegex(const QString &txt, Utils::FindFlags findFlags)
    {
        return QRegularExpression(
            (findFlags & Utils::FindRegularExpression) ? txt : QRegularExpression::escape(txt),
            (findFlags & Utils::FindCaseSensitively) ? QRegularExpression::NoPatternOption
                                                     : QRegularExpression::CaseInsensitiveOption);
    }

    static QTextDocument::FindFlags toDocFlags(Utils::FindFlags findFlags)
    {
        QTextDocument::FindFlags flags;
        if (findFlags & Utils::FindWholeWords)
            flags |= QTextDocument::FindWholeWords;
        return flags;
    }

    QTextCursor findInBrowser(
        const Utils::MarkdownBrowser *browser,
        const QString &txt,
        int startPos,
        Utils::FindFlags findFlags,
        QTextDocument::FindFlags docFlags)
    {
        if (startPos < 0)
            startPos = findFlags & Utils::FindBackward ? browser->document()->characterCount() - 1 : 0;
        return browser->document()->find(searchRegex(txt, findFlags), startPos, docFlags);
    }

    Result findText(const QString &txt, Utils::FindFlags findFlags, bool incremental)
    {
        const QList<Utils::MarkdownBrowser *> allBrowsers = browsers();
        const int count = allBrowsers.size();
        if (count == 0)
            return NotFound;

        const bool backward = findFlags & Utils::FindBackward;
        QTextDocument::FindFlags docFlags = toDocFlags(findFlags);
        if (backward)
            docFlags |= QTextDocument::FindBackward;

        // Determine starting browser and position
        int startIdx = -1;

        auto findIn = [&](int browserIndex, int startPos = -1) {
            Utils::MarkdownBrowser *browser = allBrowsers[browserIndex];
            const QTextCursor found = findInBrowser(browser, txt, startPos, findFlags, docFlags);

            if (found.isNull())
                return false;

            m_currentResult = {browser, found};
            browser->setTextCursor(found);
            browser->ensureCursorVisible();
            // Scroll the message view to make this browser visible
            m_view->ensureWidgetVisible(browser);
            return true;
        };

        if (incremental && m_incrementalStart.first != nullptr) {
            if (startIdx = allBrowsers.indexOf(m_incrementalStart.first); startIdx >= 0) {
                int startPos = backward ? m_incrementalStart.second.selectionEnd()
                                        : m_incrementalStart.second.selectionStart();
                if (findIn(startIdx, startPos))
                    return Found;
                startIdx = (backward ? startIdx - 1 + count : startIdx + 1) % count;
            }
        } else if (!incremental && m_currentResult.first != nullptr) {
            if (startIdx = allBrowsers.indexOf(m_currentResult.first); startIdx >= 0) {
                int startPos = backward ? m_currentResult.second.selectionStart()
                                        : m_currentResult.second.selectionEnd();
                if (findIn(startIdx, startPos))
                    return Found;
                startIdx = (backward ? startIdx - 1 + count : startIdx + 1) % count;
            }
        }


        if (startIdx < 0)
            startIdx = backward ? allBrowsers.size() - 1 : 0;

        // Search from current position, then wrap around
        for (int i = 0; i < count; ++i) {
            const int idx = backward ? (startIdx - i + count) % count : (startIdx + i) % count;
            if (findIn(idx))
                return Found;
        }

        m_currentResult = {nullptr, QTextCursor()};
        return NotFound;
    }

    AcpMessageView *m_view;
    QPair<Utils::MarkdownBrowser *, QTextCursor> m_currentResult;
    QPair<Utils::MarkdownBrowser *, QTextCursor> m_incrementalStart;
};

// ---------------------------------------------------------------------------
// AcpMessageView
// ---------------------------------------------------------------------------

static const char SETTINGS_THOUGHTS_VISIBLE[] = "acpclient/thoughtsVisible";

QString formatTokenCount(int tokens)
{
    if (tokens >= 1000000) {
        //: %1 is a token count in millions, e.g. "1.2M"
        return Tr::tr("%L1M").arg(tokens / 1000000.0, 0, 'f', 1);
    }
    if (tokens >= 1000) {
        //: %1 is a token count in thousands, e.g. "12.5k"
        return Tr::tr("%L1k").arg(tokens / 1000.0, 0, 'f', 1);
    }
    return QString::number(tokens);
}

// What a turn did to the context, which a compaction can also shrink, so the
// figure carries its sign.
static QString contextDeltaText(int contextDelta)
{
    const QLocale locale = QLocale::system();
    const QString sign = contextDelta < 0 ? locale.negativeSign() : locale.positiveSign();
    return Tr::tr("%1 context").arg(sign + formatTokenCount(qAbs(contextDelta)));
}

static Utils::StyleHelper::TextFormat statsTextFormat()
{
    return {Utils::Theme::Token_Text_Muted, Utils::StyleHelper::UiElementCaption};
}

void applyStatsFormat(QLabel *label)
{
    Utils::StyleHelper::applyTf(label, statsTextFormat());
}

// Stats shown inside the conversation follow the chat font scale.
static void applyChatStatsFormat(QLabel *label)
{
    setChatTextFormat(label, statsTextFormat());
}

AcpMessageView::AcpMessageView(QWidget *parent)
    : QScrollArea(parent)
{
    setChatFont(this);
    setChatSpacing(this);
    enableChatZoom(this);
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_container = new QWidget(this);
    m_layout = new QVBoxLayout(m_container);
    m_layout->setContentsMargins(PaddingHXl, PaddingHXl, PaddingHXl, PaddingHXl);
    m_layout->setSpacing(GapVL);

    auto *trailingRow = new QWidget(m_container);
    auto *trailingLayout = new QHBoxLayout(trailingRow);
    trailingLayout->setContentsMargins(0, 0, 0, 0);
    trailingLayout->setSpacing(GapHS);

    m_progressIndicator = new Utils::ProgressIndicator(
        Utils::ProgressIndicatorSize::Small, trailingRow);
    m_progressIndicator->setVisible(false);
    trailingLayout->addWidget(m_progressIndicator);

    m_elapsedLabel = new QLabel(trailingRow);
    m_elapsedLabel->setVisible(false);
    QFont elapsedFont = QApplication::font();
    elapsedFont.setPointSizeF(elapsedFont.pointSizeF() * 0.9);
    elapsedFont.setFamily(QStringLiteral("monospace"));
    setChatFont(m_elapsedLabel, elapsedFont);
    trailingLayout->addWidget(m_elapsedLabel);

    m_usageLabel = new QLabel(trailingRow);
    m_usageLabel->setObjectName("liveUsage");
    m_usageLabel->setVisible(false);
    applyChatStatsFormat(m_usageLabel);
    trailingLayout->addWidget(m_usageLabel);

    trailingLayout->addStretch();

    m_layout->addWidget(trailingRow);
    m_layout->addStretch();

    m_elapsedTimer = new QElapsedTimer();
    m_progressUpdateTimer = new QTimer(this);
    m_progressUpdateTimer->setInterval(1000);
    connect(m_progressUpdateTimer, &QTimer::timeout, this, &AcpMessageView::updateElapsedTimeLabel);

    setWidget(m_container);

    // Subagents are listed apart from the transcript, and their transcripts
    // are shown on a page of their own. The chat panel places both.
    m_subagentList = new SubagentList(this);
    m_subagentPage = new SubagentPage(this);
    m_subagentPage->hide();
    connect(m_subagentPage->backButton(), &QAbstractButton::clicked,
            this, &AcpMessageView::closeSubagent);
    connect(m_subagentPage->cancelButton(), &QAbstractButton::clicked, this, [this] {
        const auto it = m_subagents.find(m_shownSubagent);
        QTC_ASSERT(it != m_subagents.end(), return);
        it->cancelRequested = true;
        refreshSubagent(m_shownSubagent);
        emit subagentCancelRequested(m_shownSubagent);
    });

    Utils::Aggregation::aggregate({this, new MessageViewFindSupport(this)});

    // Track whether user has scrolled up to suppress auto-scroll
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        m_autoScroll = (value >= verticalScrollBar()->maximum() - 10);
    });
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
        if (!sessionPickerActive())
            scrollToBottom();
    });

    m_thoughtsVisible = Core::ICore::settings()->value(SETTINGS_THOUGHTS_VISIBLE, true).toBool();
}

// The list and the page of the subagents may live in the layout of the chat
// panel, but the subagents in them belong to this view.
AcpMessageView::~AcpMessageView()
{
    delete m_subagentList;
    delete m_subagentPage;
    delete m_elapsedTimer;
}

void AcpMessageView::setThoughtsVisible(bool visible)
{
    if (m_thoughtsVisible == visible)
        return;
    m_thoughtsVisible = visible;
    Core::ICore::settings()->setValue(SETTINGS_THOUGHTS_VISIBLE, visible);
    for (ThoughtWidget *w : std::as_const(m_thoughtWidgets))
        w->setVisible(visible);
    for (const SubagentEntry &entry : std::as_const(m_subagents)) {
        if (entry.view)
            entry.view->setThoughtsVisible(visible);
    }
}

void AcpMessageView::setTurnStatsVisible(bool visible)
{
    if (m_turnStatsVisible == visible)
        return;
    m_turnStatsVisible = visible;
    for (QLabel *label : std::as_const(m_turnStatsLabels))
        label->setVisible(visible);
}

void AcpMessageView::setAgentIconUrl(const QString &iconUrl)
{
    m_agentIconUrl = iconUrl;
}

void AcpMessageView::setPrompting(bool prompting)
{
    m_prompting = prompting;
    if (!prompting) {
        m_sentUserMessage = nullptr;
        placeUnreferencedTerminals();
    }
    if (prompting) {
        m_elapsedTimer->restart();
        updateElapsedTimeLabel();
        m_progressUpdateTimer->start();
    } else {
        m_progressUpdateTimer->stop();
        // Tool calls the agent reports as running in the background outlive
        // the turn and are still updated after it.
        for (auto it = m_toolCallDetailWidgets.constBegin();
             it != m_toolCallDetailWidgets.constEnd(); ++it) {
            if (m_backgroundToolCalls.contains(it.key()) || m_subagentCards.contains(it.key()))
                continue;
            if (it.value()->status() == ToolCallStatus::in_progress
                || it.value()->status() == ToolCallStatus::pending) {
                it.value()->applyStatus(ToolCallStatus::failed);
                if (auto *group = m_toolCallGroups.value(it.key()))
                    group->trackStatus(it.key(), ToolCallStatus::failed);
            }
        }
    }
    m_progressIndicator->setVisible(prompting);
    m_elapsedLabel->setVisible(prompting);
    m_usageLabel->setVisible(prompting && !m_usageLabel->text().isEmpty());
}

void AcpMessageView::setLiveUsage(std::optional<int> contextDelta)
{
    if (!contextDelta) {
        m_usageLabel->clear();
        m_usageLabel->setVisible(false);
        return;
    }
    m_usageLabel->setText(contextDeltaText(*contextDelta));
    m_usageLabel->setVisible(m_prompting);
}

void AcpMessageView::addTurnStats(int contextDelta, const std::optional<double> &costDelta,
                                  const QString &currency)
{
    QStringList parts;
    if (contextDelta != 0)
        parts << contextDeltaText(contextDelta);
    if (costDelta && *costDelta > 0)
        parts << QString("%1 %2").arg(QLocale::system().toString(*costDelta, 'f', 4), currency);
    parts << elapsedTimeText();

    auto *label = new QLabel(parts.join(QString(" %1 ").arg(QChar(0x00b7))), m_container);
    label->setObjectName("turnStats");
    applyChatStatsFormat(label);
    label->setVisible(m_turnStatsVisible);
    m_turnStatsLabels.append(label);
    addWidget(label);
}

void AcpMessageView::clear()
{
    const bool hadPendingRequests = hasPendingRequests();

    // The agent blocks on requests it has not been answered. Their widgets are
    // about to go away, so answer them here - clear() also runs on session
    // switch, where the handlers stay alive and would keep the ids pending.
    for (const auto &pending : std::as_const(m_pendingPermissionRequests))
        emit permissionCancelled(pending.first);
    for (const auto &pending : std::as_const(m_pendingElicitationRequests))
        emit elicitationCancelled(pending.first);

    // Remove all widgets except the trailing elapsed label and bottom stretch
    while (m_layout->count() > 2) {
        QLayoutItem *item = m_layout->takeAt(0);
        if (item->widget())
            delete item->widget();
        delete item;
    }

    m_currentAgentWidget = nullptr;
    m_currentThoughtWidget = nullptr;
    m_currentToolCallGroup = nullptr;
    m_currentAuthWidget = nullptr;
    m_thoughtWidgets.clear();
    m_turnStatsLabels.clear();
    m_toolCallDetailWidgets.clear();
    m_pendingPermissionRequests.clear();
    m_pendingElicitationRequests.clear();
    m_toolCallGroups.clear();
    m_terminalWidgets.clear();
    m_compactionWidgets.clear();
    m_planWidgets.clear();
    closeSubagent();
    for (const SubagentEntry &entry : std::as_const(m_subagents)) {
        delete entry.row;
        delete entry.view;
    }
    m_subagents.clear();
    if (m_subagentList)
        m_subagentList->updateSummary(0, 0);
    m_sessionMessageWidgets.clear();
    m_backgroundSubagents.clear();
    m_backgroundToolCalls.clear();
    m_subagentCards.clear();
    m_terminalToolCalls.clear();
    qDeleteAll(m_unplacedTerminals);
    m_unplacedTerminals.clear();
    m_userMessages.clear();
    m_sentUserMessage = nullptr;
    m_lastSentUserMessage = nullptr;
    m_sentMessageIds.clear();
    m_sessionPicker = nullptr;
    m_autoScroll = true;

    if (hadPendingRequests)
        emit pendingRequestsChanged();
}

// Shows a prompt the user just sent. The first user message the agent
// reports while that prompt's turn runs is taken to be the agent's copy of it
// and is not shown again. This message keeps the text the user typed, as the
// copy also holds the context that was added to the prompt.
void AcpMessageView::addUserMessage(const QString &text,
                                    const QList<UserMessageAttachment> &attachments)
{
    // A prompt goes to the main agent, so its answer is shown.
    closeSubagent();
    delete m_retryButton;
    m_sentUserMessage = createUserMessage(text);
    for (const UserMessageAttachment &attachment : attachments)
        m_sentUserMessage->addAttachment(attachment);
    m_lastSentUserMessage = m_sentUserMessage;
    m_autoScroll = true; // reset auto-scroll when user sends a message to ensure they see the response
    scrollToBottom();
}

void AcpMessageView::appendUserMessageText(const QString &messageId, const QString &text)
{
    bool isNew = false;
    if (UserMessageWidget *message = userMessage(messageId, &isNew)) {
        if (isNew)
            message->setText(text);
        else
            message->appendText(text);
    }
    scrollToBottom();
}

// Without text, only claims the sent prompt or a message that exists already.
void AcpMessageView::setUserMessageText(const QString &messageId,
                                        const std::optional<QString> &text)
{
    if (!text && !m_sentUserMessage && !m_userMessages.contains(messageId))
        return;
    bool isNew = false;
    UserMessageWidget *message = userMessage(messageId, &isNew);
    if (message && text)
        message->setText(*text);
    scrollToBottom();
}

UserMessageWidget *AcpMessageView::createUserMessage(const QString &text)
{
    if (!m_prompting)
        placeUnreferencedTerminals();
    finishAgentMessage();
    finishToolCallGroup();
    auto *msg = new UserMessageWidget(m_container);
    msg->setText(text);
    addWidget(wrapWithSpacer(msg, Qt::AlignRight));
    return msg;
}

// Returns nullptr for the agent's copy of the sent prompt, whose text is not
// shown. Sets *isNew when the message was created for this call.
UserMessageWidget *AcpMessageView::userMessage(const QString &messageId, bool *isNew)
{
    if (m_sentMessageIds.contains(messageId))
        return nullptr;
    if (UserMessageWidget *message = m_userMessages.value(messageId)) {
        *isNew = false;
        return message;
    }
    if (m_sentUserMessage) {
        m_sentUserMessage = nullptr;
        if (!messageId.isEmpty())
            m_sentMessageIds.insert(messageId);
        return nullptr;
    }
    *isNew = true;
    UserMessageWidget *message = createUserMessage({});
    if (!messageId.isEmpty())
        m_userMessages.insert(messageId, message);
    return message;
}

void AcpMessageView::appendAgentText(const QString &text)
{
    if (m_currentThoughtWidget)
        m_currentThoughtWidget->setCollapsed(true);
    m_currentThoughtWidget = nullptr;
    finishToolCallGroup();
    if (!m_currentAgentWidget) {
        m_currentAgentWidget = new AgentMessageWidget(m_container);
        m_currentAgentWidget->appendText(text);
        addWidget(wrapWithSpacer(m_currentAgentWidget, Qt::AlignLeft));
    } else {
        m_currentAgentWidget->appendText(text);
    }
}

void AcpMessageView::appendAgentThought(const QString &text)
{
    if (text.isEmpty())
        return;
    if (!m_currentThoughtWidget) {
        finishAgentMessage();
        finishToolCallGroup();
        m_currentThoughtWidget = new ThoughtWidget(text, m_container);
        m_currentThoughtWidget->setVisible(m_thoughtsVisible);
        m_thoughtWidgets.append(m_currentThoughtWidget);
        addWidget(m_currentThoughtWidget);
    } else {
        m_currentThoughtWidget->appendText(text);
    }
}

ToolCallGroupWidget *AcpMessageView::ensureToolCallGroup()
{
    if (!m_currentToolCallGroup) {
        m_currentToolCallGroup = new ToolCallGroupWidget(m_container);
        addWidget(m_currentToolCallGroup);
    }
    return m_currentToolCallGroup;
}

void AcpMessageView::finishToolCallGroup()
{
    if (m_currentToolCallGroup) {
        m_currentToolCallGroup->updateSummary();
        m_currentToolCallGroup = nullptr;
    }
}

void AcpMessageView::updateToolCall(const ToolCallUpdate &update)
{
    // A subagent session permits no mutations beyond those its parent grants.
    if (m_parentView && update.capabilities().has_value()) {
        updateToolCall(ToolCallUpdate(update).capabilities(std::nullopt));
        return;
    }
    // The card of a permission request in the root view follows the tool call.
    if (m_parentView && update.status().has_value()) {
        AcpMessageView *root = rootView();
        const QString cardId = m_sessionId + '/' + update.toolCallId();
        if (root != this && root->m_toolCallDetailWidgets.contains(cardId))
            root->updateToolCall(ToolCallUpdate().toolCallId(cardId).status(*update.status()));
    }
    // Tool calls are created by the first update for an unseen tool call id.
    ToolCallDetailWidget *detail = m_toolCallDetailWidgets.value(update.toolCallId());
    if (!detail) {
        finishAgentMessage();
        QString title = update.title().asOptional().value_or(QString());
        if (title.isEmpty())
            title = update.name().asOptional().value_or(Tr::tr("Tool Call"));
        auto *group = ensureToolCallGroup();
        group->trackStatus(update.toolCallId(),
                           update.status().asOptional().value_or(ToolCallStatus::in_progress));
        group->trackTitle(update.toolCallId(), title);
        m_toolCallGroups[update.toolCallId()] = group;
        detail = createToolCallDetail(update, group);
        embedTerminals(detail, update);
        return;
    }
    detail->updateContent(update);
    embedTerminals(detail, update);
    if (auto *group = m_toolCallGroups.value(update.toolCallId())) {
        if (update.status().has_value())
            group->trackStatus(update.toolCallId(), *update.status());
        if (update.title().has_value())
            group->trackTitle(update.toolCallId(), *update.title());
    }
}

ToolCallDetailWidget *AcpMessageView::createToolCallDetail(const ToolCallUpdate &toolCall,
                                                           ToolCallGroupWidget *group)
{
    auto *detail = new ToolCallDetailWidget(
        toolCall, [this](const QString &sessionId) { return sessionDisplayName(sessionId); },
        group);
    detail->setContentMaxWidth(contentMaxWidth());
    group->addChildWidget(detail);
    m_toolCallDetailWidgets[toolCall.toolCallId()] = detail;
    connect(detail, &ToolCallDetailWidget::cancelRequested,
            this, [this, toolCallId = toolCall.toolCallId()] {
        emit toolCallCancelRequested(toolCallId);
    });
    return detail;
}

// A terminal is shown inside the first tool call that references it. Its
// state may arrive before that reference does.
void AcpMessageView::embedTerminals(ToolCallDetailWidget *detail, const ToolCallUpdate &update)
{
    if (!update.content().has_value())
        return;
    for (const ToolCallContent &content : *update.content()) {
        const auto *reference = std::get_if<Terminal>(&content);
        if (!reference)
            continue;
        TerminalDisplayWidget *terminal = ensureTerminalWidget(reference->terminalId());
        if (m_unplacedTerminals.removeOne(terminal)) {
            detail->addContentWidget(terminal);
            terminal->show();
            m_terminalToolCalls.insert(reference->terminalId(), update.toolCallId());
        }
    }
}

// Terminals no tool call referenced are shown on their own: at the end of a
// turn or of a replayed history, or before a user message outside a turn.
void AcpMessageView::placeUnreferencedTerminals()
{
    if (m_unplacedTerminals.isEmpty())
        return;
    finishAgentMessage();
    finishToolCallGroup();
    for (TerminalDisplayWidget *terminal : std::as_const(m_unplacedTerminals)) {
        addWidget(terminal);
        terminal->show();
    }
    m_unplacedTerminals.clear();
}

TerminalDisplayWidget *AcpMessageView::ensureTerminalWidget(const QString &terminalId)
{
    TerminalDisplayWidget *terminal = m_terminalWidgets.value(terminalId);
    if (!terminal) {
        terminal = new TerminalDisplayWidget(terminalId, m_container);
        terminal->setObjectName("terminal");
        connect(terminal->cancelButton(), &QAbstractButton::clicked, this, [this, terminalId] {
            emit terminalCancelRequested(terminalId);
        });
        terminal->hide();
        m_terminalWidgets[terminalId] = terminal;
        m_unplacedTerminals.append(terminal);
    }
    return terminal;
}

void AcpMessageView::updateTerminal(const TerminalUpdate &update)
{
    if (m_parentView && update.capabilities().has_value()) {
        updateTerminal(TerminalUpdate(update).capabilities(std::nullopt));
        return;
    }
    TerminalDisplayWidget *terminal = ensureTerminalWidget(update.terminalId());
    if (update.command().has_value())
        terminal->setCommand(*update.command());
    if (update.output().has_value())
        terminal->setOutput(QByteArray::fromBase64(update.output()->data().toLatin1()));
    else if (update.output().isNull())
        terminal->setOutput({});
    if (update.exitStatus().has_value())
        terminal->setExited(update.exitStatus()->exitCode().asOptional());
    if (!update.size().isAbsent())
        terminal->setSize(update.size().asOptional());
    if (const auto &capabilities = update.capabilities(); !capabilities.isAbsent())
        terminal->setCancellable(capabilities.has_value() && capabilities->cancel().has_value());
}

void AcpMessageView::appendTerminalOutput(const TerminalOutputChunk &chunk)
{
    ensureTerminalWidget(chunk.terminalId())
        ->appendOutput(QByteArray::fromBase64(chunk.data().toLatin1()));
}

static QString planId(const PlanUpdateContent &plan)
{
    if (const auto *items = std::get_if<PlanItems>(&plan))
        return items->planId();
    if (const auto *markdown = std::get_if<PlanMarkdown>(&plan))
        return markdown->planId();
    return {};
}

// An update replaces the plan with the same ID in place, so the plan keeps its
// position in the transcript while the agent works through it.
void AcpMessageView::updatePlan(const PlanUpdate &plan)
{
    if (std::holds_alternative<QJsonObject>(plan.plan()))
        return;
    const QString id = planId(plan.plan());
    PlanWidget *widget = m_planWidgets.value(id);
    if (!widget) {
        finishAgentMessage();
        finishToolCallGroup();
        widget = new PlanWidget(m_container);
        widget->setObjectName("plan");
        m_planWidgets.insert(id, widget);
        addWidget(widget);
    }
    widget->setPlan(plan.plan());
}

void AcpMessageView::removePlan(const PlanRemoved &removal)
{
    delete m_planWidgets.take(removal.planId());
}

void AcpMessageView::addPermissionRequest(const QJsonValue &id,
                                           const RequestPermissionRequest &request)
{
    // The request is answered in this transcript, so it is shown.
    closeSubagent();
    finishAgentMessage();

    ToolCallUpdate toolCall;
    if (request.subject().has_value()) {
        if (const auto *subject = std::get_if<ToolCallPermissionSubject>(&*request.subject()))
            toolCall = subject->toolCall();
    }
    // A subagent asks in the chat of its parent, under its own name. Its tool
    // call IDs are unique only within its own session.
    if (AcpMessageView *subagentView = findSubagentView(request.sessionId())) {
        if (!toolCall.toolCallId().isEmpty()) {
            subagentView->updateToolCall(toolCall);
            toolCall.toolCallId(request.sessionId() + '/' + toolCall.toolCallId());
            toolCall.capabilities(std::nullopt);
            m_subagentCards.insert(toolCall.toolCallId());
        }
        toolCall.title(Tr::tr("%1: %2").arg(sessionDisplayName(request.sessionId()),
                                            toolCall.title().asOptional().value_or(
                                                request.title())));
    }
    if (toolCall.toolCallId().isEmpty())
        toolCall.toolCallId(QStringLiteral("permission-%1").arg(m_toolCallDetailWidgets.size()));
    if (!toolCall.title().has_value())
        toolCall.title(request.title());
    if (!toolCall.status().has_value())
        toolCall.status(ToolCallStatus::pending);
    const QString toolCallId = toolCall.toolCallId();
    const QString title = toolCall.title().asOptional().value_or(QString());

    // Ensure a detail widget exists for this tool call so we can inline the controls.
    ToolCallDetailWidget *detail = m_toolCallDetailWidgets.value(toolCallId);
    ToolCallGroupWidget *group = m_toolCallGroups.value(toolCallId);
    if (!detail) {
        if (!group)
            group = ensureToolCallGroup();
        group->trackStatus(toolCallId,
                           toolCall.status().asOptional().value_or(ToolCallStatus::pending));
        if (!title.isEmpty())
            group->trackTitle(toolCallId, title);
        m_toolCallGroups[toolCallId] = group;
        detail = createToolCallDetail(toolCall, group);
    }
    if (group)
        group->setCollapsed(false);

    const QList<PermissionOption> options = request.options();
    const bool hasRejectOption = Utils::anyOf(
        options, Utils::equal(&PermissionOption::kind, PermissionOptionKind::reject_once));
    detail->addPermissionControls(options, /*addDenyFallback=*/!hasRejectOption);

    m_pendingPermissionRequests.append({id, detail});
    emit pendingRequestsChanged();

    connect(detail, &ToolCallDetailWidget::permissionOptionSelected, this,
            [this, id, detail, options](const QString &optionId) {
                const auto it = std::find_if(options.begin(), options.end(),
                                             [&](const PermissionOption &o) {
                                                 return o.optionId() == optionId;
                                             });
                const bool accepted = it != options.end()
                                      && (it->kind() == PermissionOptionKind::allow_once
                                          || it->kind() == PermissionOptionKind::allow_always);
                const QString name = it != options.end() ? it->name() : optionId;
                detail->resolvePermission(name, accepted);
                m_pendingPermissionRequests.removeIf(
                    [&id](const auto &entry) { return entry.first == id; });
                emit pendingRequestsChanged();
                emit permissionOptionSelected(id, optionId);
            });
    connect(detail, &ToolCallDetailWidget::permissionCancelled, this,
            [this, id, detail] {
                detail->resolvePermission(Tr::tr("Denied"), false);
                m_pendingPermissionRequests.removeIf(
                    [&id](const auto &entry) { return entry.first == id; });
                emit pendingRequestsChanged();
                emit permissionCancelled(id);
            });
}

void AcpMessageView::cancelPermissionRequest(const QJsonValue &id)
{
    const auto it = std::find_if(m_pendingPermissionRequests.begin(), m_pendingPermissionRequests.end(),
                                  [&id](const auto &entry) { return entry.first == id; });
    if (it == m_pendingPermissionRequests.end())
        return;

    it->second->resolvePermission(Tr::tr("Cancelled"), false);
    m_pendingPermissionRequests.erase(it);
    emit pendingRequestsChanged();
}

void AcpMessageView::addElicitationRequest(const QJsonValue &id, const ElicitationRequest &request)
{
    // The request is answered in this transcript, so it is shown.
    closeSubagent();
    finishAgentMessage();
    finishToolCallGroup();

    auto *widget = new ElicitationWidget(request, m_container);
    addWidget(widget);
    m_pendingElicitationRequests.append({id, widget});
    emit pendingRequestsChanged();

    const auto drop = [this, id] {
        m_pendingElicitationRequests.removeIf(
            [&id](const auto &entry) { return entry.first == id; });
        emit pendingRequestsChanged();
    };
    connect(widget, &ElicitationWidget::accepted, this,
            [this, id, drop](const QJsonObject &content) {
                drop();
                emit elicitationAccepted(id, content);
            });
    connect(widget, &ElicitationWidget::declined, this, [this, id, drop] {
        drop();
        emit elicitationDeclined(id);
    });
}

void AcpMessageView::cancelElicitationRequest(const QJsonValue &id)
{
    const auto it = std::find_if(m_pendingElicitationRequests.begin(),
                                 m_pendingElicitationRequests.end(),
                                 [&id](const auto &entry) { return entry.first == id; });
    if (it == m_pendingElicitationRequests.end())
        return;
    it->second->resolve(Tr::tr("Cancelled"));
    m_pendingElicitationRequests.erase(it);
    emit pendingRequestsChanged();
}

void AcpMessageView::completeElicitationRequest(const QJsonValue &id)
{
    const auto it = std::find_if(m_pendingElicitationRequests.begin(),
                                 m_pendingElicitationRequests.end(),
                                 [&id](const auto &entry) { return entry.first == id; });
    if (it == m_pendingElicitationRequests.end())
        return;
    it->second->resolve(Tr::tr("Completed"));
    m_pendingElicitationRequests.erase(it);
    emit pendingRequestsChanged();
}

void AcpMessageView::addAuthenticationRequest(const QList<Acp::V2::AuthMethod> &methods)
{
    finishAgentMessage();
    finishToolCallGroup();

    m_currentAuthWidget = new AuthenticationWidget(methods, m_container);
    connect(m_currentAuthWidget, &AuthenticationWidget::authenticateRequested,
            this, &AcpMessageView::authenticateRequested);
    addWidget(m_currentAuthWidget);
    emit pendingRequestsChanged();
}

void AcpMessageView::showAuthenticationError(const QString &error)
{
    if (m_currentAuthWidget)
        m_currentAuthWidget->showError(error);
}

void AcpMessageView::resolveAuthentication()
{
    if (m_currentAuthWidget) {
        m_currentAuthWidget->setResolved();
        m_currentAuthWidget = nullptr;
        emit pendingRequestsChanged();
    }
}

bool AcpMessageView::hasPendingRequests() const
{
    return m_currentAuthWidget || !m_pendingPermissionRequests.isEmpty()
           || !m_pendingElicitationRequests.isEmpty();
}

SessionPickerWidget *AcpMessageView::addSessionPicker()
{
    finishAgentMessage();
    finishToolCallGroup();

    m_sessionPicker = new SessionPickerWidget(m_container);
    addWidget(m_sessionPicker);
    return m_sessionPicker;
}

CollapsibleFrame *AcpMessageView::addInfoMessage(const QString &html, Utils::InfoLabelType type,
                                                 const QString &objectName)
{
    finishAgentMessage();
    finishToolCallGroup();

    auto *widget = new CollapsibleFrame(m_container);
    widget->setObjectName(objectName);
    widget->setFrameShape(QFrame::NoFrame);
    widget->setCollapsible(false);

    auto *label = new Utils::InfoLabel(html, type, widget);
    label->setFilled(true);
    label->setElideMode(Qt::ElideNone);
    label->setTextFormat(Qt::RichText);
    label->setWordWrap(true);
    widget->headerLayout()->addWidget(label, 1);

    addWidget(widget);
    return widget;
}

void AcpMessageView::addErrorMessage(const QString &text)
{
    addInfoMessage(QStringLiteral("<b>Error:</b> %1").arg(text.toHtmlEscaped()),
                   Utils::InfoLabelType::Error, {});
}

// Only the most recent failed prompt can be retried, until the next prompt.
// The agent's copy of the resent prompt is not shown, as for the original.
void AcpMessageView::addPromptError(const QString &text, bool retryable)
{
    CollapsibleFrame *widget
        = addInfoMessage(QStringLiteral("<b>Error:</b> %1").arg(text.toHtmlEscaped()),
                         Utils::InfoLabelType::Error, "promptError");
    delete m_retryButton;
    if (!retryable)
        return;
    auto *button = new Utils::QtcButton(Tr::tr("Retry"), Utils::QtcButton::SmallSecondary,
                                        widget);
    button->setToolTip(Tr::tr("Send the prompt again. An agent that already received it "
                              "does not add it a second time."));
    widget->headerLayout()->addWidget(button);
    m_retryButton = button;
    connect(button, &QAbstractButton::clicked, this, [this, button] {
        button->deleteLater();
        m_sentUserMessage = m_lastSentUserMessage.data();
        emit retryPromptRequested();
    });
}

void AcpMessageView::addNotice(const Notice &notice)
{
    Utils::InfoLabelType type = Utils::InfoLabelType::Information;
    switch (notice.severity()) {
    case NoticeSeverity::info:    type = Utils::InfoLabelType::Information; break;
    case NoticeSeverity::warning: type = Utils::InfoLabelType::Warning; break;
    case NoticeSeverity::error:   type = Utils::InfoLabelType::Error; break;
    }
    QString html = QStringLiteral("<b>%1</b>").arg(notice.title().toHtmlEscaped());
    if (const QString description = notice.description().asOptional().value_or(QString());
        !description.isEmpty()) {
        html += QStringLiteral("<br>") + description.toHtmlEscaped();
    }
    addInfoMessage(html, type, QStringLiteral("notice"));
}

// Reports why the agent ended a turn where the conversation does not show it.
// An error is reported with its message by the adapter.
void AcpMessageView::addStopReason(const QString &stopReason)
{
    QString text;
    if (stopReason == QLatin1String("max_tokens"))
        text = Tr::tr("The agent stopped because it reached its token limit.");
    else if (stopReason == QLatin1String("max_turn_requests"))
        text = Tr::tr("The agent stopped because it reached its limit of requests per turn.");
    else if (stopReason == QLatin1String("refusal"))
        text = Tr::tr("The agent refused to continue.");
    if (!text.isEmpty()) {
        addInfoMessage(text.toHtmlEscaped(), Utils::InfoLabelType::Warning,
                       QStringLiteral("stopReason"));
    }
}

CompactionWidget *AcpMessageView::ensureCompactionWidget(const QString &compactionId)
{
    CompactionWidget *widget = m_compactionWidgets.value(compactionId);
    if (!widget) {
        finishAgentMessage();
        finishToolCallGroup();
        widget = new CompactionWidget(m_container);
        widget->setObjectName("compaction");
        m_compactionWidgets.insert(compactionId, widget);
        addWidget(widget);
    }
    return widget;
}

void AcpMessageView::updateCompaction(const CompactionUpdate &update)
{
    CompactionWidget *widget = ensureCompactionWidget(update.compactionId());
    if (!update.error().isAbsent())
        widget->setError(update.error().asOptional().value_or(QString()));
    if (update.status().has_value())
        widget->setStatus(*update.status());
    else if (update.status().isNull())
        widget->setStatus(CompactionStatus::in_progress);
    if (update.summary().has_value()) {
        QString summary;
        for (const ContentBlock &block : *update.summary())
            summary += contentText(block);
        widget->setSummary(summary);
    } else if (update.summary().isNull()) {
        widget->setSummary({});
    }
}

void AcpMessageView::appendCompactionSummary(const CompactionSummaryChunk &chunk)
{
    ensureCompactionWidget(chunk.compactionId())->appendSummary(contentText(chunk.content()));
}

void AcpMessageView::applySessionUpdate(const SessionUpdate &update)
{
    const QString &kind = update.kind();
    if (kind == QLatin1String("agent_message_chunk")) {
        if (const auto *chunk = update.get<ContentChunk>()) {
            if (const auto *textBlock = std::get_if<TextContent>(&chunk->content()))
                appendAgentText(textBlock->text());
        }
    } else if (kind == QLatin1String("agent_thought_chunk")) {
        if (const auto *chunk = update.get<ContentChunk>()) {
            if (const auto *textBlock = std::get_if<TextContent>(&chunk->content()))
                appendAgentThought(textBlock->text());
        }
    } else if (kind == QLatin1String("user_message_chunk")) {
        if (const auto *chunk = update.get<ContentChunk>()) {
            if (const auto *textBlock = std::get_if<TextContent>(&chunk->content()))
                appendUserMessageText(chunk->messageId(), textBlock->text());
        }
    } else if (kind == QLatin1String("agent_message")) {
        // Whole-message upsert; approximated by starting a fresh message
        // with the replacement content.
        if (const auto *message = update.get<AgentMessage>()) {
            finishAgentMessage();
            const QString text = joinedContentText(message->content().asOptional().value_or(
                QList<ContentBlock>()));
            if (!text.isEmpty())
                appendAgentText(text);
        }
    } else if (kind == QLatin1String("agent_thought")) {
        if (const auto *thought = update.get<AgentThought>()) {
            const QString text = joinedContentText(thought->content().asOptional().value_or(
                QList<ContentBlock>()));
            if (!text.isEmpty())
                appendAgentThought(text);
        }
    } else if (kind == QLatin1String("user_message")) {
        if (const auto *message = update.get<UserMessage>()) {
            // Content without text keeps what is shown, such as the sent prompt.
            const QString text = joinedContentText(message->content().asOptional().value_or(
                QList<ContentBlock>()));
            setUserMessageText(message->messageId(),
                               text.isEmpty() ? std::nullopt : std::make_optional(text));
        }
    } else if (kind == QLatin1String("tool_call_update")) {
        if (const auto *toolCall = update.get<ToolCallUpdate>())
            updateToolCall(*toolCall);
    } else if (kind == QLatin1String("tool_call_content_chunk")) {
        // Chunks append a single content item to the tool call.
        if (const auto *chunk = update.get<ToolCallContentChunk>()) {
            ToolCallUpdate append;
            append.toolCallId(chunk->toolCallId());
            append.content(QList<ToolCallContent>{chunk->content()});
            updateToolCall(append);
        }
    } else if (kind == QLatin1String("terminal_update")) {
        if (const auto *terminal = update.get<TerminalUpdate>())
            updateTerminal(*terminal);
    } else if (kind == QLatin1String("terminal_output_chunk")) {
        if (const auto *chunk = update.get<TerminalOutputChunk>())
            appendTerminalOutput(*chunk);
    } else if (kind == QLatin1String("plan_update")) {
        if (const auto *plan = update.get<PlanUpdate>())
            updatePlan(*plan);
    } else if (kind == QLatin1String("plan_removed")) {
        if (const auto *removal = update.get<PlanRemoved>())
            removePlan(*removal);
    } else if (kind == QLatin1String("notice")) {
        if (const auto *notice = update.get<Notice>())
            addNotice(*notice);
    } else if (kind == QLatin1String("compaction_update")) {
        if (const auto *compaction = update.get<CompactionUpdate>())
            updateCompaction(*compaction);
    } else if (kind == QLatin1String("compaction_summary_chunk")) {
        if (const auto *chunk = update.get<CompactionSummaryChunk>())
            appendCompactionSummary(*chunk);
    } else if (kind == QLatin1String("state_update")) {
        if (const auto *state = update.get<StateUpdate>()) {
            // An omitted or null list means the agent does not report
            // background work, not that none is running.
            const Patch<QList<BackgroundWork>> background = std::visit(
                [](const auto &s) -> Patch<QList<BackgroundWork>> {
                    if constexpr (std::is_same_v<std::decay_t<decltype(s)>, QJsonObject>)
                        return {};
                    else
                        return s.background();
                },
                *state);
            if (background.has_value())
                setBackgroundWork(*background);
            emit stateReported(*state);
        }
    } else if (kind == QLatin1String("subagent_update")) {
        if (const auto *subagent = update.get<SubagentUpdate>())
            updateSubagent(*subagent);
    } else if (kind == QLatin1String("session_message")) {
        if (const auto *message = update.get<SessionMessage>())
            updateSessionMessage(*message);
    } else if (kind == QLatin1String("session_message_chunk")) {
        if (const auto *chunk = update.get<SessionMessageChunk>())
            appendSessionMessage(*chunk);
    }
}

// The view of a subagent session. Subagents of subagents are managed by the
// view of the main session, like all others.
void AcpMessageView::setSubagentOf(AcpMessageView *parentView, AcpMessageView *rootView,
                                   const QString &sessionId)
{
    m_parentView = parentView;
    m_rootView = rootView;
    m_sessionId = sessionId;
    delete m_subagentList;
    delete m_subagentPage;
}

AcpMessageView *AcpMessageView::rootView()
{
    return m_rootView ? m_rootView.data() : this;
}

const AcpMessageView *AcpMessageView::rootView() const
{
    return m_rootView ? m_rootView.data() : this;
}

void AcpMessageView::setSessionId(const QString &sessionId)
{
    m_sessionId = sessionId;
}

AcpMessageView *AcpMessageView::findSubagentView(const QString &sessionId) const
{
    const AcpMessageView *root = rootView();
    const auto it = root->m_subagents.constFind(sessionId);
    return it == root->m_subagents.cend() ? nullptr : it->view.data();
}

QString AcpMessageView::sessionDisplayName(const QString &sessionId) const
{
    if (sessionId == m_sessionId)
        return Tr::tr("this session");
    if (m_parentView && sessionId == m_parentView->m_sessionId)
        return Tr::tr("the parent session");
    const AcpMessageView *root = rootView();
    const auto it = root->m_subagents.constFind(sessionId);
    if (it != root->m_subagents.cend())
        return it->displayTitle();
    return Tr::tr("another session");
}

// The first update announces the subagent, later ones patch what is shown.
void AcpMessageView::updateSubagent(const SubagentUpdate &update)
{
    AcpMessageView *root = rootView();
    if (root != this) {
        root->applySubagentUpdate(update, this);
        return;
    }
    applySubagentUpdate(update, this);
}

void AcpMessageView::applySubagentUpdate(const SubagentUpdate &update, AcpMessageView *parentView)
{
    const QString sessionId = update.sessionId();
    auto it = m_subagents.find(sessionId);
    if (it == m_subagents.end()) {
        SubagentEntry entry;
        entry.parentView = parentView;
        entry.inBackground = parentView->m_backgroundSubagents.contains(sessionId);
        entry.view = new AcpMessageView(m_subagentPage->viewParent());
        entry.view->setSubagentOf(parentView, this, sessionId);
        m_subagentPage->addView(entry.view);
        connect(entry.view, &AcpMessageView::stateReported,
                this, [this, sessionId](const StateUpdate &state) {
            setSubagentState(sessionId, state);
        });
        auto *row = new SubagentRow([this, sessionId] { openSubagent(sessionId); },
                                    m_subagentList);
        m_subagentList->addRow(row);
        entry.row = row;
        it = m_subagents.insert(sessionId, entry);
    }
    if (!update.title().isAbsent())
        it->title = update.title().asOptional().value_or(QString());
    if (!update.description().isAbsent())
        it->description = update.description().asOptional().value_or(QString());
    if (!update.capabilities().isAbsent()) {
        it->cancellable = update.capabilities().has_value()
                          && update.capabilities()->cancel().has_value();
    }
    if (!update.state().isAbsent())
        setSubagentState(sessionId, update.state().asOptional());
    else
        refreshSubagent(sessionId);
}

void AcpMessageView::setSubagentState(const QString &sessionId,
                                      const std::optional<StateUpdate> &state)
{
    const auto it = m_subagents.find(sessionId);
    QTC_ASSERT(it != m_subagents.end(), return);
    it->unknown = state && (std::holds_alternative<UnknownStateUpdate>(*state)
                            || std::holds_alternative<QJsonObject>(*state));
    if (!it->unknown)
        it->state = state;
    it->cancelRequested = false;
    // Idle ends the turn of the subagent, like the end of a prompt.
    if (it->isIdle() && it->view) {
        it->view->finishAgentMessage();
        it->view->placeUnreferencedTerminals();
    }
    refreshSubagent(sessionId);
}

void AcpMessageView::refreshSubagent(const QString &sessionId)
{
    const auto it = m_subagents.constFind(sessionId);
    QTC_ASSERT(it != m_subagents.cend(), return);
    if (auto *row = static_cast<SubagentRow *>(it->row.data()))
        row->setEntry(*it);
    if (m_shownSubagent == sessionId)
        m_subagentPage->setEntry(*it);
    const int running = int(std::count_if(m_subagents.cbegin(), m_subagents.cend(),
                                          [](const SubagentEntry &entry) {
                                              return entry.isRunning();
                                          }));
    m_subagentList->updateSummary(int(m_subagents.size()), running);
}

void AcpMessageView::openSubagent(const QString &sessionId)
{
    AcpMessageView *root = rootView();
    const auto it = root->m_subagents.constFind(sessionId);
    QTC_ASSERT(it != root->m_subagents.cend(), return);
    root->m_shownSubagent = sessionId;
    root->m_subagentPage->showEntry(*it);
    emit root->subagentShown(sessionId);
}

void AcpMessageView::closeSubagent()
{
    AcpMessageView *root = rootView();
    if (root->m_shownSubagent.isEmpty())
        return;
    root->m_shownSubagent.clear();
    emit root->subagentShown({});
}

QWidget *AcpMessageView::subagentList() const
{
    return m_subagentList;
}

QWidget *AcpMessageView::subagentPage() const
{
    return m_subagentPage;
}

QString AcpMessageView::shownSubagent() const
{
    return rootView()->m_shownSubagent;
}

void AcpMessageView::updateBackgroundSubagents()
{
    AcpMessageView *root = rootView();
    for (auto it = root->m_subagents.begin(); it != root->m_subagents.end(); ++it) {
        if (it->parentView != this)
            continue;
        it->inBackground = m_backgroundSubagents.contains(it.key());
        root->refreshSubagent(it.key());
    }
}

SessionMessageWidget *AcpMessageView::ensureSessionMessageWidget(const QString &messageId)
{
    SessionMessageWidget *widget = m_sessionMessageWidgets.value(messageId);
    if (!widget) {
        finishAgentMessage();
        finishToolCallGroup();
        widget = new SessionMessageWidget(m_container);
        widget->setObjectName("sessionMessage");
        widget->setContentMaxWidth(contentMaxWidth());
        connect(widget->openButton(), &QAbstractButton::clicked, this, [this, widget] {
            openSubagent(widget->subagent());
        });
        m_sessionMessageWidgets.insert(messageId, widget);
        addWidget(widget);
        updateSessionMessageHeader(widget);
    }
    return widget;
}

void AcpMessageView::updateSessionMessageHeader(SessionMessageWidget *widget)
{
    const QString &sender = widget->senderSessionId;
    const QString &recipient = widget->recipientSessionId;
    QString header;
    if (!recipient.isEmpty() && (sender.isEmpty() || sender == m_sessionId)) {
        header = Tr::tr("Message to %1").arg(sessionDisplayName(recipient));
    } else if (!sender.isEmpty() && (recipient.isEmpty() || recipient == m_sessionId)) {
        header = Tr::tr("Message from %1").arg(sessionDisplayName(sender));
    } else if (!sender.isEmpty()) {
        header = Tr::tr("Message from %1 to %2")
                     .arg(sessionDisplayName(sender), sessionDisplayName(recipient));
    } else {
        header = Tr::tr("Message");
    }
    widget->setHeader(header);

    const QString counterpart = sender.isEmpty() || sender == m_sessionId ? recipient : sender;
    widget->setSubagent(findSubagentView(counterpart) ? counterpart : QString());
}

// The participants and the content of a message are patched by upserts, and
// its chunks may arrive before them.
void AcpMessageView::updateSessionMessage(const SessionMessage &message)
{
    SessionMessageWidget *widget = ensureSessionMessageWidget(message.messageId());
    if (!message.senderSessionId().isAbsent())
        widget->senderSessionId = message.senderSessionId().asOptional().value_or(QString());
    if (!message.recipientSessionId().isAbsent())
        widget->recipientSessionId = message.recipientSessionId().asOptional().value_or(QString());
    if (!message.content().isAbsent()) {
        widget->setText(joinedContentText(
            message.content().asOptional().value_or(QList<ContentBlock>())));
    }
    updateSessionMessageHeader(widget);
}

void AcpMessageView::appendSessionMessage(const SessionMessageChunk &chunk)
{
    ensureSessionMessageWidget(chunk.messageId())->appendText(contentText(chunk.content()));
}

void AcpMessageView::setBackgroundWork(const QList<BackgroundWork> &work)
{
    m_backgroundToolCalls.clear();
    m_backgroundSubagents.clear();
    for (const BackgroundWork &item : work) {
        if (const auto *toolCall = std::get_if<BackgroundToolCall>(&item)) {
            m_backgroundToolCalls.insert(toolCall->toolCallId());
        } else if (const auto *terminal = std::get_if<BackgroundTerminal>(&item)) {
            // Process-backed work is listed as its terminal only, so the tool
            // call showing that terminal keeps running with it.
            const QString toolCallId = m_terminalToolCalls.value(terminal->terminalId());
            if (!toolCallId.isEmpty())
                m_backgroundToolCalls.insert(toolCallId);
        } else if (const auto *subagent = std::get_if<BackgroundSubagent>(&item)) {
            m_backgroundSubagents.insert(subagent->sessionId());
        }
    }
    updateBackgroundSubagents();
}

void AcpMessageView::finishAgentMessage()
{
    if (m_currentAgentWidget)
        m_currentAgentWidget->flush();
    m_currentAgentWidget = nullptr;
    if (m_currentThoughtWidget)
        m_currentThoughtWidget->setCollapsed(true);
    m_currentThoughtWidget = nullptr;
}

void AcpMessageView::scrollToBottom()
{
    if (m_autoScroll)
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
}

bool AcpMessageView::sessionPickerActive() const
{
    return m_sessionPicker && m_sessionPicker->isVisibleTo(m_container);
}

QWidget *AcpMessageView::wrapWithSpacer(QWidget *widget, Qt::Alignment side)
{
    auto *row = new QWidget(m_container);
    auto *hbox = new QHBoxLayout(row);
    hbox->setContentsMargins(0, 0, 0, 0);
    hbox->setSpacing(GapHM);
    // Widget takes as much space as it needs (Preferred) but won't grow
    // beyond its sizeHint (Maximum). The expanding spacer absorbs the rest.
    widget->setSizePolicy(QSizePolicy::Maximum, widget->sizePolicy().verticalPolicy());
    if (side == Qt::AlignRight) {
        hbox->addSpacerItem(new QSpacerItem(60, 0, QSizePolicy::MinimumExpanding));
        hbox->addWidget(widget);
    } else {
        auto *avatar = new AvatarWidget(row);
        Utils::onResultReady(AcpSettings::iconForUrl(m_agentIconUrl), this, [avatar](const QIcon &icon){
            avatar->setIcon(icon);
        });
        hbox->addWidget(avatar, 0, Qt::AlignTop);
        hbox->addWidget(widget);
        hbox->addSpacerItem(new QSpacerItem(60, 0, QSizePolicy::MinimumExpanding));
    }
    return row;
}

void AcpMessageView::addWidget(QWidget *widget)
{
    // Insert before the trailing elapsed label and the bottom stretch
    m_layout->insertWidget(m_layout->count() - 2, widget);
}

int AcpMessageView::contentMaxWidth() const
{
    const QMargins m = m_layout->contentsMargins();
    // Subtract ToolCallGroupWidget body margins (one CollapsibleFrame level);
    // ToolCallDetailWidget subtracts its own body margins internally.
    constexpr int groupMargins = CollapsibleFrame::BodyMarginLeft
                                 + CollapsibleFrame::BodyMarginRight;
    return viewport()->width() - m.left() - m.right() - groupMargins;
}

void AcpMessageView::resizeEvent(QResizeEvent *event)
{
    QScrollArea::resizeEvent(event);
    const int maxW = contentMaxWidth();
    for (ToolCallDetailWidget *detail : std::as_const(m_toolCallDetailWidgets))
        detail->setContentMaxWidth(maxW);
    for (SessionMessageWidget *message : std::as_const(m_sessionMessageWidgets))
        message->setContentMaxWidth(maxW);
}

QString AcpMessageView::elapsedTimeText() const
{
    const int secs = m_elapsedTimer->elapsed() / 1000;
    const int minutes = secs / 60;
    return minutes ? Tr::tr("%1:%2 minutes")
                         .arg(minutes)
                         .arg(QString::number(secs % 60).rightJustified(2, '0'))
                   : Tr::tr("%n second(s)", nullptr, secs);
}

void AcpMessageView::updateElapsedTimeLabel()
{
    m_elapsedLabel->setText(elapsedTimeText());
}

} // namespace AcpClient::Internal

#include "acpmessageview.moc"
