// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "settingsmode.h"

#include "actionmanager/actionmanager.h"
#include "coreconstants.h"
#include "coreicons.h"
#include "coreplugintr.h"
#include "dialogs/ioptionspage.h"
#include "generalsettings.h"
#include "icore.h"
#include "iwizardfactory.h"
#include "modemanager.h"

#include "../projectexplorer/projectexplorerconstants.h" // Soft. For KITS_SETTINGS_PAGE_ID

#include <utils/algorithm.h>
#include <utils/environment.h>
#include <utils/fancylineedit.h>
#include <utils/guard.h>
#include <utils/guiutils.h>
#include <utils/hostosinfo.h>
#include <utils/icon.h>
#include <utils/layoutbuilder.h>
#include <utils/qtcassert.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>
#include <utils/widgets.h>

#include <extensionsystem/pluginmanager.h>

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListView>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QSpacerItem>
#include <QStackedLayout>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimer>

using namespace Utils;

namespace Core::Internal {

const char pageKeyC[] = "General/LastPreferencePage";
const char sortKeyC[] = "General/SortCategories";
const int categoryIconSize = 24;

class SettingsTab;
static QHash<Id, QPointer<SettingsTab>> s_tabForPage;

static bool optionsPageLessThan(const IOptionsPage *p1, const IOptionsPage *p2)
{
    if (p1->category() != p2->category())
        return p1->category().alphabeticallyBefore(p2->category());
    return p1->id().alphabeticallyBefore(p2->id());
}

static QList<IOptionsPage *> sortedOptionsPages()
{
    QList<IOptionsPage *> rc = IOptionsPage::allOptionsPages();
    std::stable_sort(rc.begin(), rc.end(), optionsPageLessThan);
    return rc;
}

namespace {

// ----------- Category model

class Category
{
public:
    bool findPageById(const Id id, int *pageIndex) const
    {
        *pageIndex = Utils::indexOf(pages, Utils::equal(&IOptionsPage::id, id));
        return *pageIndex != -1;
    }

    Id id;
    int index = -1;
    QString displayName;
    QIcon icon;
    QList<IOptionsPage *> pages;
    QList<IOptionsPageProvider *> providers;
    bool providerPagesCreated = false;
    QTabWidget *tabWidget = nullptr;
};

class CategoryModel : public QAbstractListModel
{
public:
    CategoryModel();
    ~CategoryModel() override;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;

    void setPages(const QList<IOptionsPage*> &pages,
                  const QList<IOptionsPageProvider *> &providers);
    void ensurePages(Category *category);
    const QList<Category*> &categories() const { return m_categories; }

private:
    Category *findCategoryById(Id id);

    QList<Category*> m_categories;
    QSet<Id> m_pageIds;
    QIcon m_emptyIcon;
};

CategoryModel::CategoryModel()
{
    QPixmap empty(categoryIconSize, categoryIconSize);
    empty.fill(Qt::transparent);
    m_emptyIcon = QIcon(empty);
}

CategoryModel::~CategoryModel()
{
    qDeleteAll(m_categories);
}

int CategoryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_categories.size());
}

QVariant CategoryModel::data(const QModelIndex &index, int role) const
{
    switch (role) {
    case Qt::DisplayRole:
        return m_categories.at(index.row())->displayName;
    case Qt::DecorationRole: {
            QIcon icon = m_categories.at(index.row())->icon;
            if (icon.isNull())
                icon = m_emptyIcon;
            return icon;
        }
    }

    return QVariant();
}

void CategoryModel::setPages(const QList<IOptionsPage*> &pages,
                             const QList<IOptionsPageProvider *> &providers)
{
    beginResetModel();

    // Clear any previous categories
    qDeleteAll(m_categories);
    m_categories.clear();
    m_pageIds.clear();

    // Put the pages in categories
    for (IOptionsPage *page : pages) {
        QTC_ASSERT(!m_pageIds.contains(page->id()),
                   qWarning("duplicate options page id '%s'", qPrintable(page->id().toString())));
        m_pageIds.insert(page->id());
        const Id categoryId = page->category();
        Category *category = findCategoryById(categoryId);
        if (!category) {
            category = new Category;
            category->id = categoryId;
            category->tabWidget = nullptr;
            category->index = -1;
            m_categories.append(category);
        }
        if (category->displayName.isEmpty())
            category->displayName = page->displayCategory();
        if (category->icon.isNull() && !page->categoryIconPath().isEmpty()) {
            Icon icon({{page->categoryIconPath(), Theme::PanelTextColorDark}}, Icon::Tint);
            category->icon = icon.icon();
        }
        category->pages.append(page);
    }

    for (IOptionsPageProvider *provider : providers) {
        const Id categoryId = provider->category();
        Category *category = findCategoryById(categoryId);
        if (!category) {
            category = new Category;
            category->id = categoryId;
            category->tabWidget = nullptr;
            category->index = -1;
            m_categories.append(category);
        }
        if (category->displayName.isEmpty())
            category->displayName = provider->displayCategory();
        if (category->icon.isNull()) {
            Icon icon({{provider->categoryIconPath(), Theme::PanelTextColorDark}}, Icon::Tint);
            category->icon = icon.icon();
        }
        category->providers.append(provider);
    }

    Utils::sort(m_categories, [](const Category *c1, const Category *c2) {
       return c1->id.alphabeticallyBefore(c2->id);
    });
    endResetModel();
}

void CategoryModel::ensurePages(Category *category)
{
    if (!category->providerPagesCreated) {
        QList<IOptionsPage *> createdPages;
        for (const IOptionsPageProvider *provider : std::as_const(category->providers))
            createdPages += provider->pages();

        // check for duplicate ids
        for (const IOptionsPage *page : std::as_const(createdPages)) {
            QTC_ASSERT(!m_pageIds.contains(page->id()),
                       qWarning("duplicate options page id '%s'", qPrintable(page->id().toString())));
        }

        category->pages += createdPages;
        category->providerPagesCreated = true;
        std::stable_sort(category->pages.begin(), category->pages.end(), optionsPageLessThan);
    }
}

Category *CategoryModel::findCategoryById(Id id)
{
    for (int i = 0; i < m_categories.size(); ++i) {
        Category *category = m_categories.at(i);
        if (category->id == id)
            return category;
    }

    return nullptr;
}

// ----------- Category filter model

/**
 * A filter model that returns true for each category node that has pages that
 * match the search string.
 */
class CategoryFilterModel : public QSortFilterProxyModel
{
public:
    CategoryFilterModel() = default;

    void refilter() { invalidateFilter(); }

private:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
};

} // namespace

static bool categoryVisible([[maybe_unused]] const Id &id)
{
    if (Utils::qtcEnvironmentVariableIsEmpty("QTC_SHOW_QTQUICKDESIGNER_DEVELOPER_UI")) {
        static QStringList list
            = Core::ICore::settings()->value("HideOptionCategories").toStringList();

        if (anyOf(list, [id](const QString &str) { return id.toString().contains(str); }))
            return false;
    }
    return true;
}

bool CategoryFilterModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    const CategoryModel *cm = static_cast<CategoryModel *>(sourceModel());
    const Category *category = cm->categories().at(sourceRow);

    if (!categoryVisible(category->id))
        return false;

    // Regular contents check, then check page-filter.
    if (QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent))
        return true;

    const QRegularExpression regex = filterRegularExpression();

    for (const IOptionsPage *page : category->pages) {
        if (page->displayCategory().contains(regex) || page->displayName().contains(regex))
            return true;
        if (page->hasKeywords() && page->matches(regex))
            return true;
    }

    if (!category->providerPagesCreated) {
        for (const IOptionsPageProvider *provider : category->providers) {
            if (provider->matches(regex))
                return true;
        }
    }

    return false;
}

// ----------- Category list view

class CategoryListViewDelegate : public QStyledItemDelegate
{
public:
    explicit CategoryListViewDelegate(QObject *parent) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(qMax(size.height(), 32));
        return size;
    }
};

/**
 * Special version of a QListView that has the width of the first column as
 * minimum size.
 */

class CategoryListView : public QListView
{
public:
    CategoryListView()
    {
        setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Expanding);
        setItemDelegate(new CategoryListViewDelegate(this));
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        viewport()->installEventFilter(this);
        installEventFilter(this);
    }

    QSize sizeHint() const final
    {
        int width = sizeHintForColumn(0) + frameWidth() * 2 + 5;
        width += verticalScrollBar()->sizeHint().width();
        return QSize(width, 100);
    }

    bool eventFilter(QObject *obj, QEvent *event) final
    {
        // QListView installs a event filter on its scrollbars
        if (obj == verticalScrollBar()
                && (event->type() == QEvent::Show || event->type() == QEvent::Hide))
            updateGeometry();
        return QListView::eventFilter(obj, event);
    }
};

// ----------- SettingsTab

template <typename T>
void setWheelScrollingWithoutFocusBlockedForChildren(QWidget *widget)
{
    const auto children = widget->findChildren<T>();
    for (auto child : children)
        setWheelScrollingWithoutFocusBlocked(child);
}

class SettingsTab : public QScrollArea
{
public:
    explicit SettingsTab(IOptionsPage *page)
        : m_page(page)
    {
        s_tabForPage[page->id()] = this;
        setFrameStyle(QFrame::NoFrame | QFrame::Plain);
        viewport()->setAutoFillBackground(false);
        setWidgetResizable(true);
    }

    ~SettingsTab()
    {
        s_tabForPage.remove(m_page->id());
    }

    void apply()
    {
        if (m_inner)
            m_inner->apply();
    }

    void cancel()
    {
        if (!m_inner)
            return;

        m_inner->cancel();

        if (m_page->recreateOnCancel()) {
            delete m_inner;
            m_inner = nullptr;
            createInner();
        }
    }

    bool isDirty() const
    {
        return !m_page->autoApply() && m_inner && m_inner->isDirty();
    }

private:
    void createInner()
    {
        m_inner = m_page->createWidget();
        QTC_ASSERT(m_inner, return);
        setWheelScrollingWithoutFocusBlockedForChildren<QComboBox *>(m_inner);
        setWheelScrollingWithoutFocusBlockedForChildren<QAbstractSpinBox *>(m_inner);
        setWidget(m_inner);
        m_inner->setAutoFillBackground(false);
    }

    void showEvent(QShowEvent *event) final
    {
        if (!m_inner)
            createInner();

        QScrollArea::showEvent(event);
    }

    IOptionsPage * const m_page;
    IOptionsPageWidget *m_inner = nullptr;
};

// ----------- SettingsWidget

// Hack: Also emit when clicked in disabled state, so that in cases some
// settings page does not handle dirtying properly, the user still has
// a way to change settings.
class Button final : public QtcButton
{
    Q_OBJECT

public:
    Button(const QString &text, Role role)
        : QtcButton(text, role)
    {
       installEventFilter(this);
    }

    bool eventFilter(QObject *obj, QEvent *event)
    {
        if (obj == this && event->type() == QEvent::MouseButtonRelease)
            emit rawClicked();
        return QWidget::eventFilter(obj, event);
    }

signals:
    void rawClicked();
};

class LargerDialogButtonBox : public QDialogButtonBox
{
public:
    QSize sizeHint() const override { return QDialogButtonBox::sizeHint() + QSize(25, 0); }
};

class SettingsWidget : public QWidget
{
public:
    SettingsWidget();

    void showPage(Id pageId);

    void apply();
    void cancel();

    void currentCategoryChanged(const QModelIndex &current);
    void currentTabChanged(int);
    void filter(const QString &text);

    bool isDirty() const { return m_isDirty; }
    Id currentPage() const { return m_currentPage; }
    void setDirty(bool dirty);

    void createGui();
    void showCategory(int index);
    void updateEnabledTabs(Category *category, const QString &searchText);
    void ensureCategoryWidget(Category *category);

    void installMarkSettingsDirtyTriggerRecursively(QWidget *widget);

    void switchBackIfNeeded();
    void switchBackLater()
    {
        m_currentlySwitching = true;
        QTimer::singleShot(0, this, &SettingsWidget::switchBack);

    }
    void switchBack()
    {
        Id previousPage = m_previousPage;
        m_previousPage = {};
        showPage(previousPage);
        m_currentlySwitching = false;
    };
    void askToApplySettings(const std::function<void()> &callback);
    void startKeywordScan();
    void scanKeywords();

    bool askToLeave(bool aboutToShutdown = false); // returns true if ok to leave

private:
    const QList<IOptionsPage *> m_pages;
    QSet<Id> m_visitedPages;
    CategoryFilterModel m_proxyModel;
    CategoryModel m_model;
    Id m_currentCategory;
    Id m_currentPage;
    QStackedLayout *m_stackedLayout;
    Utils::FancyLineEdit *m_filterLineEdit;
    QAbstractButton *m_sortCheckBox;
    QListView *m_categoryList;
    QLabel *m_headerLabel;
    QTimer m_keywordTimer;

    LargerDialogButtonBox m_buttonBoxLong;
    LargerDialogButtonBox m_buttonBoxShort;

    Button m_okButtonLong{Layouting::standardButtonText(QDialogButtonBox::Ok), Button::MediumPrimary};
    Button m_applyButtonLong{Layouting::standardButtonText(QDialogButtonBox::Apply), Button::MediumSecondary};
    Button m_cancelButtonLong{Layouting::standardButtonText(QDialogButtonBox::Cancel), Button::MediumSecondary};
    Button m_discardButtonLong{Tr::tr("Discard"), Button::MediumSecondary};

    Button m_applyButtonShort{Layouting::standardButtonText(QDialogButtonBox::Apply), Button::MediumPrimary};
    Button m_discardButtonShort{Tr::tr("Discard"), Button::MediumSecondary};

    bool m_isDirty = false;
    bool m_currentlySwitching = false;
    bool m_askingAboutUnappliedChanges = false;
    Utils::Guard m_applyOrCancelGuard;
    Id m_previousPage;
};

void SettingsWidget::setDirty(bool dirty)
{
    m_isDirty = dirty;

    m_okButtonLong.setEnabled(dirty);
    m_applyButtonLong.setEnabled(dirty);
    m_discardButtonLong.setEnabled(dirty);

    m_applyButtonShort.setEnabled(dirty);
    m_discardButtonShort.setEnabled(dirty);
}

SettingsWidget::SettingsWidget()
    : m_pages(sortedOptionsPages())
    , m_stackedLayout(new QStackedLayout)
    , m_filterLineEdit(new QtcSearchBox)
    , m_sortCheckBox(new QtcSwitch(Tr::tr("Sort categories")))
    , m_categoryList(new CategoryListView)
    , m_headerLabel(new QLabel)
{
    m_filterLineEdit->setFiltering(true);
    m_filterLineEdit->setObjectName("settingsFilterLineEdit");

    createGui();
    setWindowTitle(Tr::tr("Preferences"));

    m_model.setPages(m_pages, IOptionsPageProvider::allOptionsPagesProviders());

    m_proxyModel.setSortLocaleAware(true);
    m_proxyModel.setSourceModel(&m_model);
    m_proxyModel.setFilterCaseSensitivity(Qt::CaseInsensitive);
    m_categoryList->setObjectName("settingsCategoryList");
    m_categoryList->setIconSize(QSize(categoryIconSize, categoryIconSize));
    m_categoryList->setModel(&m_proxyModel);
    m_categoryList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_categoryList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);

    connect(m_sortCheckBox, &QAbstractButton::toggled, this, [this](bool checked) {
        m_proxyModel.sort(checked ? 0 : -1);
    });
    QtcSettings *settings = ICore::settings();
    m_sortCheckBox->setChecked(settings->value(sortKeyC, false).toBool());

    connect(m_categoryList->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, &SettingsWidget::currentCategoryChanged);

    connect(ICore::instance(), &ICore::saveSettingsRequested, this, [this] {
        QtcSettings *settings = ICore::settings();
        settings->setValue(pageKeyC, m_currentPage.toSetting());
        settings->setValue(sortKeyC, m_sortCheckBox->isChecked());
    });

    connect(
        ICore::instance(),
        &ICore::askToApplySettingsRequested,
        this,
        &SettingsWidget::askToApplySettings);

    // The order of the slot connection matters here, the filter slot
    // opens the matching page after the model has filtered.
    connect(m_filterLineEdit,
            &Utils::FancyLineEdit::filterChanged,
            &m_proxyModel,
            [this](const QString &filter) {
                if (!filter.isEmpty())
                    startKeywordScan();
                m_proxyModel.setFilterRegularExpression(
                    QRegularExpression(QRegularExpression::escape(filter),
                                       QRegularExpression::CaseInsensitiveOption));
            });
    connect(m_filterLineEdit, &Utils::FancyLineEdit::filterChanged,
            this, &SettingsWidget::filter);

    m_keywordTimer.setInterval(10);
    connect(&m_keywordTimer, &QTimer::timeout, this, &SettingsWidget::scanKeywords);
    m_categoryList->setFocus();

    Utils::Internal::setCheckSettingsDirtyHook([widget = QPointer<SettingsWidget>(this), this] {
        QTC_ASSERT(widget, return);
        if (SettingsTab *tab = s_tabForPage.value(m_currentPage))
            setDirty(tab->isDirty());
    });
    Utils::Internal::setMarkSettingsDirtyHook([widget = QPointer<SettingsWidget>(this), this](bool dirty) {
        QTC_ASSERT(widget, return);
        setDirty(dirty);
    });
}

void SettingsWidget::showPage(const Id pageId)
{
    // handle the case of "show last page"
    Id initialPageId = pageId;
    if (!initialPageId.isValid()) {
        QtcSettings *settings = ICore::settings();
        initialPageId = Id::fromSetting(settings->value(pageKeyC));
    }
    // If nothing is saved, use "Kits" when the ProjectExplorer is present:
    if (!initialPageId.isValid()) {
        for (const Category *category : std::as_const(m_model.categories())) {
            if (category->id == ProjectExplorer::Constants::KITS_SETTINGS_CATEGORY) {
                initialPageId = ProjectExplorer::Constants::KITS_SETTINGS_PAGE_ID;
                break;
            }
        }
    }
    // otherwise prefer Environment->Interface
    if (!initialPageId.isValid())
        initialPageId = Constants::SETTINGS_ID_INTERFACE;

    int initialCategoryIndex = -1;
    int initialPageIndex = -1;

    const QList<Category *> &categories = m_model.categories();
    if (initialPageId.isValid()) {
        // First try categories without lazy items.
        for (int i = 0; i < categories.size(); ++i) {
            Category *category = categories.at(i);
            if (category->providers.isEmpty()) {  // no providers
                if (category->findPageById(initialPageId, &initialPageIndex)) {
                    initialCategoryIndex = i;
                    break;
                }
            }
        }

        if (initialPageIndex == -1) {
            // On failure, expand the remaining items.
            for (int i = 0; i < categories.size(); ++i) {
                Category *category = categories.at(i);
                if (!category->providers.isEmpty()) { // has providers
                    ensureCategoryWidget(category);
                    if (category->findPageById(initialPageId, &initialPageIndex)) {
                        initialCategoryIndex = i;
                        break;
                    }
                }
            }
        }
    }

    if (initialPageId.isValid() && initialPageIndex == -1)
        return; // Unknown settings page, probably due to missing plugin.

    if (initialCategoryIndex != -1) {
        QModelIndex modelIndex = m_proxyModel.mapFromSource(m_model.index(initialCategoryIndex));
        if (!modelIndex.isValid()) { // filtered out, so clear filter first
            m_filterLineEdit->setText(QString());
            modelIndex = m_proxyModel.mapFromSource(m_model.index(initialCategoryIndex));
        }
        m_categoryList->setCurrentIndex(modelIndex);
        if (initialPageIndex != -1) {
            if (QTC_GUARD(categories.at(initialCategoryIndex)->tabWidget))
                categories.at(initialCategoryIndex)->tabWidget->setCurrentIndex(initialPageIndex);
        }
    }
}

void SettingsWidget::createGui()
{
    m_headerLabel->setFont(StyleHelper::uiFont(StyleHelper::UiElementH4));

    m_okButtonLong.setToolTip(Tr::tr("Apply all changes and return to previous mode."));
    m_applyButtonLong.setToolTip(Tr::tr("Apply all changes and stay here."));
    m_discardButtonLong.setToolTip(Tr::tr("Discard all changes and stay here."));
    m_cancelButtonLong.setToolTip(Tr::tr("Discard all changes and return to previous mode."));

    m_buttonBoxLong.addButton(&m_okButtonLong, QDialogButtonBox::AcceptRole);
    m_buttonBoxLong.addButton(&m_applyButtonLong, QDialogButtonBox::ActionRole);
    m_buttonBoxLong.addButton(&m_discardButtonLong, QDialogButtonBox::ActionRole);
    m_buttonBoxLong.addButton(&m_cancelButtonLong, QDialogButtonBox::RejectRole);

    m_applyButtonShort.setToolTip(Tr::tr("Apply all changes and stay here."));
    m_discardButtonShort.setToolTip(Tr::tr("Discard all changes and stay here."));

    m_buttonBoxShort.addButton(&m_applyButtonShort, QDialogButtonBox::AcceptRole);
    m_buttonBoxShort.addButton(&m_discardButtonShort, QDialogButtonBox::RejectRole);

    auto setupButtonBoxes = [this] {
        const bool isLong = generalSettings().showOkAndCancelInSettingsMode();
        m_buttonBoxLong.setVisible(isLong);
        m_buttonBoxShort.setVisible(!isLong);
    };
    generalSettings().showOkAndCancelInSettingsMode.addOnChanged(this, setupButtonBoxes);

    connect(&m_okButtonLong, &Button::rawClicked, this, [this] {
        apply();
        ModeManager::activatePreviousMode();
    });

    connect(&m_applyButtonLong, &Button::rawClicked, this, &SettingsWidget::apply);
    connect(&m_applyButtonShort, &Button::rawClicked, this, &SettingsWidget::apply);

    connect(&m_discardButtonLong, &Button::rawClicked, this, &SettingsWidget::cancel);
    connect(&m_discardButtonShort, &Button::rawClicked, this, &SettingsWidget::cancel);

    connect(&m_cancelButtonLong, &Button::rawClicked, this, [this] {
        cancel();
        ModeManager::activatePreviousMode();
    });

    m_stackedLayout->setContentsMargins(0, 0, 0, 0);
    auto emptyWidget = new QWidget(this);
    m_stackedLayout->addWidget(emptyWidget); // no category selected, for example when filtering

    using namespace Layouting;
    QWidget *leftColumn = Column {
        noMargin,
        m_filterLineEdit,
        m_categoryList,
        Row {
            st,
            m_sortCheckBox,
        },
    }.emerge();
    leftColumn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);

    QWidget *rightColumn = Column {
        noMargin,
        Row {
            m_headerLabel,
            st,
            m_buttonBoxLong,
            m_buttonBoxShort,
        },
        m_stackedLayout,
    }.emerge();

    leftColumn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);

    Row {
        customMargins(StyleHelper::SpacingTokens::PaddingHXxl,
                      StyleHelper::SpacingTokens::PaddingVXl,
                      StyleHelper::SpacingTokens::PaddingHXxl,
                      StyleHelper::SpacingTokens::PaddingVXl),
        spacing(0),
        leftColumn,
        Space(StyleHelper::SpacingTokens::GapHL),
        rightColumn,
    }.attachTo(this);

    setupButtonBoxes();
    setDirty(false);
}

void SettingsWidget::showCategory(int index)
{
    Category *category = m_model.categories().at(index);
    ensureCategoryWidget(category);
    // Update current category and page
    m_currentCategory = category->id;
    const int currentTabIndex = category->tabWidget->currentIndex();
    if (currentTabIndex != -1) {
        IOptionsPage *page = category->pages.at(currentTabIndex);
        if (!m_currentlySwitching)
            m_previousPage = m_currentPage;
        m_currentPage = page->id();
        m_visitedPages.insert(m_currentPage);
    }

    m_stackedLayout->setCurrentIndex(category->index);
    m_headerLabel->setText(category->displayName);

    updateEnabledTabs(category, m_filterLineEdit->text());
}

void SettingsWidget::ensureCategoryWidget(Category *category)
{
    if (category->tabWidget)
        return;

    m_model.ensurePages(category);
    if (!m_filterLineEdit->text().isEmpty())
        startKeywordScan();
    auto tabWidget = new QTabWidget;
    tabWidget->tabBar()->setObjectName("qc_settings_main_tabbar"); // easier lookup in Squish
    for (IOptionsPage *page : std::as_const(category->pages)) {
        auto tab = new SettingsTab(page);
        tabWidget->addTab(tab, page->displayName());
    }

    connect(tabWidget, &QTabWidget::currentChanged, this, &SettingsWidget::currentTabChanged);

    category->tabWidget = tabWidget;
    category->index = m_stackedLayout->addWidget(tabWidget);
}

void SettingsWidget::updateEnabledTabs(Category *category, const QString &searchText)
{
    int firstEnabledTab = -1;
    const QRegularExpression regex(QRegularExpression::escape(searchText),
                                   QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < category->pages.size(); ++i) {
        const IOptionsPage *page = category->pages.at(i);
        const bool enabled = searchText.isEmpty() || page->category().toString().contains(regex)
                             || page->displayName().contains(regex)
                             || (page->hasKeywords() && page->matches(regex));
        category->tabWidget->setTabEnabled(i, enabled);
        if (enabled && firstEnabledTab < 0)
            firstEnabledTab = i;
    }
    if (!category->tabWidget->isTabEnabled(category->tabWidget->currentIndex())
            && firstEnabledTab != -1) {
        // QTabWidget is dumb, so this can happen
        category->tabWidget->setCurrentIndex(firstEnabledTab);
    }
}

void SettingsWidget::askToApplySettings(const std::function<void()> &callback)
{
    if (!m_isDirty) {
        callback();
        return;
    }

    QMessageBox *dialog = new QMessageBox(dialogParent());
    dialog->setAttribute(Qt::WA_DeleteOnClose, true);
    dialog->setWindowTitle(Tr::tr("Unapplied Changes"));
    dialog->setIcon(QMessageBox::Warning);
    dialog->resize(400, 500);
    dialog->setText(Tr::tr("There are unapplied changes. Do you want to apply them?"));

    QPushButton *applyButton = dialog->addButton(Tr::tr("Apply Changes"), QMessageBox::AcceptRole);
    connect(applyButton, &QAbstractButton::clicked, this, [this, callback]() {
        apply();
        callback();
    });

    // Cancelling currently does re-create some pages, so it's better to not offer it as an option.
    // See also: IOptionsPage::setRecreateOnCancel, IOptionsPage::setWidgetCreator.
    /*
    QPushButton *discardButton
        = dialog->addButton(Tr::tr("Discard Changes"), QMessageBox::RejectRole);
    connect(discardButton, &QAbstractButton::clicked, this, [this, callback]() {
        cancel();
        callback();
    });
    */

    QPushButton *backButton
        = dialog->addButton(Tr::tr("Cancel"), QMessageBox::RejectRole);
    connect(backButton, &QAbstractButton::clicked, dialog, &QMessageBox::close);

    dialog->show();
}

void SettingsWidget::switchBackIfNeeded()
{
    if (!m_isDirty)
        return;

    if (!m_previousPage.isValid())
        return;

    if (m_currentlySwitching)
        return;

    // Every page change queues this, so one arriving while the question is up would stack a
    // second dialog on the first. Both are modal, and the one below is then unreachable.
    if (m_askingAboutUnappliedChanges)
        return;

    QMessageBox dialog(dialogParent());
    dialog.setWindowTitle(Tr::tr("Unapplied Changes"));
    dialog.setIcon(QMessageBox::Warning);
    dialog.resize(400, 500);
    dialog.setText(Tr::tr("The previous page contains unsaved changes."));

    QPushButton *applyButton
        = dialog.addButton(Tr::tr("Apply Unsaved Changes"), QMessageBox::AcceptRole);
    connect(applyButton, &QAbstractButton::clicked, this, &SettingsWidget::apply,
            Qt::QueuedConnection);

    QPushButton *abandonButton
        = dialog.addButton(Tr::tr("Abandon Unsaved Changes"), QMessageBox::AcceptRole);
    connect(abandonButton, &QAbstractButton::clicked, this, &SettingsWidget::cancel,
            Qt::QueuedConnection);

    QPushButton *backButton
        = dialog.addButton(Tr::tr("Return to Previous Page"), QMessageBox::RejectRole);
    connect(backButton, &QAbstractButton::clicked, this, &SettingsWidget::switchBackLater);

    m_askingAboutUnappliedChanges = true;
    const QScopeGuard resetAsking([this] { m_askingAboutUnappliedChanges = false; });
    dialog.exec();
}

bool SettingsWidget::askToLeave(bool aboutToShutdown)
{
    QTC_ASSERT(!m_currentlySwitching || aboutToShutdown, return false);

    // Applying or cancelling a page can trigger a mode switch, e.g. by showing an output pane.
    if (m_applyOrCancelGuard.isLocked())
        return true;

    // Leaving is not on offer while the page change that is already being asked about waits
    // for its answer.
    if (m_askingAboutUnappliedChanges && !aboutToShutdown)
        return false;

    QMessageBox dialog(dialogParent());
    dialog.setWindowTitle(Tr::tr("Unapplied Changes"));
    dialog.setIcon(QMessageBox::Warning);
    dialog.resize(400, 500);
    dialog.setText(Tr::tr("There are unsaved changes."));

    bool okToSwitch = false;

    QPushButton *applyButton
        = dialog.addButton(Tr::tr("Apply Unsaved Changes"), QMessageBox::AcceptRole);
    connect(applyButton, &QAbstractButton::clicked, this, [this, &okToSwitch] {
        apply();
        okToSwitch = true;
    });

    QPushButton *abandonButton
        = dialog.addButton(Tr::tr("Abandon Unsaved Changes"), QMessageBox::AcceptRole);
    connect(abandonButton, &QAbstractButton::clicked, this, [this, &okToSwitch] {
        cancel();
        okToSwitch = true;
    });

    if (aboutToShutdown)
        dialog.addButton(Tr::tr("Cancel"), QMessageBox::RejectRole);
    else
        dialog.addButton(Tr::tr("Stay in Settings Mode"), QMessageBox::AcceptRole);
    dialog.exec();

    return okToSwitch;
}

void SettingsWidget::currentCategoryChanged(const QModelIndex &current)
{
    if (current.isValid()) {
        showCategory(m_proxyModel.mapToSource(current).row());
    } else {
        m_stackedLayout->setCurrentIndex(0);
        m_headerLabel->clear();
    }

    QTimer::singleShot(0, this, [this] { switchBackIfNeeded(); });
}

void SettingsWidget::currentTabChanged(int index)
{
    if (index == -1)
        return;

    const QModelIndex modelIndex = m_proxyModel.mapToSource(m_categoryList->currentIndex());
    if (!modelIndex.isValid())
        return;

    // Remember the current tab and mark it as visited
    const Category *category = m_model.categories().at(modelIndex.row());
    IOptionsPage *page = category->pages.at(index);
    if (!m_currentlySwitching)
        m_previousPage = m_currentPage;
    m_currentPage = page->id();
    m_visitedPages.insert(m_currentPage);

    QTimer::singleShot(0, this, [this] { switchBackIfNeeded(); });
}

void SettingsWidget::filter(const QString &text)
{
    // When there is no current index, select the first one when possible
    if (!m_categoryList->currentIndex().isValid() && m_model.rowCount() > 0)
        m_categoryList->setCurrentIndex(m_proxyModel.index(0, 0));

    const QModelIndex currentIndex = m_proxyModel.mapToSource(m_categoryList->currentIndex());
    if (!currentIndex.isValid())
        return;

    Category *category = m_model.categories().at(currentIndex.row());
    updateEnabledTabs(category, text);
}

void SettingsWidget::startKeywordScan()
{
    if (!m_keywordTimer.isActive())
        m_keywordTimer.start();
}

void SettingsWidget::scanKeywords()
{
    QList<IOptionsPage *> pending;
    for (const Category *category : m_model.categories()) {
        for (IOptionsPage *page : category->pages) {
            if (!page->hasKeywords())
                pending.append(page);
        }
    }

    QElapsedTimer budget;
    budget.start();
    qsizetype scanned = 0;
    for (; scanned < pending.size() && budget.elapsed() < 15; ++scanned)
        pending.at(scanned)->ensureKeywords();

    if (scanned == pending.size())
        m_keywordTimer.stop();

    if (scanned > 0) {
        m_proxyModel.refilter();
        filter(m_filterLineEdit->text());
    }
}

void SettingsWidget::apply()
{
    const GuardLocker locker(m_applyOrCancelGuard);
    const QSet<Id> visitedPages = std::exchange(m_visitedPages, {m_currentPage});
    for (const Id page : visitedPages) {
        SettingsTab *tab = s_tabForPage.value(page);
        QTC_ASSERT(tab, continue);
        tab->apply();
    }

    ICore::saveSettings(ICore::SettingsDialogDone); // save all settings

    setDirty(false);
}

void SettingsWidget::cancel()
{
    const GuardLocker locker(m_applyOrCancelGuard);
    const QSet<Id> visitedPages = std::exchange(m_visitedPages, {m_currentPage});
    for (const Id page : visitedPages) {
        SettingsTab *tab = s_tabForPage.value(page);
        QTC_ASSERT(tab, continue);
        tab->cancel();
    }

    ICore::saveSettings(ICore::SettingsDialogDone); // save all settings

    setDirty(false);
}

class SettingsModeWidget final : public QWidget
{
public:
    SettingsModeWidget()
    {
        connect(ModeManager::instance(), &ModeManager::currentModeAboutToChange, this,
                [this](Id mode, Id oldMode, bool *okToSwitch) {
            Q_UNUSED(mode);
            QTC_ASSERT(okToSwitch, return);
            if (oldMode == Constants::MODE_SETTINGS && inner && inner->isDirty())
                *okToSwitch = inner->askToLeave();
        });

        connect(ModeManager::instance(), &ModeManager::currentModeChanged, this, [this](Id mode, Id oldMode) {
            QTC_ASSERT(mode != oldMode, return);
            if (mode == Constants::MODE_SETTINGS) {
                if (!inner)
                    open({});
            } else if (oldMode == Constants::MODE_SETTINGS) {
                ICore::saveSettings(ICore::SettingsDialogDone);
            }
        });

        // Queue this, because the plugin change can be triggered by a settings page
        // like the Extensions page. Don't kill the page while we are in its stack.
        connect(
            ExtensionSystem::PluginManager::instance(),
            &ExtensionSystem::PluginManager::pluginsChanged,
            this,
            [this] {
                const Id page = inner ? inner->currentPage() : Id();
                delete inner;
                inner = nullptr;
                delete layout();

                if (ModeManager::currentModeId() == Constants::MODE_SETTINGS)
                    open(page);
            },
            Qt::QueuedConnection);
    }

    ~SettingsModeWidget() = default;

    void open(Id targetPage)
    {
        // Make sure all wizards are there when the user might access the keyboard shortcuts:
        (void) IWizardFactory::allWizardFactories();

        // If open is called without a specific page and the settings widget already exists,
        // just stay on the page.
        const Id actualTarget = inner && !targetPage.isValid() ? inner->currentPage() : targetPage;

        if (!inner) {
            inner = new SettingsWidget;
            auto layout = new QVBoxLayout(this);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(0);
            layout->addWidget(new StyledBar);
            layout->addWidget(inner);
        }

        inner->showPage(actualTarget);
    }

    SettingsWidget *inner = nullptr;
};

SettingsMode::SettingsMode()
{
    setObjectName(QLatin1String("SettingsMode"));
    setDisplayName(Tr::tr("Preferences"));
    setIcon(Core::Icons::MODE_SETTINGS.icon());
    setPriority(Constants::P_MODE_SETIINGS);
    setId(Constants::MODE_SETTINGS);
    setContext(Context(Constants::C_SETTINGS_MODE));
    setWidgetCreator([this]() -> QWidget * {
        m_settingsModeWidget = new SettingsModeWidget;
        return m_settingsModeWidget;
    });
    ActionBuilder(this, Core::Constants::S_RETURNTOEDITOR)
        .setContext(Constants::C_SETTINGS_MODE)
        .addOnTriggered([] { ModeManager::activatePreviousMode(); });

    ICore::addPreCloseListener([this]{
        if (ModeManager::instance()->currentMode() == this)
            return aboutToShutdown();
        return true;
    });
}

SettingsMode::~SettingsMode()
{
    delete m_settingsModeWidget;
    for (IOptionsPage *page : IOptionsPage::allOptionsPages())
        page->deleteWidget();
}

void SettingsMode::open(Id initialPage)
{
    QTC_ASSERT(m_settingsModeWidget, return);

    m_settingsModeWidget->open(initialPage);
    ModeManager::activateMode(Constants::MODE_SETTINGS);
}

bool SettingsMode::aboutToShutdown()
{
    if (m_settingsModeWidget && m_settingsModeWidget->inner
            && m_settingsModeWidget->inner->isDirty()) {
        return m_settingsModeWidget->inner->askToLeave(true);
    }
    return true;
}

} // namespace Core::Internal

#include "settingsmode.moc"
