// Copyright (C) 2024 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "markdownbrowser.h"

#include "algorithm.h"
#include "async.h"
#include "fadingindicator.h"
#include "mimeutils.h"
#include "movie.h"
#include "networkaccessmanager.h"
#include "qtdesignwidgets.h"
#include "stringutils.h"
#include "stylehelper.h"
#include "textutils.h"
#include "theme/theme.h"
#include "utilsicons.h"
#include "utilstr.h"

#include <QtTaskTree/QNetworkReplyWrapper>
#include <QtTaskTree/QSingleTaskTreeRunner>

#include <QBuffer>
#include <QCache>
#include <QClipboard>
#include <QDesktopServices>
#include <QMimeData>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextDocumentWriter>
#include <QTextList>
#include <QTextObjectInterface>
#include <QTextTable>
#include <QTimer>

#include <algorithm>

using namespace QtTaskTree;

namespace Utils {

using namespace StyleHelper;

static constexpr TextFormat contentTF{Theme::Token_Text_Default,
                                      StyleHelper::UiElement::UiElementBody2};

static constexpr std::array<TextFormat, 6> markdownHeadingFormats{
    TextFormat{contentTF.themeColor, StyleHelper::UiElement::UiElementH4},
    TextFormat{contentTF.themeColor, StyleHelper::UiElement::UiElementH5},
    TextFormat{contentTF.themeColor, StyleHelper::UiElement::UiElementH6Capital},
    TextFormat{contentTF.themeColor, StyleHelper::UiElement::UiElementH6Capital},
    TextFormat{contentTF.themeColor, StyleHelper::UiElement::UiElementH6Capital},
    TextFormat{contentTF.themeColor, StyleHelper::UiElement::UiElementH6Capital},
};

static constexpr int MinimumSizeBlocks = 5;

static QTextDocument *highlightText(const QString &code, const QString &language)
{
    auto mimeTypes = mimeTypesForFileName("file." + language);

    QString mimeType = mimeTypes.isEmpty() ? "text/" + language : mimeTypes.first().name();

    auto document = Utils::Text::highlightCode(code, mimeType);
    if (document.isFinished())
        return document.result();
    document.cancel();
    QTextDocument *doc = new QTextDocument;
    doc->setPlainText(code);
    return doc;
}

static QStringList defaultCodeFontFamilies()
{
    return {"Menlo", "Source Code Pro", "Monospace", "Courier"};
}

static constexpr int kCopyIconSize = 16;
static constexpr int kCopyButtonPadding = 4;
static constexpr int kCopyButtonMargin = 2;

enum { CollapsedBlockProperty = QTextFormat::UserProperty };

static QIcon copyIcon(bool isCopied)
{
    static QIcon clickedIcon = Utils::Icons::OK.icon();
    static QIcon unclickedIcon = Utils::Icons::COPY.icon();
    return isCopied ? clickedIcon : unclickedIcon;
}

class AnimatedImageHandler : public QObject, public QTextObjectInterface
{
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)

public:
    class Entry
    {
    public:
        using Pointer = std::shared_ptr<Entry>;

        Entry(const QByteArray &data)
        {
            if (data.isEmpty())
                return;

            buffer.setData(data);
            movie.setDevice(&buffer);
            if (movie.isValid()) {
                if (!movie.frameRect().isValid())
                    movie.jumpToFrame(0);
            }

            moveToThread(nullptr);
        }

        void moveToThread(QThread *thread)
        {
            buffer.moveToThread(thread);
            movie.moveToThread(thread);
        }

        QBuffer buffer;
        QtcMovie movie;
    };

public:
    AnimatedImageHandler(
        QObject *parent,
        std::function<void()> redraw,
        std::function<void(const QString &name)> scheduleLoad)
        : QObject(parent)
        , m_redraw(redraw)
        , m_scheduleLoad(scheduleLoad)
        , m_entries(1024 * 1024 * 10) // 10 MB max image cache size
    {}

    static Entry::Pointer makeEntry(const QByteArray &data, qsizetype maxSize)
    {
        // If the image is larger than what we allow in our cache,
        // we still want to create an entry, but one with an empty image.
        // So we clear it here, but still create the entry, so the painter can
        // correctly show the "broken image" placeholder instead.
        if (data.size() > maxSize)
            return std::make_shared<Entry>(QByteArray());

        return std::make_shared<Entry>(data);
    }

    QSize getImageSize(const QTextImageFormat &format)
    {
        QSize result = Utils::Icons::UNKNOWN_FILE.icon().actualSize(QSize(16, 16));
        QString name = format.name();

        Entry::Pointer *entryPtr = m_entries.object(name);
        if (!entryPtr) {
            m_scheduleLoad(name);
            return result;
        }

        Entry::Pointer entry = *entryPtr;

        if (entry->movie.isValid()) {
            if (!entry->movie.frameRect().isValid())
                entry->movie.jumpToFrame(0);
            result = entry->movie.frameRect().size();
        }

        return result;
    }

    QSize getSize(QTextDocument *doc, const QTextImageFormat &format)
    {
        QSize size = getImageSize(format);
        int effectiveMaxWidth = (doc->pageSize().width() - 2 * doc->documentMargin());

        if (size.width() > effectiveMaxWidth) {
            // image is bigger than effectiveMaxWidth, scale it down
            size.setHeight(effectiveMaxWidth * (size.height() / qreal(size.width())));
            size.setWidth(effectiveMaxWidth);
        }

        return size;
    }

    QSizeF intrinsicSize(QTextDocument *doc, int pos, const QTextFormat &format) override
    {
        Q_UNUSED(pos);
        return getSize(doc, format.toImageFormat());
    }

    void drawObject(
        QPainter *painter,
        const QRectF &rect,
        QTextDocument *document,
        int posInDocument,
        const QTextFormat &format) override
    {
        Q_UNUSED(document)
        Q_UNUSED(posInDocument)

        const QString name = format.toImageFormat().name();
        Entry::Pointer *entryPtr = m_entries.object(name);

        painter->setRenderHints(QPainter::SmoothPixmapTransform);

        if (!entryPtr) {
            constexpr QStringView themeScheme(u"theme://");
            constexpr QStringView iconScheme(u"icon://");

            QVariant resource = document->resource(QTextDocument::ImageResource, name);
            if (resource.isValid()) {
                const QImage img = qvariant_cast<QImage>(resource);
                if (!img.isNull()) {
                    painter->drawImage(rect, img);
                    return;
                }
            } else if (name.startsWith(themeScheme)) {
                const QIcon icon = QIcon::fromTheme(name.mid(themeScheme.length()));
                if (!icon.isNull()) {
                    painter->drawPixmap(
                        rect.toRect(),
                        icon.pixmap(rect.size().toSize(), painter->device()->devicePixelRatioF()));
                    return;
                }
            } else if (name.startsWith(iconScheme)) {
                std::optional<Icon> icon = Icons::fromString(name.mid(iconScheme.length()));
                if (icon) {
                    painter->drawPixmap(rect.toRect(), icon->pixmap());
                    return;
                }
            }

            painter->drawPixmap(
                rect.toRect(), Utils::Icons::UNKNOWN_FILE.icon().pixmap(rect.size().toSize()));
        } else if (!(*entryPtr)->movie.isValid())
            painter->drawPixmap(rect.toRect(), m_brokenImage.pixmap(rect.size().toSize()));
        else
            painter->drawImage(rect, (*entryPtr)->movie.currentImage());
    }

    void set(const QString &name, const QByteArray &data)
    {
        set(name, makeEntry(data, m_entries.maxCost()));
    }

    void set(const QString &name, const Entry::Pointer &entry)
    {
        entry->moveToThread(thread());

        if (entry->movie.frameCount() > 1) {
            connect(&entry->movie, &QtcMovie::frameChanged, this, [this]() { m_redraw(); });
            entry->movie.start();
        }
        const qint64 size = qMax(1, entry->buffer.size());

        if (size > m_entries.maxCost()) {
            return;
        }

        Entry::Pointer *entryPtr = new Entry::Pointer(entry);
        if (m_entries.insert(name, entryPtr, size))
            m_redraw();
    }

    void setMaximumCacheSize(qsizetype maxSize) { m_entries.setMaxCost(maxSize); }
    qsizetype maximumCacheSize() const { return m_entries.maxCost(); }

private:
    std::function<void()> m_redraw;
    std::function<void(const QString &)> m_scheduleLoad;
    QCache<QString, Entry::Pointer> m_entries;

    const Icon ErrorCloseIcon = Utils::Icon({{":/utils/images/close.png", Theme::IconsErrorColor}});

    const QIcon m_brokenImage = Icon::combinedIcon(
        {Utils::Icons::UNKNOWN_FILE.icon(), ErrorCloseIcon.icon()});
};

class AnimatedDocument : public QTextDocument
{
public:
    AnimatedDocument(QObject *parent = nullptr)
        : QTextDocument(parent)
        , m_imageHandler(
              this,
              [this]() { documentLayout()->update(); },
              [this](const QString &name) { scheduleLoad(QUrl(name)); })
    {
        connect(this, &QTextDocument::documentLayoutChanged, this, [this]() {
            documentLayout()->registerHandler(QTextFormat::ImageObject, &m_imageHandler);
        });

        connect(this, &QTextDocument::contentsChanged, this, [this]() {
            if (m_urlsToLoad.isEmpty())
                return;

            if (m_imageLoaderTree.isRunning()) {
                if (!m_needsToRestartLoading)
                    return;
                m_imageLoaderTree.cancel();
            }

            m_needsToRestartLoading = false;

            const bool isBaseHttp = m_basePath.scheme() == QStringLiteral("http")
                                    || m_basePath.scheme() == QStringLiteral("https");

            const auto isRemoteUrl = [isBaseHttp](const QUrl &url) {
                return url.scheme() == "http" || url.scheme() == "https"
                       || (url.isRelative() && isBaseHttp);
            };

            const auto isLocalUrl = [this, isRemoteUrl](const QUrl &url) {
                QVariant res = this->resource(QTextDocument::ImageResource, url);
                if (res.isValid())
                    return false;

                if (url.scheme() == "qrc")
                    return true;

                if (!url.scheme().isEmpty())
                    return false;

                if (!m_basePath.isEmpty() && !isRemoteUrl(url))
                    return true;

                return false;
            };

            QSet<QUrl> remoteUrls = Utils::filtered(m_urlsToLoad, isRemoteUrl);
            QSet<QUrl> localUrls = Utils::filtered(m_urlsToLoad, isLocalUrl);

            if (!m_loadRemoteImages)
                remoteUrls.clear();

            const Storage<QByteArray> remoteData;

            const ListIterator remoteIterator(Utils::toList(remoteUrls));
            const ListIterator localIterator(Utils::toList(localUrls));

            auto onQuerySetup =
                [this, remoteIterator, base = m_basePath.toUrl()](QNetworkReplyWrapper &query) {
                    QUrl url = *remoteIterator;
                    if (url.isRelative())
                        url = base.resolved(url);

                    QNetworkRequest request(url);
                    if (m_requestHook)
                        m_requestHook(&request);

                    query.setRequest(request);
                    query.setNetworkAccessManager(m_networkAccessManager);
                };

            auto onQueryDone = [this, remoteIterator, remoteData](const QNetworkReplyWrapper &query, DoneWith result) {
                if (result == DoneWith::Cancel)
                    return;
                m_urlsToLoad.remove(query.reply()->url());

                if (result == DoneWith::Success) {
                    *remoteData = query.reply()->readAll();
                } else {
                    m_imageHandler.set(remoteIterator->toString(), QByteArray{});
                    markContentsDirty(0, this->characterCount());
                }
            };

            using EntryPointer = AnimatedImageHandler::Entry::Pointer;

            auto onMakeEntrySetup = [remoteData, maxSize = m_imageHandler.maximumCacheSize()](
                                        Async<EntryPointer> &async) {
                async.setConcurrentCallData(
                    [](const QByteArray &data, qsizetype maxSize) {
                        return AnimatedImageHandler::makeEntry(data, maxSize);
                    },
                    *remoteData,
                    maxSize);
            };

            auto onMakeEntryDone =
                [this, remoteIterator](const Async<EntryPointer> &async) {
                    EntryPointer result = async.result();
                    if (result) {
                        m_imageHandler.set(remoteIterator->toString(), result);
                        markContentsDirty(0, this->characterCount());
                    }
                };

            auto onLocalSetup =
                [localIterator, basePath = m_basePath, maxSize = m_imageHandler.maximumCacheSize()](
                    Async<EntryPointer> &async) {
                    const QUrl url = *localIterator;
                    async.setConcurrentCallData(
                        [](QPromise<EntryPointer> &promise,
                           const FilePath &basePath,
                           const QUrl &url,
                           qsizetype maxSize) {
                            if (url.scheme() == "qrc") {
                                QFile f(":" + url.path());
                                if (!f.open(QIODevice::ReadOnly))
                                    return;

                                promise.addResult(
                                    AnimatedImageHandler::makeEntry(f.readAll(), maxSize));
                                return;
                            }

                            const FilePath path = basePath.resolvePath(url.path());
                            auto data = path.fileContents();
                            if (!data || promise.isCanceled())
                                return;

                            promise.addResult(AnimatedImageHandler::makeEntry(*data, maxSize));
                        },
                        basePath,
                        url,
                        maxSize);
                };

            auto onLocalDone = [localIterator, this](const Async<EntryPointer> &async) {
                if (!async.isResultAvailable())
                    return;

                EntryPointer result = async.result();
                if (result)
                    m_imageHandler.set(localIterator->toString(), std::move(result));
            };

            // clang-format off
            const Group recipe {
                parallel,
                For (remoteIterator) >> Do {
                    Group {
                        remoteData,
                        QNetworkReplyWrapperTask{onQuerySetup, onQueryDone},
                        AsyncTask<EntryPointer>(onMakeEntrySetup, onMakeEntryDone)
                    } || successItem
                },
                For (localIterator) >> Do {
                    AsyncTask<EntryPointer>(onLocalSetup, onLocalDone) || successItem
                }
            };
            // clang-format on

            m_imageLoaderTree.start(recipe);
        });
    }

    void scheduleLoad(const QUrl &url)
    {
        m_urlsToLoad.insert(url);
        m_needsToRestartLoading = true;
    }

    void setBasePath(const FilePath &filePath) { m_basePath = filePath; }
    void setAllowRemoteImages(bool allow) { m_loadRemoteImages = allow; }

    void setNetworkAccessManager(QNetworkAccessManager *nam) { m_networkAccessManager = nam; }
    void setRequestHook(const MarkdownBrowser::RequestHook &hook) { m_requestHook = hook; }
    void setMaximumCacheSize(qsizetype maxSize) { m_imageHandler.setMaximumCacheSize(maxSize); }

private:
    AnimatedImageHandler m_imageHandler;
    QSet<QUrl> m_urlsToLoad;
    bool m_needsToRestartLoading = false;
    bool m_loadRemoteImages = false;
    QSingleTaskTreeRunner m_imageLoaderTree;
    FilePath m_basePath;
    std::function<void(QNetworkRequest *)> m_requestHook;
    QNetworkAccessManager *m_networkAccessManager = NetworkAccessManager::instance();
};

static bool isBlankLine(QStringView line)
{
    return std::all_of(line.cbegin(), line.cend(), [](QChar c) { return c.isSpace(); });
}

// The characters a backslash can escape in Markdown. QChar::isPunct() is not
// the same set: '<' and '=' are symbols to it.
static bool isAsciiPunctuation(QChar c)
{
    static const QLatin1StringView punctuation(R"(!"#$%&'()*+,-./:;<=>?@[\]^_`{|}~)");
    return punctuation.contains(c);
}

// Leading spaces of a block, capped at the 3 that keep it out of indented code.
static qsizetype blockIndent(QStringView line)
{
    qsizetype indent = 0;
    while (indent < line.size() && indent < 3 && line.at(indent) == u' ')
        ++indent;
    return indent;
}

// The line without the '>' markers of the blockquotes it sits in, so that
// fences inside a blockquote are recognized as such.
static QStringView withoutBlockQuoteMarkers(QStringView line)
{
    for (;;) {
        const QStringView rest = line.mid(blockIndent(line));
        if (!rest.startsWith(u'>'))
            return line;
        line = rest.mid(1);
        if (line.startsWith(u' '))
            line = line.mid(1);
    }
}

static QStringView fenceOpener(QStringView line)
{
    line = withoutBlockQuoteMarkers(line);
    const qsizetype indent = blockIndent(line);
    if (indent >= line.size())
        return {};
    const QChar fenceChar = line.at(indent);
    if (fenceChar != u'`' && fenceChar != u'~')
        return {};
    qsizetype length = 0;
    while (indent + length < line.size() && line.at(indent + length) == fenceChar)
        ++length;
    if (length < 3)
        return {};
    // The info string of a backtick fence cannot contain a backtick, so a line
    // carrying another run of them holds an inline code span instead.
    if (fenceChar == u'`' && line.mid(indent + length).contains(u'`'))
        return {};
    return line.mid(indent, length);
}

static bool isFenceCloser(QStringView line, QStringView opener)
{
    line = withoutBlockQuoteMarkers(line);
    QStringView rest = line.mid(blockIndent(line));
    if (!rest.startsWith(opener))
        return false;
    rest = rest.mid(opener.size());
    qsizetype extra = 0;
    while (extra < rest.size() && rest.at(extra) == opener.at(0))
        ++extra;
    return isBlankLine(rest.mid(extra));
}

// Whether `line` starts a new block, which ends the paragraph before it - and
// with it any code span left open in that paragraph.
static bool startsNewBlock(QStringView line)
{
    if (isBlankLine(line))
        return true;
    if (!fenceOpener(line).isEmpty())
        return true;
    const QStringView rest = line.mid(blockIndent(line));
    const QChar first = rest.at(0);
    if (first == u'>')
        return true;
    if (first == u'#') {
        qsizetype level = 0;
        while (level < rest.size() && rest.at(level) == u'#')
            ++level;
        return level <= 6 && (level == rest.size() || rest.at(level).isSpace());
    }
    if (first == u'=') {
        // A setext heading underlines the paragraph above it, which ends it.
        return std::all_of(rest.cbegin(), rest.cend(), [](QChar c) {
            return c == u'=' || c.isSpace();
        });
    }
    if (first == u'_') {
        // Underscores only ever start a thematic break.
        qsizetype count = 0;
        for (const QChar c : rest) {
            if (c == u'_')
                ++count;
            else if (!c.isSpace())
                return false;
        }
        return count >= 3;
    }
    if (first == u'-' || first == u'+' || first == u'*') {
        // List markers as well as thematic breaks.
        return rest.size() == 1 || rest.at(1).isSpace()
               || std::all_of(rest.cbegin(), rest.cend(), [first](QChar c) {
                      return c == first || c.isSpace();
                  });
    }
    if (first.isDigit()) {
        qsizetype digits = 0;
        while (digits < rest.size() && rest.at(digits).isDigit())
            ++digits;
        return digits < rest.size() && (rest.at(digits) == u'.' || rest.at(digits) == u')')
               && (digits + 1 == rest.size() || rest.at(digits + 1).isSpace());
    }
    return false;
}

// Position after the backtick run closing the code span that starts with
// `runLength` backticks at `runStart`, or -1 if the span is not closed before
// the end of its paragraph.
static qsizetype codeSpanEnd(QStringView text, qsizetype runStart, qsizetype runLength)
{
    for (qsizetype pos = runStart + runLength; pos < text.size();) {
        const QChar c = text.at(pos);
        if (c == u'\n') {
            qsizetype lineEnd = text.indexOf(u'\n', pos + 1);
            if (lineEnd < 0)
                lineEnd = text.size();
            if (startsNewBlock(text.mid(pos + 1, lineEnd - pos - 1)))
                return -1;
            ++pos;
        } else if (c == u'`') {
            qsizetype length = 0;
            while (pos + length < text.size() && text.at(pos + length) == u'`')
                ++length;
            if (length == runLength)
                return pos + length;
            pos += length;
        } else {
            ++pos;
        }
    }
    return -1;
}

QString escapeMarkdownHtml(const QString &markdown)
{
    // Autolinks are the one construct where a bare '<' carries meaning outside
    // of code, so they are kept as they are.
    static const QRegularExpression autolink(QRegularExpression::anchoredPattern(
        R"(<(?:[A-Za-z][A-Za-z0-9+.\-]*:[^<>\s]*|[^\s<>@]+@[^\s<>@]+)>)"));

    const QStringView text(markdown);
    QString result;
    result.reserve(markdown.size());

    QStringView openFence;
    qsizetype pos = 0;
    while (pos < text.size()) {
        qsizetype lineEnd = text.indexOf(u'\n', pos);
        if (lineEnd < 0)
            lineEnd = text.size();
        const QStringView line = text.mid(pos, lineEnd - pos);

        if (!openFence.isEmpty()) {
            if (isFenceCloser(line, openFence))
                openFence = {};
            result += line;
        } else if (const QStringView opener = fenceOpener(line); !opener.isEmpty()) {
            openFence = opener;
            result += line;
        } else {
            qsizetype i = pos;
            while (i < lineEnd) {
                const QChar c = text.at(i);
                if (c == u'`') {
                    qsizetype length = 0;
                    while (i + length < text.size() && text.at(i + length) == u'`')
                        ++length;
                    const qsizetype spanEnd = codeSpanEnd(text, i, length);
                    if (spanEnd < 0) {
                        result += text.mid(i, length);
                        i += length;
                        continue;
                    }
                    result += text.mid(i, spanEnd - i);
                    i = spanEnd;
                    if (i > lineEnd) { // The span spilled over into later lines.
                        lineEnd = text.indexOf(u'\n', i);
                        if (lineEnd < 0)
                            lineEnd = text.size();
                    }
                    continue;
                }
                if (c == u'\\' && i + 1 < lineEnd && isAsciiPunctuation(text.at(i + 1))) {
                    // A backslash escape already keeps its '<' out of HTML.
                    result += text.mid(i, 2);
                    i += 2;
                    continue;
                }
                if (c == u'<') {
                    // An autolink holds neither whitespace nor another '<'
                    // before its '>', so only that stretch needs matching.
                    qsizetype close = i + 1;
                    while (close < lineEnd && text.at(close) != u'>' && text.at(close) != u'<'
                           && !text.at(close).isSpace()) {
                        ++close;
                    }
                    if (close < lineEnd && text.at(close) == u'>') {
                        const QStringView candidate = text.mid(i, close + 1 - i);
                        if (autolink.matchView(candidate).hasMatch()) {
                            result += candidate;
                            i = close + 1;
                            continue;
                        }
                    }
                    result += QLatin1String("&lt;");
                    ++i;
                    continue;
                }
                if (c == u'&') {
                    result += QLatin1String("&amp;");
                    ++i;
                    continue;
                }
                result += c;
                ++i;
            }
        }

        if (lineEnd < text.size())
            result += u'\n';
        pos = lineEnd + 1;
    }
    return result;
}

MarkdownBrowser::MarkdownBrowser(QWidget *parent)
    : QTextBrowser(parent)
    , m_enableCodeCopyButton(false)
{
    setFont(contentTF.font());
    m_defaultFontSize = font().pointSizeF();
    setOpenLinks(false);
    connect(this, &QTextBrowser::anchorClicked, this, &MarkdownBrowser::handleAnchorClicked);

    setDocument(new AnimatedDocument(this));
    connect(document()->documentLayout(),
            &QAbstractTextDocumentLayout::documentSizeChanged,
            this, &MarkdownBrowser::updateCopyButtonPositions);
    connect(document()->documentLayout(),
            &QAbstractTextDocumentLayout::update,
            this, &MarkdownBrowser::updateCopyButtonPositions);
}

void MarkdownBrowser::highlightCodeBlock(const QString &language, QTextBlock &block)
{
    const int startPos = block.position();
    // Find the end of the code block ...
    for (block = block.next(); block.isValid(); block = block.next()) {
        if (!block.blockFormat().hasProperty(QTextFormat::BlockCodeLanguage))
            break;
        if (language != block.blockFormat().stringProperty(QTextFormat::BlockCodeLanguage))
            break;
    }
    const int endPos = (block.isValid() ? block.position() : document()->characterCount()) - 1;

    // Get the text of the code block and erase it
    QTextCursor eraseCursor(document());
    eraseCursor.setPosition(startPos);
    eraseCursor.setPosition(endPos, QTextCursor::KeepAnchor);
    const QString code = eraseCursor.selectedText();
    eraseCursor.removeSelectedText();

    // Reposition the main cursor to startPos, to insert new content
    block = document()->findBlock(startPos);
    QTextCursor cursor(block);

    QTextFrameFormat frameFormat;
    frameFormat.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
    frameFormat.setBackground(creatorColor(Theme::Token_Background_Muted));
    frameFormat.setPadding(SpacingTokens::PaddingVS);
    frameFormat.setLeftMargin(SpacingTokens::PaddingVXs);
    frameFormat.setRightMargin(SpacingTokens::PaddingVXs);

    QTextFrame *frame = cursor.insertFrame(frameFormat);
    QTextCursor frameCursor(frame);

    if (m_enableCodeCopyButton) {
        QString copiableCode = code;
        copiableCode.replace(QChar::ParagraphSeparator, '\n');

        auto *button = new QtcButton(QString(), QtcButton::SmallGhost, viewport());
        button->setCursor(Qt::PointingHandCursor);
        const int size = currentButtonSize();
        const int iconPx = size - 2 * kCopyButtonPadding;
        button->setPixmap(copyIcon(false).pixmap(iconPx, iconPx));
        button->setFixedSize(size, size);
        button->show();
        m_codeBlocks.append({frame, copiableCode, button});

        connect(button, &QAbstractButton::clicked, this, [this, button] {
            const int px = currentButtonSize() - 2 * kCopyButtonPadding;
            for (CodeBlockEntry &e : m_codeBlocks) {
                if (e.button == button) {
                    Utils::setClipboardAndSelection(e.code);
                    e.button->setPixmap(copyIcon(true).pixmap(px, px));
                } else if (e.button) {
                    e.button->setPixmap(copyIcon(false).pixmap(px, px));
                }
            }
        });

        // Reserve vertical space at top of frame so first code line is not
        // covered by the overlay button.
        QTextBlockFormat firstBlockFormat = frameCursor.blockFormat();
        firstBlockFormat.setTopMargin(size + 2 * kCopyButtonMargin);
        frameCursor.setBlockFormat(firstBlockFormat);
    }

    std::unique_ptr<QTextDocument> codeDoc(highlightText(code, language));

    // Iterate each line in codeDoc and copy it out
    bool firstLine = true;
    for (auto tempBlock = codeDoc->begin(); tempBlock != codeDoc->end();
         tempBlock = tempBlock.next()) {
        // For each subsequent line, insert another block
        if (!firstLine) {
            QTextBlockFormat codeBlockFmt;
            codeBlockFmt.setAlignment(Qt::AlignLeft);
            frameCursor.insertBlock(codeBlockFmt);
        }
        firstLine = false;

        QTextCharFormat lineFormat = tempBlock.charFormat();
        lineFormat.setFontFamilies(defaultCodeFontFamilies());
        frameCursor.setCharFormat(lineFormat);

        auto formats = tempBlock.layout()->formats();
        frameCursor.insertText(tempBlock.text());
        frameCursor.block().layout()->setFormats(formats);
    }

    // insertFrame() leaves an empty block before and after the frame. Collapse them.
    QTextBlockFormat collapsedFormat;
    collapsedFormat.setLineHeight(SpacingTokens::GapVS, QTextBlockFormat::FixedHeight);
    collapsedFormat.setTopMargin(0);
    collapsedFormat.setBottomMargin(0);
    collapsedFormat.setProperty(CollapsedBlockProperty, true);
    for (const QTextBlock &emptyBlock : {frame->firstCursorPosition().block().previous(),
                                         frame->lastCursorPosition().block().next()}) {
        QTextCursor(emptyBlock).mergeBlockFormat(collapsedFormat);
    }

    // Leave the frame
    QTextCursor next = frame->lastCursorPosition();
    block = next.block();
}

QSize MarkdownBrowser::sizeHint() const
{
    return document()->size().toSize();
}
QSize MarkdownBrowser::minimumSizeHint() const
{
    //Lets use the size of the first few blocks as minimum size hint
    QTextBlock block = document()->begin();
    QRectF boundingRect;
    for (int i = 0; i < MinimumSizeBlocks && block.isValid(); ++i, block = block.next()) {
        QTextLayout *layout = block.layout();
        QRectF blockRect = layout->boundingRect();
        boundingRect.adjust(0, 0, 0, blockRect.height());
        boundingRect.setWidth(qMax(boundingRect.width(), blockRect.width()));
    }
    return boundingRect.size().toSize() + QTextBrowser::minimumSizeHint();
}

void MarkdownBrowser::setWheelZoomEnabled(bool enabled)
{
    m_isWheelZoomEnabled = enabled;
}

bool MarkdownBrowser::isWheelZoomEnabled() const
{
    return m_isWheelZoomEnabled;
}

void MarkdownBrowser::setMargins(const QMargins &margins)
{
    setViewportMargins(margins);
}

void MarkdownBrowser::setEnableCodeCopyButton(bool enable)
{
    m_enableCodeCopyButton = enable;
}

void MarkdownBrowser::setAllowEmbeddedHtml(bool allow)
{
    m_allowEmbeddedHtml = allow;
}

void MarkdownBrowser::setShowRulersForHeadings(bool show)
{
    m_showRulersForHeadings = show;
    viewport()->update();
}

void MarkdownBrowser::wheelEvent(QWheelEvent *event)
{
    if (!(event->modifiers() & Qt::ControlModifier)) {
        QTextBrowser::wheelEvent(event);
        return;
    }
    if (!m_isWheelZoomEnabled)
        return;

    const qreal deltaY = event->angleDelta().y() / 120.f;
    qreal step = 10.f * deltaY;
    // Ensure we always zoom a minimal step in-case the resolution is more than 16x
    if (step > 0 && step < 1)
        step = 1;
    else if (step < 0 && step > -1)
        step = -1;
    setScale((scale() * 100 + int(step)) / 100);
    showZoomIndicator();
}

void MarkdownBrowser::setScale(qreal scale)
{
    m_scale = qMax(0.1, scale); // min 10% scale
    withFixedTopPosition([this] {
        QFont f = font();
        f.setPointSizeF(m_defaultFontSize * m_scale);
        setFont(f);
    });
}

qreal MarkdownBrowser::scale() const
{
    return m_scale;
}

void MarkdownBrowser::increaseZoom()
{
    const int prev = qRound(scale() * 100);
    setScale((prev + 10 - prev % 10) / 100.0);
    showZoomIndicator();
}

void MarkdownBrowser::decreaseZoom()
{
    const int prev = qRound(scale() * 100);
    const int delta = prev % 10;
    setScale((prev - (delta == 0 ? 10 : delta)) / 100.0);
    showZoomIndicator();
}

void MarkdownBrowser::resetZoom()
{
    setScale(1);
    showZoomIndicator();
}

void MarkdownBrowser::showZoomIndicator()
{
    FadingIndicator::showText(
        this, Tr::tr("Zoom: %1%").arg(int(scale() * 100)), FadingIndicator::SmallText);
}

void MarkdownBrowser::setAllowRemoteImages(bool allow)
{
    static_cast<AnimatedDocument *>(document())->setAllowRemoteImages(allow);
}

void MarkdownBrowser::setNetworkAccessManager(QNetworkAccessManager *nam)
{
    static_cast<AnimatedDocument *>(document())->setNetworkAccessManager(nam);
}

void MarkdownBrowser::setRequestHook(const RequestHook &hook)
{
    static_cast<AnimatedDocument *>(document())->setRequestHook(hook);
}

void MarkdownBrowser::setMaximumCacheSize(qsizetype maxSize)
{
    static_cast<AnimatedDocument *>(document())->setMaximumCacheSize(maxSize);
}

/*!
    Returns the local file target of the Markdown link \a url.

    In addition to ordinary file URLs and relative paths, line and column suffixes
    understood by Link::fromString() and GitHub-style line fragments are supported.
    URLs with a non-file scheme return an invalid Link. A file name that QUrl
    interprets as a scheme, such as \c {file.cpp:12}, is accepted as well.
*/
Link MarkdownBrowser::fileLink(const QUrl &url)
{
    QString path;
    if (url.isLocalFile()) {
        path = url.toLocalFile();
    } else if (url.scheme().isEmpty() && !url.path().isEmpty()) {
        if (!url.authority().isEmpty())
            path = "//" + url.authority();
        path += url.path(QUrl::FullyDecoded);
    } else {
        const QString urlText = url.scheme() + ':' + url.path(QUrl::FullyDecoded);
        const Link lineLink = Link::fromString(urlText, true);
        const bool isWindowsPath = url.scheme().size() == 1 && urlText.size() > 2
                                   && urlText.at(1) == u':'
                                   && (urlText.at(2) == u'/' || urlText.at(2) == u'\\');
        const bool isFileNameInterpretedAsScheme = url.scheme().contains('.')
                                                   && lineLink.target.line > 0;
        if (!url.authority().isEmpty() || (!isWindowsPath && !isFileNameInterpretedAsScheme))
            return {};
        path = urlText;
    }

    static const QRegularExpression lineFragment(R"(^L(\d+)(?:-L?\d+)?$)");
    if (const QRegularExpressionMatch match
        = lineFragment.match(url.fragment(QUrl::FullyDecoded));
        match.hasMatch()) {
        return Link(FilePath::fromUserInput(path), match.captured(1).toInt(), 0);
    }

    return Link::fromString(path, true);
}

void MarkdownBrowser::handleAnchorClicked(const QUrl &link)
{
    if (const Link localFileLink = fileLink(link); localFileLink.hasValidTarget()) {
        emit openFileRequested(localFileLink);
        return;
    }

    if (link.scheme() == "http" || link.scheme() == "https")
        QDesktopServices::openUrl(link);

    if (link.hasFragment() && link.path().isEmpty() && link.scheme().isEmpty()) {
        // local anchor
        scrollToAnchor(link.fragment(QUrl::FullyEncoded));
    }
}

void MarkdownBrowser::setBasePath(const FilePath &filePath)
{
    static_cast<AnimatedDocument *>(document())->setBasePath(filePath);
}

void MarkdownBrowser::setMarkdown(const QString &markdown)
{
    QScrollBar *sb = verticalScrollBar();
    const int scrollValue = sb->value();

    for (const CodeBlockEntry &e : std::as_const(m_codeBlocks)) {
        if (e.button)
            e.button->deleteLater();
    }
    m_codeBlocks.clear();
    document()->setMarkdown(m_allowEmbeddedHtml ? markdown : escapeMarkdownHtml(markdown));
    postProcessDocument(true);
    updateCopyButtonPositions();

    sb->setValue(scrollValue);
}

QString MarkdownBrowser::toMarkdown() const
{
    return document()->toMarkdown();
}

static void postProcessTables(QTextFrame *frame)
{
    QTextFrameFormat format = frame->frameFormat();
    if (format.isTableFormat()) {
        QTextTableFormat tableFormat = format.toTableFormat();

        tableFormat.setBorder(0);
        tableFormat.setCellSpacing(0);
        tableFormat.setCellPadding(5);
        frame->setFrameFormat(tableFormat);

        QTextCursor cursor(frame);
        QTextTable *table = cursor.currentTable();
        for (int r = 0; r < table->rows() - 1; ++r) {
            for (int c = 0; c < table->columns(); ++c) {
                QTextTableCell cell = table->cellAt(r, c);
                QTextTableCellFormat cellFormat = cell.format().toTableCellFormat();
                // The only hint we get from the markdown importer whether a cell is a header
                // is the font weight. So we treat cells in the first row that are bold as headers.
                const bool mightBeHeader = r == 0 && cellFormat.fontWeight() == QFont::Bold;
                const QColor borderColor = mightBeHeader
                                               ? creatorColor(Theme::Color::Token_Text_Default)
                                               : creatorColor(Theme::Color::Token_Text_Muted);
                cellFormat.setBottomBorder(1);
                cellFormat.setBottomBorderBrush(borderColor);
                cellFormat.setBottomBorderStyle(QTextFrameFormat::BorderStyle_Solid);
                cell.setFormat(cellFormat);
            }
        }
    }

    for (QTextFrame *child : frame->childFrames())
        postProcessTables(child);
}

void MarkdownBrowser::postProcessDocument(bool firstTime)
{
    const QFont contentFont = contentTF.font();
    const auto scaledFont = [this](QFont f) {
        f.setPointSizeF(f.pointSizeF() * m_scale);
        return f;
    };
    document()->setDefaultFont(scaledFont(contentFont));

    // Every format change outside an edit block lays out the whole document again,
    // which makes formatting a table's cells quadratic in its size.
    QTextCursor updateBlocker(document());
    updateBlocker.beginEditBlock();

    postProcessTables(document()->rootFrame());

    for (QTextBlock block = document()->begin(); block != document()->end(); block = block.next()) {
        if (firstTime) {
            const QTextBlockFormat blockFormat = block.blockFormat();
            // Leave images as they are.
            if (block.text().contains(QChar::ObjectReplacementCharacter))
                continue;

            // Convert code blocks to highlighted frames
            if (blockFormat.hasProperty(QTextFormat::BlockCodeLanguage)) {
                const QString language = blockFormat.stringProperty(QTextFormat::BlockCodeLanguage);
                highlightCodeBlock(language, block);
                continue;
            }

            // Add anchors to headings. This should actually be done by Qt QTBUG-120518
            if (blockFormat.hasProperty(QTextFormat::HeadingLevel)) {
                QTextCharFormat cFormat = block.charFormat();
                QString anchor;
                const QString text = block.text();
                for (const QChar &c : text) {
                    if (c == ' ')
                        anchor.append('-');
                    else if (c == '_' || c == '-' || c.isDigit() || c.isLetter())
                        anchor.append(c.toLower());
                }
                cFormat.setAnchor(true);
                cFormat.setAnchorNames({anchor});
                QTextCursor cursor(block);
                cursor.setBlockCharFormat(cFormat);
            }

            // Show bullet points as filled circles
            QTextCursor listCursor(block);
            if (QTextList *list = listCursor.currentList()) {
                QTextListFormat listFmt = list->format();
                if (listFmt.indent() == 1 && listFmt.style() == QTextListFormat::ListCircle) {
                    listFmt.setStyle(QTextListFormat::ListDisc);
                    list->setFormat(listFmt);
                }
            }
        }

        // Update fonts
        auto blockFormat = block.blockFormat();
        if (blockFormat.boolProperty(CollapsedBlockProperty))
            continue;

        QTextCursor cursor(block);

        if (blockFormat.hasProperty(QTextFormat::HeadingLevel)) {
            blockFormat.setTopMargin(SpacingTokens::PaddingVXxl * m_scale);
            blockFormat.setBottomMargin(SpacingTokens::GapVM * m_scale);
        } else {
            blockFormat.setLineHeight(contentTF.lineHeight() * m_scale, QTextBlockFormat::FixedHeight);
        }

        cursor.mergeBlockFormat(blockFormat);

        const TextFormat &headingTf
            = markdownHeadingFormats[qBound(0, blockFormat.headingLevel() - 1, 5)];

        const QFont headingFont = scaledFont(headingTf.font());

        QList<QTextCursor> fragmentCursors = [&block]() {
            QList<QTextCursor> result;
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                QTextFragment fragment = it.fragment();
                result.emplaceBack(block);
                result.back().setPosition(fragment.position());
                result.back().setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
            }
            return result;
        }();

        for (QTextCursor &fc : fragmentCursors) {
            QTextCharFormat charFormat = fc.charFormat();

            if (blockFormat.hasProperty(QTextFormat::HeadingLevel)) {
                charFormat.clearProperty(QTextFormat::FontSizeAdjustment);
                charFormat.setFontPointSize(headingFont.pointSizeF());
                charFormat.setFontCapitalization(headingFont.capitalization());
                charFormat.setFontFamilies(headingFont.families());
                charFormat.setFontWeight(headingFont.weight());
                charFormat.setForeground(headingTf.color());
            } else if (charFormat.isAnchor()) {
                charFormat.setForeground(creatorColor(Theme::Token_Text_Accent));
            } else {
                charFormat.setForeground(contentTF.color());
            }
            if (charFormat.fontFixedPitch()) {
                charFormat.setBackground(creatorColor(Theme::Token_Background_Muted));
                // Inline code spans get their point size baked in by the markdown
                // importer (relative to the document's default font at parse time),
                // so it does not follow later changes to the default font. Rescale it
                // explicitly here.
                charFormat.setFontPointSize(contentFont.pointSizeF() * m_scale);
            }
            fc.setCharFormat(charFormat);
        }
    }

    updateBlocker.endEditBlock();
}

void MarkdownBrowser::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::FontChange) {
        postProcessDocument(false);
        updateCopyButtonsForFontScale();
        QTimer::singleShot(0, this, &MarkdownBrowser::updateCopyButtonPositions);
    }
    QTextBrowser::changeEvent(event);
}

void MarkdownBrowser::showEvent(QShowEvent *event)
{
    // QTextEdit::showEvent scrolls to the cursor (or a pending scrollToAnchor
    // target) on the first time it is shown. Preserve the scroll position
    // that was set up before instead.
    const int h = horizontalScrollBar()->value();
    const int v = verticalScrollBar()->value();
    QTextBrowser::showEvent(event);
    horizontalScrollBar()->setValue(h);
    verticalScrollBar()->setValue(v);
}

int MarkdownBrowser::currentButtonSize() const
{
    const int base = kCopyIconSize + 2 * kCopyButtonPadding;
    return qMax(base, int(base * m_scale));
}

void MarkdownBrowser::updateCopyButtonsForFontScale()
{
    const int size = currentButtonSize();
    const int iconPx = size - 2 * kCopyButtonPadding;
    for (CodeBlockEntry &entry : m_codeBlocks) {
        if (!entry.button || !entry.frame)
            continue;
        entry.button->setFixedSize(size, size);
        const bool isCopied = false;
        entry.button->setPixmap(copyIcon(isCopied).pixmap(iconPx, iconPx));

        QTextCursor c(entry.frame);
        QTextBlockFormat bf;
        bf.setTopMargin(size + 2 * kCopyButtonMargin);
        c.mergeBlockFormat(bf);
    }
}

void MarkdownBrowser::updateCopyButtonPositions()
{
    for (const CodeBlockEntry &entry : std::as_const(m_codeBlocks)) {
        if (!entry.button || !entry.frame)
            continue;
        QRectF frameRect = document()->documentLayout()->frameBoundingRect(entry.frame);
        frameRect.translate(-horizontalScrollBar()->value(), -verticalScrollBar()->value());
        const QTextFrameFormat fmt = entry.frame->frameFormat();
        const QRectF inner = frameRect.adjusted(fmt.leftMargin(), fmt.topMargin(),
                                                -fmt.rightMargin(), -fmt.bottomMargin());
        const QSize s = entry.button->size();
        // Keep the button visible when the frame is wider than the viewport (no line wrap).
        const int right = qMin(int(inner.right()), viewport()->width());
        entry.button->move(right - s.width() - kCopyButtonMargin,
                           int(inner.top()) + kCopyButtonMargin);
    }
}

void MarkdownBrowser::resizeEvent(QResizeEvent *event)
{
    QTextBrowser::resizeEvent(event);
    updateCopyButtonPositions();
}

void MarkdownBrowser::withFixedTopPosition(const std::function<void()> &action)
{
    const int topTextPosition = cursorForPosition(QPoint{width() / 2, 0}).position();
    action();
    // scroll to original text position again
    QTextCursor tc(document());
    tc.setPosition(topTextPosition);
    const int dy = cursorRect(tc).top();
    if (QScrollBar *sb = verticalScrollBar())
        sb->setValue(qMin(sb->value() + dy, sb->maximum()));
}

void MarkdownBrowser::scrollContentsBy(int dx, int dy)
{
    QTextBrowser::scrollContentsBy(dx, dy);
    updateCopyButtonPositions();
}

void MarkdownBrowser::paintEvent(QPaintEvent *event)
{
    QTextBrowser::paintEvent(event);

    if (!m_showRulersForHeadings)
        return;

    // Draws a dividing line below level 1 and level 2 headings.
    QPainter painter(viewport());
    const QRectF visibleRect = viewport()->rect();
    const QPointF offset(-horizontalScrollBar()->value(), -verticalScrollBar()->value());

    QPen headingPen(Utils::creatorColor(Theme::TextColorDisabled).rgba());
    headingPen.setWidth(1);
    painter.setPen(headingPen);

    for (QTextBlock blk = document()->begin(); blk.isValid(); blk = blk.next()) {
        const int lvl = blk.blockFormat().headingLevel();
        if (lvl == 1 || lvl == 2) {
            const QRectF blkRect = document()->documentLayout()->blockBoundingRect(blk);
            const QRectF viewRect = blkRect.translated(offset)
                                        // Draw line slightly below the text
                                        .adjusted(0, 0, 0, 2);

            if (viewRect.intersects(visibleRect))
                painter.drawLine(viewRect.bottomLeft(), viewRect.bottomRight());
        }
    }
}

QMimeData *MarkdownBrowser::createMimeDataFromSelection() const
{
    // Basically a copy of QTextEditMimeData::setup, just replacing the object markers.
    QMimeData *mimeData = new QMimeData;
    QTextDocumentFragment fragment(textCursor());

    static const auto removeObjectChar = [](QString &&text) {
        return text.replace(QChar::ObjectReplacementCharacter, "");
    };

    mimeData->setData("text/html", removeObjectChar(fragment.toHtml()).toUtf8());
    mimeData->setData("text/markdown", removeObjectChar(fragment.toMarkdown()).toUtf8());
    {
        QBuffer buffer;
        QTextDocumentWriter writer(&buffer, "ODF");
        if (writer.write(fragment)) {
            buffer.close();
            mimeData->setData("application/vnd.oasis.opendocument.text", buffer.data());
        }
    }
    mimeData->setText(removeObjectChar(fragment.toPlainText()));

    return mimeData;
}

} // namespace Utils

#include "markdownbrowser.moc"
