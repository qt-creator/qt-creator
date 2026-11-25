// Copyright (C) 2025 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "overviewwelcomepage.h"

#include "learningtr.h"
#include "learningsettings.h"
#include "onboardingwizard.h"

#include <utils/algorithm.h>
#include <utils/elidinglabel.h>
#include <utils/environment.h>
#include <utils/layoutbuilder.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/helpmanager.h>
#include <coreplugin/icore.h>
#include <coreplugin/iwelcomepage.h>
#include <coreplugin/welcomepagehelper.h>

#include <extensionmanager/extensionmanagerlegalnotice.h>

#include <projectexplorer/projectexplorer.h>
#include <projectexplorer/projectexplorerconstants.h>

#include <projectexplorer/kitmanager.h>
#include <qtsupport/qtversionmanager.h>

#include <QDate>
#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QLoggingCategory>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QSet>
#include <QUrl>
#include <QVariantAnimation>
#include <QXmlStreamReader>

#ifdef WITH_TESTS
#include <QTemporaryDir>
#include <QTest>
#endif // WITH_TESTS

using namespace Core;
using namespace Utils;
using namespace Utils::StyleHelper;
using namespace QtSupport;

static Q_LOGGING_CATEGORY(qtWelcomeOverviewLog, "qtc.welcomeoverview", QtWarningMsg)

namespace Learning::Internal {

constexpr QSize blogThumbSize(450, 192);

using OverviewItems = QList<class OverviewItem*>;
class OverviewItem : public ListItem
{
public:
    enum ItemType {
        Example,
        Tutorial,
        Course,
        Blogpost,
    };

    static QString displayName(OverviewItem::ItemType itemType)
    {
        switch (itemType) {
        case OverviewItem::Example: return Tr::tr("Example");
        case OverviewItem::Tutorial: return Tr::tr("Tutorial");
        case OverviewItem::Course: return Tr::tr("Course");
        case OverviewItem::Blogpost: return Tr::tr("Blog post");
        }
        Q_UNREACHABLE_RETURN({});
    }

    static ItemType itemType(const QString &string)
    {
        if (string == "example")
            return OverviewItem::Example;
        if (string == "tutorial")
            return OverviewItem::Tutorial;
        if (string == "course")
            return OverviewItem::Course;
        if (string == "blogpost")
            return OverviewItem::Blogpost;
        qCDebug(qtWelcomeOverviewLog) << "Invalid item type: " << string;
        return OverviewItem::Example;
    };

    static FilePath jsonFile()
    {
        const QString path = qtcEnvironmentVariable("QTC_LEARNING_RECOMMENDATIONSDIR",
                                                    ":/learning/overview/");
        return FilePath::fromUserInput(path) / "recommendations.json";
    }

    static QList<ListItem *> items(const QSet<ItemType> &types)
    {
        const Result<QByteArray> json = OverviewItem::jsonFile().fileContents();
        if (!json) {
            qCWarning(qtWelcomeOverviewLog).noquote() << json.error() << OverviewItem::jsonFile();
            return {};
        }
        qCDebug(qtWelcomeOverviewLog).noquote()
            << "Reading" << types << "from" << OverviewItem::jsonFile();
        return itemsFromJson(json->data(), types);
    }

    static void openExample(const OverviewItem *item)
    {
        QtVersionManager::openExampleProject(item->id, item->name);
    }

    static void handleClicked(const OverviewItem *item)
    {
        switch (item->type) {
        case Blogpost:
        case Course: // TODO: switch to courses page and show built-in course details widget
            QDesktopServices::openUrl(item->id);
            break;
        case Example:
            openExample(item);
            break;
        case Tutorial:
            HelpManager::showHelpUrl(QUrl::fromUserInput(item->id),
                                     HelpManager::ExternalHelpAlways);
            break;
        }
    }

    static bool validByFlags(const QStringList &userFlags, const QStringList &itemFlags)
    {
        if (itemFlags.isEmpty() || userFlags.isEmpty())
            return true;
        const FlagMap userFlagMap = flagListToMap(userFlags);
        FlagMap itemFlagMap = flagListToMap(itemFlags);
        for (const QString &flag : itemFlagMap.keys()) {
            if (!userFlagMap.contains(flag))
                return false;
            const QStringList &userSubFlags = userFlagMap.value(flag);
            const QStringList itemSubFlags = itemFlagMap.value(flag);
            for (const QString &itemSubFlag : itemSubFlags) {
                if (userSubFlags.contains(itemSubFlag)) {
                    itemFlagMap.remove(flag);
                    break;
                }
            }
        }
        return itemFlagMap.isEmpty();
    }

    ItemType type = Example;
    QString id; // Could be some kind of ID, or an Url
    QStringList flags;

private:
    struct ExampleData
    {
        FilePath project;
        FilePaths toOpen;
        FilePath mainFile;
        FilePaths dependencies;
        QUrl docUrl;
    };
    static QList<ListItem *> itemsFromJson(const QByteArray &json, const QSet<ItemType> &types)
    {
        QJsonParseError error;
        const QJsonObject jsonObj = QJsonDocument::fromJson(json, &error).object();
        if (error.error != QJsonParseError::NoError)
            qCDebug(qtWelcomeOverviewLog) << "QJsonParseError:" << error.errorString();
        const QJsonArray overviewItems = jsonObj.value("contentitems").toArray();

        QList<ListItem *> items;
        for (const auto overviewItem : overviewItems) {
            const QJsonObject overviewItemObj = overviewItem.toObject();
            const QString itemTypeString = overviewItemObj.value("itemtype").toString();
            const OverviewItem::ItemType type = OverviewItem::itemType(itemTypeString);
            if (!types.contains(type))
                continue;
            const bool idIsUrl = type == Course || type == Blogpost;
            const QString itemId = overviewItemObj.value(QLatin1String(idIsUrl ? "id_url"
                                                                               : "id")).toString();
            const QString itemName = overviewItemObj.value("name").toString();
            QString description = overviewItemObj.value("description").toString();
            if (type == OverviewItem::Example) {
                const std::optional<QString> exampleDescription
                    = QtVersionManager::getExampleDescription(itemId, itemName);
                if (!exampleDescription) {
                    qCDebug(qtWelcomeOverviewLog) << "Excluding" << itemTypeString << itemName
                                                  << "because it is not installed.";
                    continue;
                }
                description = *exampleDescription;
            }
            const QStringList itemFlags = overviewItemObj.value("flags").toVariant().toStringList();
            if (!validByFlags(itemFlags)) {
                qCDebug(qtWelcomeOverviewLog) << "Excluding" << itemTypeString << itemName
                                              << "due to flags:" << itemFlags;
                continue;
            }

            auto item = new OverviewItem;
            item->id = itemId;
            item->name = itemName;
            item->type = type;
            const FilePath imageUrl = FilePath::fromSettings(overviewItemObj.value("thumbnail"));
            const FilePath resolvedImageUrl =
                imageUrl.isAbsolutePath() ? imageUrl : jsonFile().parentDir().resolvePath(imageUrl);
            item->imageUrl = StyleHelper::dpiSpecificImageFile(resolvedImageUrl.toFSPathString());
            item->description = description;
            item->flags = itemFlags;
            items.append(item);
        }
        return items;
    }

    using FlagMap = QMap<QString, QStringList>;
    // "Flags" consist of "key_flag"
    static FlagMap flagListToMap(const QStringList &itemFlags)
    {
        FlagMap result;
        for (const QString &flagString : itemFlags) {
            const QStringList keyAndFlag = flagString.split("_");
            if (keyAndFlag.count() != 2)
                continue;
            const QString key = keyAndFlag.first();
            QStringList flags = result.value(key);
            flags.append(keyAndFlag.at(1));
            result.insert(key, flags);
        }
        return result;
    }

    static bool validByFlags(const QStringList &itemFlags)
    {
        return validByFlags(settings().userFlags(), itemFlags);
    }

};

class BlogButton : public QAbstractButton
{
public:
    BlogButton(const FilePath &mask, QWidget *parent = nullptr)
        : QAbstractButton(parent)
    {
        m_icon = Icon({{mask, Theme::Token_Text_Muted}}, Icon::Tint).pixmap();
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::ArrowCursor);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QWidget::paintEvent(event);
        QPainter p(this);

        const QColor bgFill = creatorColor(Theme::Token_Background_Muted);
        p.setOpacity(underMouse() ? 1 : 0.6);
        drawCardBg(&p, rect(), bgFill);
        p.setOpacity(1);

        const QSizeF iconSize = m_icon.deviceIndependentSize();
        const QPoint iconPos((width() - iconSize.width()) / 2,
                             (height() - iconSize.height()) / 2);
        p.drawPixmap(iconPos, m_icon);
    };

private:
    QPixmap m_icon;
};

class BlogCarousel : public QWidget
{
    Q_OBJECT

public:
    BlogCarousel(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(blogThumbSize);

        m_animation.setStartValue(0.0);
        m_animation.setEndValue(1.0);

        const int btnS = 32;
        const int btnPad = SpacingTokens::PaddingHM;
        m_prevBtn = new BlogButton(FilePath::fromUserInput(":/utils/images/prev.png"), this);
        m_prevBtn->setGeometry(btnPad, (blogThumbSize.height() - btnS) / 2, btnS, btnS);
        m_prevBtn->hide();
        m_prevBtn->setToolTip(Tr::tr("Previous blog post."));
        m_nextBtn = new BlogButton(FilePath::fromUserInput(":/utils/images/next.png"), this);
        m_nextBtn->setGeometry(blogThumbSize.width() - btnPad - btnS, m_prevBtn->y(), btnS, btnS);
        m_nextBtn->hide();
        m_nextBtn->setToolTip(Tr::tr("Next blog post."));

        connect(m_prevBtn, &QAbstractButton::pressed, this, &BlogCarousel::prevPressed);
        connect(m_nextBtn, &QAbstractButton::pressed, this, &BlogCarousel::nextPressed);
    }

    void setThumbnail(const FilePath &path)
    {
        m_previousPixmap = m_currentPixmap;
        m_currentPixmap = QPixmap(path.toFSPathString());
        if (!m_currentPixmap.isNull()) {
            m_currentPixmap = m_currentPixmap.scaled(blogThumbSize * devicePixelRatio(),
                                                     Qt::KeepAspectRatio, Qt::SmoothTransformation);
            m_currentPixmap.setDevicePixelRatio(devicePixelRatio());
        }
        if (!m_previousPixmap.isNull()) {
            m_animation.stop();
            m_animation.start();
        }
        update();
    }

signals:
    void prevPressed();
    void nextPressed();
    void thumbnailPressed();

protected:
    void enterEvent(QEnterEvent *event) override
    {
        QWidget::enterEvent(event);
        if (m_currentPixmap.isNull())
            return;
        m_nextBtn->show();
        m_prevBtn->show();
    }

    void leaveEvent(QEvent *event) override
    {
        QWidget::leaveEvent(event);
        m_nextBtn->hide();
        m_prevBtn->hide();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        emit thumbnailPressed();
        QWidget::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent *event) override
    {
        QWidget::paintEvent(event);

        QPainter p(this);
        QPainterPath clipPath;
        clipPath.addRoundedRect(rect(), SpacingTokens::RadiusS, SpacingTokens::RadiusS);
        p.setClipPath(clipPath);
        p.setRenderHint(QPainter::Antialiasing);
        if (!m_previousPixmap.isNull() && m_animation.state() == QAbstractAnimation::Running) {
            p.drawPixmap(0, 0, m_previousPixmap);
            p.setOpacity(m_animation.currentValue().toReal());
            update();
        }
        p.drawPixmap(0, 0, m_currentPixmap);
    }

private:
    QPixmap m_currentPixmap;
    QPixmap m_previousPixmap;
    QVariantAnimation m_animation;
    BlogButton *m_prevBtn;
    BlogButton *m_nextBtn;
};

class BlogWidget : public QWidget
{
public:
    BlogWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        m_carousel = new BlogCarousel;
        m_title = new Utils::ElidingLabel;
        applyTf(m_title, {.themeColor = Theme::Token_Text_Default,
                          .uiElement = StyleHelper::UiElementH4});

        m_pageIndicator = new QtcPageIndicator;

        using namespace Layouting;
        Column {
            m_carousel,
            m_title,
            Row {
                Space(80), // HACK: compensate Button, to have pageIndicator centered
                st,
                Column { st, m_pageIndicator, st },
                st,
                QtDesignWidgets::Button {
                    text(Tr::tr("Show All")),
                    role(QtcButton::MediumGhost),
                    onClicked(this, [] {
                        QDesktopServices::openUrl(QUrl::fromUserInput("https://www.qt.io/blog"));
                    }),
                },
            },
            noMargin, spacing(SpacingTokens::GapVM),
        }.attachTo(this);

        setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);

        connect(m_carousel, &BlogCarousel::prevPressed, this,
                [this]{ setCurrentIndex(m_currentIndex - 1); });
        connect(m_carousel, &BlogCarousel::nextPressed, this,
                [this]{ setCurrentIndex(m_currentIndex + 1); });
        connect(m_carousel, &BlogCarousel::thumbnailPressed, this,
                [this]{
                    if (m_items.isEmpty())
                        return;
                    const auto overviewItem =
                        dynamic_cast<OverviewItem*>(m_items.at(m_currentIndex));
                    QTC_ASSERT(overviewItem, return);
                    OverviewItem::handleClicked(overviewItem);
                });

        updateItems();
        if (!m_items.isEmpty())
            setCurrentIndex(QRandomGenerator::global()->bounded(int(m_items.count())));
    }

    ~BlogWidget()
    {
        clearItems();
    }

private:
    void updateItems()
    {
        clearItems();
        m_items = OverviewItem::items({OverviewItem::Blogpost});
        m_pageIndicator->setPagesCount(m_items.count());
    }

    void setCurrentIndex(int current)
    {
        if (m_items.isEmpty())
            return;
        m_currentIndex = (m_items.count() + current) % m_items.count();
        m_pageIndicator->setCurrentPage(m_currentIndex);
        const auto item = dynamic_cast<OverviewItem*>(m_items.at(m_currentIndex));
        QTC_ASSERT(item, return);
        m_carousel->setThumbnail(FilePath::fromUserInput(item->imageUrl));
        m_carousel->setToolTip(item->id);
        m_title->setText(item->name);
    }

    void clearItems()
    {
        qDeleteAll(m_items);
        m_items.clear();
    }

    QList<ListItem *> m_items;
    int m_currentIndex = -1;
    BlogCarousel *m_carousel;
    QLabel *m_title;
    QtcPageIndicator *m_pageIndicator;
};

struct TipOfTheDay
{
    QString title;
    QString text;
    QUrl helpUrl;
    Utils::Id settingsPageId;
    QJsonObject shortcuts;
};

static std::optional<QString> tipText(const TipOfTheDay &tip)
{
    QString text = tip.text;
    for (auto it = tip.shortcuts.constBegin(); it != tip.shortcuts.constEnd(); ++it) {
        const QJsonObject shortcut = it.value().toObject();
        const Id id = Id::fromString(shortcut.value("command").toString());
        const Command *command = ActionManager::command(id);
        const QKeySequence key = command ? command->keySequence()
            : QKeySequence::fromString(shortcut.value("default").toString(), QKeySequence::PortableText);
        if (key.isEmpty())
            return {};
        text.replace("{" + it.key() + "}", key.toString(QKeySequence::NativeText));
    }
    return text;
}

static bool isTipReference(const QUrl &url)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty())
        return false;
    if (url.scheme() == "https")
        return true;
    return url.scheme() == "qthelp" && url.authority() == "org.qt-project.qtcreator"
           && url.path().startsWith("/doc/") && url.path().endsWith(".html");
}

static QList<TipOfTheDay> tipOfTheDayEntries(const FilePath &tipsFile)
{
    const Result<QByteArray> contents = tipsFile.fileContents();
    if (!contents) {
        qCWarning(qtWelcomeOverviewLog).noquote() << contents.error() << tipsFile;
        return {};
    }

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(*contents, &error);
    if (error.error != QJsonParseError::NoError || !document.isArray()) {
        qCWarning(qtWelcomeOverviewLog).noquote()
            << "Cannot parse" << tipsFile << error.errorString();
        return {};
    }

    QList<TipOfTheDay> entries;
    for (const QJsonValue &value : document.array()) {
        if (!value.isObject())
            continue;
        const QJsonObject object = value.toObject();
        TipOfTheDay entry{object.value("title").toString().trimmed(),
                          object.value("text").toString().trimmed(),
                          QUrl(object.value("helpUrl").toString().trimmed(), QUrl::StrictMode),
                          Utils::Id::fromString(
                              object.value("settingsPageId").toString().trimmed()),
                          object.value("shortcuts").toObject()};
        if (entry.title.isEmpty() || entry.text.isEmpty()
            || !isTipReference(entry.helpUrl)) {
            qCWarning(qtWelcomeOverviewLog).noquote()
                << "Skipping invalid tip in" << tipsFile;
            continue;
        }
        entries.append(entry);
    }
    return entries;
}

static QList<TipOfTheDay> tipOfTheDayEntries()
{
    return tipOfTheDayEntries(FilePath::fromString(":/learning/overview/tips.json"));
}

class TipOfTheDayWidget final : public QWidget
{
public:
    explicit TipOfTheDayWidget(const QList<TipOfTheDay> &entries)
        : m_entries(entries)
    {
        if (m_entries.isEmpty()) {
            hide();
            return;
        }

        using namespace Layouting;
        m_tipTitle = new QLabel;
        m_tipTitle->setTextFormat(Qt::PlainText);
        applyTf(m_tipTitle, {.themeColor = Theme::Token_Text_Default,
                             .uiElement = StyleHelper::UiElementH4});
        m_tipText = new QLabel;
        m_tipText->setWordWrap(true);
        m_tipText->setTextFormat(Qt::PlainText);

        auto readMoreButton = new QtcButton(Tr::tr("Read More"), QtcButton::MediumGhost);
        m_openSettingsButton = new QtcButton(Tr::tr("Open Settings"), QtcButton::MediumGhost);
        m_openSettingsButton->hide();
        auto nextTipButton = new QtcButton(Tr::tr("Next Tip"), QtcButton::MediumGhost);
        nextTipButton->setEnabled(m_entries.size() > 1);
        connect(readMoreButton, &QtcButton::clicked, this, [this] {
            const QUrl &url = m_entries.at(m_currentIndex).helpUrl;
            if (url.scheme() == "qthelp")
                HelpManager::showHelpUrl(url);
            else
                QDesktopServices::openUrl(url);
        });
        connect(m_openSettingsButton, &QtcButton::clicked, this, [this] {
            ICore::showSettings(m_entries.at(m_currentIndex).settingsPageId);
        });
        connect(nextTipButton, &QtcButton::clicked, this, [this] {
            showTip((m_currentIndex + 1) % m_entries.size());
        });
        for (const TipOfTheDay &tip : m_entries) {
            for (const QJsonValue &value : tip.shortcuts) {
                if (Command *command = ActionManager::command(
                        Id::fromString(value.toObject().value("command").toString()))) {
                    connect(command, &Command::keySequenceChanged, this,
                            [this] { showTip(m_currentIndex); });
                }
            }
        }

        QWidget *panel = QtDesignWidgets::Rectangle {
            radius(SpacingTokens::RadiusS), fillBrush(rectFill()), strokePen(rectStroke()),
            customMargins(SpacingTokens::PaddingHXl, SpacingTokens::PaddingVXl,
                          SpacingTokens::PaddingHXl, SpacingTokens::PaddingVXl),
            Column {
                tfLabel(Tr::tr("Tip of the Day"), titleTf),
                m_tipTitle,
                m_tipText,
                Row {
                    readMoreButton, m_openSettingsButton, nextTipButton,
                    noMargin, alignment(Qt::AlignRight),
                },
                noMargin, spacing(SpacingTokens::GapVM),
            },
        }.emerge();
        Column { panel, noMargin }.attachTo(this);

        const qsizetype dayIndex = QDate::currentDate().toJulianDay() % m_entries.size();
        showTip(dayIndex);
    }

private:
    void showTip(qsizetype index)
    {
        for (qsizetype count = 0; count < m_entries.size(); ++count) {
            const qsizetype candidate = (index + count) % m_entries.size();
            if (tipText(m_entries.at(candidate))) {
                m_currentIndex = candidate;
                break;
            }
        }
        const TipOfTheDay &tip = m_entries.at(m_currentIndex);
        const auto text = tipText(tip);
        if (!text) {
            hide();
            return;
        }
        if (isHidden() && parentWidget())
            show();
        m_tipTitle->setText(tip.title);
        m_tipText->setText(*text);
        const bool settingsPageExists = Utils::contains(IOptionsPage::allOptionsPages(),
                                                         [&tip](const IOptionsPage *page) {
            return page->id() == tip.settingsPageId;
        });
        m_openSettingsButton->setVisible(settingsPageExists);
    }

    QList<TipOfTheDay> m_entries;
    qsizetype m_currentIndex = 0;
    QLabel *m_tipTitle = nullptr;
    QLabel *m_tipText = nullptr;
    QtcButton *m_openSettingsButton = nullptr;

    static QBrush rectFill()
    {
        return creatorColor(Core::WelcomePageHelpers::cardDefaultBackground);
    }

    static QPen rectStroke()
    {
        return creatorColor(Core::WelcomePageHelpers::cardDefaultStroke);
    }

    static constexpr TextFormat titleTf {
        .themeColor = Theme::Token_Text_Muted,
        .uiElement = StyleHelper::UiElementH5,
    };
};

class OverviewItemDelegate : public ListItemDelegate
{
protected:
    void clickAction(const ListItem *item) const override
    {
        const auto overviewItem = dynamic_cast<const OverviewItem*>(item);
        QTC_ASSERT(overviewItem, return);
        OverviewItem::handleClicked(overviewItem);
    }

    void drawPixmapOverlay(const ListItem *item, QPainter *painter,
                           [[maybe_unused]] const QStyleOptionViewItem &option,
                           [[maybe_unused]] const QRect &currentPixmapRect) const override
    {
        const auto overviewItem = dynamic_cast<const OverviewItem*>(item);
        QTC_ASSERT(overviewItem, return);
        const QString badgeText = OverviewItem::displayName(overviewItem->type);
        constexpr TextFormat badgeTF
            {Theme::Token_Basic_White, UiElement::UiElementLabelSmall};
        const QFont font = badgeTF.font();
        const int textWidth = QFontMetrics(font).horizontalAdvance(badgeText);
        const QRectF badgeR(0, 0,
                            SpacingTokens::PaddingHS + textWidth + SpacingTokens::PaddingHS,
                            SpacingTokens::PaddingVXs + badgeTF.lineHeight()
                                + SpacingTokens::PaddingVXs);
        drawCardBg(painter, badgeR, creatorColor(Theme::Token_Notification_Success_Muted),
                   Qt::NoPen, SpacingTokens::RadiusS + 1);
        painter->setFont(font);
        painter->setPen(badgeTF.color());
        painter->drawText(badgeR, Qt::AlignCenter, badgeText);
    }
};

class RecommendationsWidget final : public QWidget
{
public:
    RecommendationsWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        m_view = new GridView;
        m_view->setModel(&m_model);
        m_view->setItemDelegate(&m_delegate);
        m_model.setPixmapFunction(pixmapFromFile);

        using namespace Layouting;
        Column {
            m_view,
            noMargin,
        }.attachTo(this);

        updateModel();
        connect(QtVersionManager::instance(), &QtVersionManager::qtVersionsChanged,
                this, &RecommendationsWidget::updateModel);
        connect(ProjectExplorer::KitManager::instance(),
                &ProjectExplorer::KitManager::kitsLoaded,
                this, &RecommendationsWidget::updateModel);
        connect(&settings(), &BaseAspect::changed,
                this, &RecommendationsWidget::updateModel);
    }

private:
    static QPixmap pixmapFromFile(const QString &url)
    {
        const QString path = FilePath::fromUserInput(url).toFSPathString();
        const qreal dpr = qApp->devicePixelRatio();
        const QString key = QLatin1String(Q_FUNC_INFO) % path % QString::number(dpr);
        QPixmap pixmap;
        if (QPixmapCache::find(key, &pixmap))
            return pixmap;
        pixmap = QPixmap(path);
        if (!pixmap.isNull()) {
            pixmap = pixmap.scaled(WelcomePageHelpers::WelcomeThumbnailSize * dpr,
                                   Qt::KeepAspectRatio, Qt::SmoothTransformation);
            pixmap.setDevicePixelRatio(dpr);
        }
        QPixmapCache::insert(key, pixmap);
        return pixmap;
    }

    void updateModel()
    {
        // The items are looked up in the Qt versions and in the default kit,
        // and neither answers before toolchain detection is through - asking
        // earlier trips an assert per item. Both signals that lead here fire
        // when their manager is ready, and they arrive one after the other, so
        // this waits for the later one.
        if (!QtVersionManager::isLoaded() || !ProjectExplorer::KitManager::isLoaded())
            return;

        m_model.clear();
        const QList<ListItem *> items = OverviewItem::items(
            {OverviewItem::Course, OverviewItem::Example, OverviewItem::Tutorial});
        m_model.appendItems(items);
        qCDebug(qtWelcomeOverviewLog) << "Loaded" << m_model.rowCount() << "items. User flags:"
                                      << settings().userFlags();
    }

    ListModel m_model;
    GridView *m_view;
    OverviewItemDelegate m_delegate;
};

class RecentProjectItem : public QWidget
{
public:
    RecentProjectItem(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        const Icon icon({{":/projectexplorer/images/recentproject.png",
                          Theme::Token_Text_Muted}}, Icon::Tint);
        auto iconLabel = new QLabel;
        setThemedPixmap(iconLabel, icon);
        iconLabel->setFixedWidth(icon.pixmap().deviceIndependentSize().width());
        iconLabel->setAttribute(Qt::WA_TransparentForMouseEvents);

        static constexpr TextFormat labelTF {
            .themeColor = Theme::Token_Text_Accent,
            .uiElement = UiElement::UiElementH5,
            .drawTextFlags = Qt::AlignVCenter,
        };
        m_label = new ElidingLabel;
        m_label->setElideMode(Qt::ElideMiddle);
        m_label->setAttribute(Qt::WA_TransparentForMouseEvents);
        applyTf(m_label, labelTF);
        // Hack: H5 line height is too low
        const int originalTextHeight = m_label->height();
        const int tweakedTextHeight = originalTextHeight * 1.2;
        const int textHeightGrow = tweakedTextHeight - originalTextHeight;
        const int vPadding = SpacingTokens::PaddingVL - textHeightGrow / 2;
        m_label->setFixedHeight(tweakedTextHeight);

        using namespace Layouting;
        Column {
            QtDesignWidgets::Rectangle {
                bindTo(&m_background),
                strokePen(creatorColor(Theme::Token_Stroke_Subtle)),
                radius(SpacingTokens::RadiusS),
                Row {
                    iconLabel,
                    m_label,
                    noMargin, spacing(SpacingTokens::GapHM),
                },
            },
            noMargin,
        }.attachTo(this);

        m_background->setContentsMargins({SpacingTokens::PaddingHM, vPadding,
                                          SpacingTokens::PaddingHM, vPadding});

        updateHovered();
    }

    bool event(QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::Enter:
        case QEvent::Leave:
            updateHovered();
            return true;
        case QEvent::MouseButtonPress:
            ProjectExplorer::ProjectExplorerPlugin::openProjectWelcomePage(
                 m_recentProjectEntry.filePath);
            return true;
        default:
            return QWidget::event(event);
        }
    }

    void setRecentProjectEntry(const ProjectExplorer::RecentProjectsEntry &entry)
    {
        m_label->setText(entry.displayName);
        m_recentProjectEntry = entry;
        setToolTip(Tr::tr("Open Project \"%1\"").arg(entry.filePath.toUserOutput()));
    }

private:
    void updateHovered()
    {
        const Theme::Color color = underMouse() ? Theme::Token_Background_Muted
                                                : Theme::Token_Background_Subtle;
        m_background->setFillBrush(creatorColor(color));
        QFont labelFont = m_label->font();
        labelFont.setUnderline(underMouse());
        m_label->setFont(labelFont);
    }

    Utils::QtcRectangleWidget *m_background;
    ElidingLabel *m_label;
    ProjectExplorer::RecentProjectsEntry m_recentProjectEntry;
};

class RecentProjectsWidget : public QWidget
{
public:
    RecentProjectsWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        QStackedWidget *stackView;
        auto newButton = new QtcButton(Tr::tr("Create Project..."), QtcButton::MediumPrimary);

        using namespace Layouting;
        Column list{
            noMargin, spacing(SpacingTokens::GapVM)
        };
        for (int i = 0; i < m_maxProjects; i++) {
            auto item = new RecentProjectItem;
            list.addItem(item);
            m_items.append(item);
        }

        Column {
           Stack {
                bindTo(&stackView),
                Column {
                    list,
                    st,
                    Row {
                        st,
                        QtDesignWidgets::Button {
                            text(Tr::tr("Show All")),
                            role(QtcButton::MediumGhost),
                            onClicked(this, showAll),
                        },
                    },
                    noMargin,
                },
                Grid {
                    GridCell({ Align(Qt::AlignCenter, newButton) }),
                },
            },
            noMargin,
        }.attachTo(this);

        auto setStackIndex = [stackView] {
            const bool hasProjects =
                !ProjectExplorer::ProjectExplorerPlugin::recentProjects().empty();
            stackView->setCurrentIndex(hasProjects ? 0 : 1);
        };
        setStackIndex();
        connect(ProjectExplorer::ProjectExplorerPlugin::instance(),
                &ProjectExplorer::ProjectExplorerPlugin::recentProjectsChanged,
                stackView, setStackIndex);
        connect(newButton, &QtcButton::clicked, newButton, [] {
            QAction *openAction = ActionManager::command(Core::Constants::NEW)->action();
            openAction->trigger();
        });
        updateItems();
    }

private:
    void updateItems()
    {
        int n = 0;
        const ProjectExplorer::RecentProjectsEntries projects =
            ProjectExplorer::ProjectExplorerPlugin::recentProjects();
        for (RecentProjectItem *item : std::as_const(m_items)) {
            const bool showItem = n < projects.count();
            item->setVisible(showItem);
            if (showItem)
                item->setRecentProjectEntry(projects.at(n));
            n++;
        }
    }

    static void showAll()
    {
        IWelcomePage *projectsPage = Utils::findOr(IWelcomePage::allWelcomePages(), nullptr,
                                                   [](IWelcomePage *page) {
            return page->id() == Utils::Id(ProjectExplorer::Constants::PROJECT_WELCOMEPAGE_ID);
        });
        if (projectsPage)
            emit projectsPage->requestedBeingCurrent();
    }

    QList<RecentProjectItem *> m_items;
    static const int m_maxProjects = 8;
};

class OverviewWelcomePageWidget final : public QWidget
{
public:
    OverviewWelcomePageWidget() = default;

    void showEvent(QShowEvent *event) override
    {
        if (!m_uiInitialized) {
            initializeUi();
            m_uiInitialized = true;
        }
        ExtensionManager::setLegalNoticeVisible(true);
        QWidget::showEvent(event);
    }

    void hideEvent(QHideEvent *event) override
    {
        ExtensionManager::setLegalNoticeVisible(false);
        QWidget::hideEvent(event);
    }

private:
    static QWidget *recentProjectsPanel()
    {
        using namespace Layouting;
        QWidget *panel = QtDesignWidgets::Rectangle {
            radius(SpacingTokens::RadiusS), fillBrush(rectFill()), strokePen(rectStroke()),
            customMargins(SpacingTokens::PaddingHXl, SpacingTokens::PaddingVXl,
            SpacingTokens::PaddingHXl, SpacingTokens::PaddingVXl),
            Column {
                tfLabel(Tr::tr("Recent Projects"), titleTf),
                new RecentProjectsWidget,
                noMargin,
            },
        }.emerge();
        return panel;
    }

    static QWidget *blogPostsPanel()
    {
        using namespace Layouting;
        return QtDesignWidgets::Rectangle {
            radius(SpacingTokens::RadiusS), fillBrush(rectFill()), strokePen(rectStroke()),
            customMargins(SpacingTokens::PaddingHXl, SpacingTokens::PaddingVXl,
                          SpacingTokens::PaddingHXl, SpacingTokens::PaddingVXl),
            Column {
                tfLabel(Tr::tr("Highlights"), titleTf),
                new BlogWidget,
                noMargin, spacing(SpacingTokens::GapVM),
            },
        }.emerge();
    }

    QWidget *recommendationsPanel()
    {
        auto settingsToolButton = new QPushButton;
        settingsToolButton->setIcon(Icons::SETTINGS.icon());
        settingsToolButton->setFlat(true);
        settingsToolButton->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
        connect(settingsToolButton, &QAbstractButton::clicked,
                this, &OverviewWelcomePageWidget::showOnboardingWizard);

        using namespace Layouting;
        return Column {
            Row {
                tfLabel(Tr::tr("Recommended for You"), titleTf),
                settingsToolButton,
                st,
            },
            new RecommendationsWidget,
            spacing(SpacingTokens::GapVM),
            noMargin,
        }.emerge();
    }

    void initializeUi()
    {
        using namespace Layouting;
        auto projectsAndBlogPosts = Widget {
            Row {
                recentProjectsPanel(),
                Column {
                    blogPostsPanel(),
                    new TipOfTheDayWidget(tipOfTheDayEntries()),
                    noMargin,
                    spacing(SpacingTokens::PaddingVXxl),
                },
                spacing(SpacingTokens::PaddingHXxl),
                customMargins(0, 0, SpacingTokens::PaddingHXxl, 0),
            },
        }.emerge();
        projectsAndBlogPosts->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Maximum);

        Column {
            Widget {
                Column {
                    projectsAndBlogPosts,
                    recommendationsPanel(),
                    noMargin,
                    spacing(SpacingTokens::PaddingVXxl),
                },
                customMargins(SpacingTokens::PaddingVXxl, 0, 0, 0),
            },
            customMargins(0, SpacingTokens::PaddingHXxl, 0, 0),
        }.attachTo(this);

        if (settings().showWizardOnStart())
            showOnboardingWizard();
    }

    void showOnboardingWizard()
    {
        if (!m_optionsOverlay)
            m_optionsOverlay = createOnboardingWizard(this);
        m_optionsOverlay->show();
    }

    static QBrush rectFill()
    {
        return creatorColor(Core::WelcomePageHelpers::cardDefaultBackground);
    }

    static QPen rectStroke()
    {
        return creatorColor(Core::WelcomePageHelpers::cardDefaultStroke);
    }

    static constexpr TextFormat titleTf {
        .themeColor = Theme::Token_Text_Muted,
        .uiElement = StyleHelper::UiElementH5,
    };
    bool m_uiInitialized = false;
    QWidget *m_optionsOverlay = nullptr;
};

class OverviewWelcomePage final : public IWelcomePage
{
public:
    OverviewWelcomePage() = default;

    QString title() const final { return Tr::tr("Overview"); }
    int priority() const final { return 1; }
    Id id() const final { return "Overview"; }
    QWidget *createWidget() const final { return new OverviewWelcomePageWidget; }
};

void setupOverviewWelcomePage(QObject *guard)
{
    auto page = new OverviewWelcomePage;
    page->setParent(guard);
}

#ifdef WITH_TESTS
void LearningTest::testFlagsMatching()
{
    QFETCH(QStringList, userFlags);
    QFETCH(QStringList, itemFlags);
    QFETCH(bool, isMatch);

    const bool actualMatch = OverviewItem::validByFlags(userFlags, itemFlags);
    QCOMPARE(actualMatch, isMatch);
}

void LearningTest::testFlagsMatching_data()
{
    QTest::addColumn<QStringList>("userFlags");
    QTest::addColumn<QStringList>("itemFlags");
    QTest::addColumn<bool>("isMatch");

    const QString targetDesktop = QLatin1String(TARGET_PREFIX) + TARGET_DESKTOP;
    const QString targetiOS = QLatin1String(TARGET_PREFIX) + TARGET_IOS;
    const QString expBasic = QLatin1String(EXPERIENCE_PREFIX) + EXPERIENCE_BASIC;
    const QString expAdvanced = QLatin1String(EXPERIENCE_PREFIX) + EXPERIENCE_ADVANCED;

    QTest::newRow("no_user_flags") << QStringList()
                                   << QStringList({targetDesktop, expBasic})
                                   << true;
    QTest::newRow("no_item_flags") << QStringList({targetDesktop, expBasic})
                                   << QStringList()
                                   << true;
    QTest::newRow("identical_flags") << QStringList({targetiOS, expBasic})
                                     << QStringList({targetiOS, expBasic})
                                     << true;
    QTest::newRow("no_user_or_item_flags") << QStringList()
                                           << QStringList()
                                           << true;
    QTest::newRow("user_basic_item_advanced") << QStringList({expBasic})
                                              << QStringList({expAdvanced})
                                              << false;
    QTest::newRow("user_basic_item_both") << QStringList({expBasic})
                                          << QStringList({expBasic, expAdvanced})
                                          << true;
    QTest::newRow("user_basic_item_undefiend") << QStringList({expBasic})
                                               << QStringList()
                                               << true;
    QTest::newRow("user_undefined_item_ios") << QStringList({expBasic})
                                             << QStringList({targetiOS})
                                             << false;
}

void LearningTest::testTipOfTheDayContent()
{
    const QList<TipOfTheDay> entries = tipOfTheDayEntries();
    QVERIFY(entries.size() >= 10);

    // Layouting reparents the tip widget after construction.
    TipOfTheDayWidget widget({entries.first()});
    QVERIFY(!widget.isVisible());

    QSet<QString> titles;
    for (const TipOfTheDay &entry : entries) {
        QVERIFY(!entry.title.isEmpty());
        QVERIFY(!entry.text.isEmpty());
        QVERIFY(isTipReference(entry.helpUrl));
        QVERIFY(!titles.contains(entry.title));
        titles.insert(entry.title);
    }
}

void LearningTest::testTipOfTheDayUnavailable()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath path = FilePath::fromString(directory.filePath("tips.json"));
    const auto verifyHidden = [&](const QList<TipOfTheDay> &entries) {
        QVERIFY(entries.isEmpty());
        QWidget parent;
        TipOfTheDayWidget widget(entries);
        widget.setParent(&parent);
        parent.show();
        QVERIFY(widget.isHidden());
    };

    verifyHidden(tipOfTheDayEntries(path));
    QVERIFY(path.writeFileContents("{invalid"));
    verifyHidden(tipOfTheDayEntries(path));
    const QByteArray unsupported = R"([{"title":"Bad","text":"Bad","helpUrl":"file:///tmp/tip"}])";
    QVERIFY(path.writeFileContents(unsupported));
    verifyHidden(tipOfTheDayEntries(path));
}

void LearningTest::testTipOfTheDayReferences()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath path = FilePath::fromString(directory.filePath("tips.json"));
    const QByteArray catalog = R"([
        {"title":"Manual","text":"Tip","helpUrl":"qthelp://org.qt-project.qtcreator/doc/a.html#one"},
        {"title":"Online","text":"Tip","helpUrl":"https://doc.qt.io/qtcreator/a.html"},
        {"title":"Local file","text":"Tip","helpUrl":"file:///tmp/tip"},
        {"title":"Credentials","text":"Tip","helpUrl":"https://user@doc.qt.io/a.html"},
        {"title":"Missing host","text":"Tip","helpUrl":"https:///a.html"},
        {"title":"Other help","text":"Tip","helpUrl":"qthelp://other/doc/a.html"}
    ])";
    QVERIFY(path.writeFileContents(catalog));
    const auto entries = tipOfTheDayEntries(path);
    QCOMPARE(entries.size(), 2);
    QCOMPARE(entries.at(0).helpUrl.fragment(), "one");
    QCOMPARE(entries.at(1).helpUrl, QUrl("https://doc.qt.io/qtcreator/a.html"));

    QAction action(nullptr);
    Command *command = ActionManager::registerAction(&action, "Learning.TestTipShortcut");
    const auto cleanup = qScopeGuard([&] {
        ActionManager::unregisterAction(&action, "Learning.TestTipShortcut");
    });
    TipOfTheDay tip;
    tip.text = "Press {key}";
    tip.shortcuts = {{"key", QJsonObject{{"command", "Learning.TestTipShortcut"},
                                         {"default", "Ctrl+K"}}}};
    command->setKeySequences({QKeySequence("Ctrl+J")});
    QCOMPARE(tipText(tip).value_or(QString()),
             "Press " + QKeySequence("Ctrl+J").toString(QKeySequence::NativeText));
    command->setKeySequences({});
    QVERIFY(!tipText(tip));
    tip.shortcuts = {{"key", QJsonObject{{"command", "Learning.MissingCommand"},
                                         {"default", "Ctrl+K"}}}};
    QCOMPARE(tipText(tip).value_or(QString()),
             "Press " + QKeySequence("Ctrl+K").toString(QKeySequence::NativeText));
}
#endif // WITH_TESTS

} // namespace Learning::Internal

#include "overviewwelcomepage.moc"
