// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appoutputpane.h"

#include "project.h"
#include "projectexplorer.h"
#include "projectexplorerconstants.h"
#include "projectexplorericons.h"
#include "projectexplorersettings.h"
#include "projectexplorertr.h"
#include "projectmanager.h"
#include "runcontrol.h"
#include "runconfigurationaspects.h"
#include "showoutputtaskhandler.h"
#include "windebuginterface.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/command.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/coreicons.h>
#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/find/ifindsupport.h>
#include <coreplugin/icore.h>
#include <coreplugin/outputwindow.h>
#include <coreplugin/session.h>
#include <texteditor/behaviorsettings.h>
#include <texteditor/fontsettings.h>

#include <extensionsystem/invoker.h>
#include <extensionsystem/pluginmanager.h>

#include <utils/aggregate.h>
#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/basetreeview.h>
#include <utils/hostosinfo.h>
#include <utils/layoutbuilder.h>
#include <utils/outputformatter.h>
#include <utils/qtcassert.h>
#include <utils/storekey.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QAbstractListModel>
#include <QAction>
#include <QHBoxLayout>
#include <QLoggingCategory>
#include <QMenu>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QTabWidget>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <climits>

static Q_LOGGING_CATEGORY(appOutputLog, "qtc.projectexplorer.appoutput", QtWarningMsg);

using namespace Core;
using namespace Utils;

namespace ProjectExplorer::Internal {

const char OPTIONS_PAGE_ID[] = "B.ProjectExplorer.AppOutputOptions";
const char SETTINGS_KEY[] = "ProjectExplorer/AppOutput/Zoom";
const char C_APP_OUTPUT[] = "ProjectExplorer.ApplicationOutput";

static QObject *debuggerPlugin()
{
    return ExtensionSystem::PluginManager::getObjectByName("DebuggerPlugin");
}

static QString msgAttachDebuggerTooltip(const QString &handleDescription = QString())
{
    return handleDescription.isEmpty() ?
           Tr::tr("Attach debugger to this process") :
           Tr::tr("Attach debugger to %1").arg(handleDescription);
}

static inline QString messageTypeToString(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg:
        return {"Debug"};
    case QtInfoMsg:
        return {"Info"};
    case QtCriticalMsg:
        return {"Critical"};
    case QtWarningMsg:
        return {"Warning"};
    case QtFatalMsg:
        return {"Fatal"};
    default:
        return {"Unknown"};
    }
}

class LoggingCategoryRegistry : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;

    ~LoggingCategoryRegistry() override { reset(); }

    QMap<QString, QLoggingCategory *> categories() { return m_categories; }

    void onNewCategory(const QString &data)
    {
        const QStringList catList = data.split(' ');
        QTC_ASSERT(catList.size() == 5, return);

        const QString catName = catList.first();
        if (m_categories.contains(catName))
            return;

        const auto category = new QLoggingCategory(catName.toUtf8());
        category->setEnabled(QtDebugMsg, catList.at(1).toInt());
        category->setEnabled(QtWarningMsg, catList.at(2).toInt());
        category->setEnabled(QtCriticalMsg, catList.at(3).toInt());
        category->setEnabled(QtInfoMsg, catList.at(4).toInt());

        m_categories[catName] = category;
        emit newLogCategory(catName, category);
    }

    void reset()
    {
        qDeleteAll(m_categories);
        m_categories.clear();
    }

signals:
    void newLogCategory(QString name, QLoggingCategory *category);

private:
    QMap<QString, QLoggingCategory *> m_categories;
};

class AppOutputWindow : public OutputWindow
{
    Q_OBJECT

public:
    AppOutputWindow(Context context, const Key &settingsKey, QWidget *parent = nullptr)
        : OutputWindow(context, settingsKey, /*aggregateFindSupport=*/false, parent)
    {
    }

    void updateCategoriesProperties(const QMap<QString, QLoggingCategory *> &categories)
    {
        resetLastFilteredBlockNumber();
        m_categories = categories;
    }

    void setFilterEnabled(bool enabled) { m_filterEnabled = enabled; }
    bool filterEnabled() const { return m_filterEnabled; }

    LoggingCategoryRegistry *registry() { return &m_registry; }

private:
    TextMatchingFunction makeMatchingFilterFunction() const override
    {
        auto parentFilter = OutputWindow::makeMatchingFilterFunction();

        auto filter = [categories = m_categories](const QString &text) {
            if (categories.isEmpty())
                return true;

            for (auto i = categories.cbegin(), end = categories.cend(); i != end; ++i) {
                if (!text.contains(i.key()))
                    continue;
                QLoggingCategory * const cat = i.value();
                if (text.contains("[F]"))
                    return true;
                if (text.contains("[D]") && !cat->isDebugEnabled())
                    return false;
                if (text.contains("[W]") && !cat->isWarningEnabled())
                    return false;
                if (text.contains("[C]") && !cat->isCriticalEnabled())
                    return false;
                if (text.contains("[I]") && !cat->isInfoEnabled())
                    return false;
                return true;
            }
            return true;
        };

        return [filter, parentFilter](const QString &text) {
            return filter(text) && parentFilter(text);
        };
    }

    bool shouldFilterNewContentOnBlockCountChanged() const override
    {
        return m_filterEnabled || OutputWindow::shouldFilterNewContentOnBlockCountChanged();
    }

    LoggingCategoryRegistry m_registry{this};
    QMap<QString, QLoggingCategory *> m_categories;
    bool m_filterEnabled = false;
};

class TabWidget : public QTabWidget
{
public:
    TabWidget(QWidget *parent = nullptr);

    int addTab(QWidget *ow, QWidget* cv, const QString &label);

    QWidget* currentWidget() const;
    void setCurrentWidget(QWidget *widget);
    int indexOf(const QWidget *w) const;
    QWidget *widget(int index) const;
    QWidget *filtersWidget(int index) const;

private:
    QWidget *getActualWidget(QWidget *w, int splitterIndex) const;
};

TabWidget::TabWidget(QWidget *parent)
    : QTabWidget(parent)
{
    setTabBar(new DocumentTabBar);
    setContextMenuPolicy(Qt::CustomContextMenu);
}

int TabWidget::addTab(QWidget *ow, QWidget* cv, const QString &label)
{
    QSplitter * splitter = new QSplitter(Qt::Horizontal);
    splitter->addWidget(ow);
    splitter->setStretchFactor(0, 2);
    splitter->addWidget(cv);
    splitter->setStretchFactor(1, 1);
    return insertTab(-1, splitter, label);
}

QWidget *TabWidget::currentWidget() const
{
    return getActualWidget(QTabWidget::currentWidget(), 0);
}

void TabWidget::setCurrentWidget(QWidget *w)
{
    for (int i = 0; i < count(); ++i) {
        if (widget(i) == w)
            setCurrentIndex(i);
    }
}

int TabWidget::indexOf(const QWidget *w) const
{
    for (int i = 0; i < count(); ++i) {
        if (widget(i) == w)
            return i;
    }
    return -1;
}

QWidget *TabWidget::widget(int index) const
{
    return getActualWidget(QTabWidget::widget(index), 0);
}

QWidget *TabWidget::filtersWidget(int index) const
{
    return getActualWidget(QTabWidget::widget(index), 1);
}

QWidget *TabWidget::getActualWidget(QWidget *w, int splitterIndex) const
{
    const auto splitter = qobject_cast<QSplitter*>(w);
    if (!splitter)
        return nullptr;
    QWidget * const widget = splitter->widget(splitterIndex);
    if (widget && splitterIndex == 0 && !qobject_cast<OutputWindow *>(widget))
        return widget->findChild<OutputWindow *>();
    return widget;
}

class LoggingCategoryModel : public QAbstractListModel
{
    Q_OBJECT
public:
    using QAbstractListModel::QAbstractListModel;
    enum Column { Name, Debug, Warning, Critical, Fatal, Info };

    int columnCount(const QModelIndex &) const final { return 6; }
    int rowCount(const QModelIndex & = QModelIndex()) const final { return m_categories.size(); }

    void append(QString name, QLoggingCategory *category)
    {
        beginInsertRows(QModelIndex(), m_categories.size(), m_categories.size() + 1);
        m_categories.push_back({name, category});
        endInsertRows();
    }

    QVariant data(const QModelIndex &index, int role) const final
    {
        if (!index.isValid())
            return {};
        if (index.column() == Column::Name && role == Qt::DisplayRole)
            return m_categories.at(index.row()).first;
        if (index.column() >= Column::Debug && index.column() <= Column::Info
            && role == Qt::CheckStateRole) {
            auto entry = m_categories.at(index.row()).second;
            const bool isEnabled = entry->isEnabled(
                static_cast<QtMsgType>(index.column() - Column::Debug));
            return isEnabled ? Qt::Checked : Qt::Unchecked;
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) final
    {
        if (!index.isValid())
            return false;
        if (role == Qt::CheckStateRole && index.column() >= Column::Debug
            && index.column() <= Column::Info) {
            QtMsgType msgType = static_cast<QtMsgType>(index.column() - Column::Debug);
            QLoggingCategory * const cat = m_categories[index.row()].second;
            bool isEnabled = cat->isEnabled(msgType);
            const Qt::CheckState current = isEnabled ? Qt::Checked : Qt::Unchecked;
            if (current != value.toInt()) {
                cat->setEnabled(msgType, value.toInt() == Qt::Checked);
                emit categoryChanged(m_categories[index.row()].first, cat);
                return true;
            }
        }
        return false;
    }

    Qt::ItemFlags flags(const QModelIndex &index) const final
    {
        if (!index.isValid() || index.column() == LoggingCategoryModel::Column::Fatal)
            return Qt::NoItemFlags;
        if (index.column() == Column::Name)
            return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable;
    }

    QVariant headerData(
        int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const final
    {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
            return {};

        switch (section) {
        case Column::Name:
            return Tr::tr("Category");
        case Column::Debug:
            return Tr::tr("Debug");
        case Column::Warning:
            return Tr::tr("Warning");
        case Column::Critical:
            return Tr::tr("Critical");
        case Column::Fatal:
            return Tr::tr("Fatal");
        case Column::Info:
            return Tr::tr("Info");
        default:
            break;
        }

        return {};
    }

    void reset()
    {
        beginResetModel();
        m_categories.clear();
        endResetModel();
    }

signals:
    void categoryChanged(QString name, QLoggingCategory *category);

private:
    QList<QPair<QString, QLoggingCategory *>> m_categories;
};

AppOutputPane::RunControlTab::RunControlTab(RunControl *runControl, AppOutputWindow *w)
    : runControl(runControl)
    , window(w)
{
    if (runControl && w) {
        w->reset();
        runControl->setupFormatter(w->outputFormatter());
        sourceFilterText = runControl->outputFilterText();
    }
}

AppOutputPane::AppOutputPane() :
    m_tabWidget(new TabWidget),
    m_stopAction(new QAction(Tr::tr("Stop"), this)),
    m_closeCurrentTabAction(new QAction(Tr::tr("Close Tab"), this)),
    m_closeAllTabsAction(new QAction(Tr::tr("Close All Tabs"), this)),
    m_closeOtherTabsAction(new QAction(Tr::tr("Close Other Tabs"), this)),
    m_closeAllNonRunningTabsAction(new QAction(Tr::tr("Close All Non-Running Tabs"), this)),
    m_reRunButton(new QToolButton),
    m_stopButton(new QToolButton),
    m_attachButton(new QToolButton),
    m_settingsButton(new QToolButton),
    m_formatterWidget(new QWidget),
    m_handler(new ShowOutputTaskHandler(this,
        Tr::tr("Show &App Output"),
        Tr::tr("Show the output that generated this issue in Application Output."),
        Tr::tr("A")))
{
    setId("ApplicationOutput");
    setDisplayName(Tr::tr("Application Output"));
    setPriorityInStatusBar(60);

    ExtensionSystem::PluginManager::addObject(m_handler);

    setObjectName("AppOutputPane"); // Used in valgrind engine

    // Rerun
    m_reRunButton->setIcon(Utils::Icons::RUN_SMALL_TOOLBAR.icon());
    m_reRunButton->setToolTip(Tr::tr("Re-run this run-configuration."));
    m_reRunButton->setEnabled(false);
    connect(m_reRunButton, &QToolButton::clicked,
            this, &AppOutputPane::reRunRunControl);

    // Stop
    m_stopAction->setIcon(Utils::Icons::STOP_SMALL_TOOLBAR.icon());
    m_stopAction->setToolTip(Tr::tr("Stop running program."));
    m_stopAction->setEnabled(false);

    Core::Command *cmd = Core::ActionManager::registerAction(m_stopAction, Constants::STOP);
    cmd->setDescription(m_stopAction->toolTip());

    m_stopButton->setDefaultAction(cmd->action());

    connect(m_stopAction, &QAction::triggered,
            this, &AppOutputPane::stopRunControl);

    // Attach
    m_attachButton->setToolTip(msgAttachDebuggerTooltip());
    m_attachButton->setEnabled(false);
    m_attachButton->setIcon(Icons::DEBUG_START_SMALL_TOOLBAR.icon());

    connect(m_attachButton, &QToolButton::clicked,
            this, &AppOutputPane::attachToRunControl);

    connect(this, &IOutputPane::zoomInRequested, this, &AppOutputPane::zoomIn);
    connect(this, &IOutputPane::zoomOutRequested, this, &AppOutputPane::zoomOut);
    connect(this, &IOutputPane::resetZoomRequested, this, &AppOutputPane::resetZoom);

    m_settingsButton->setToolTip(Core::ICore::msgShowSettings());
    m_settingsButton->setIcon(Utils::Icons::SETTINGS_TOOLBAR.icon());
    connect(m_settingsButton, &QToolButton::clicked, this, [] {
        Core::ICore::showSettings(OPTIONS_PAGE_ID);
    });

    auto formatterWidgetsLayout = new QHBoxLayout;
    formatterWidgetsLayout->setContentsMargins(QMargins());
    m_formatterWidget->setLayout(formatterWidgetsLayout);

    updateFromSettings();

    // Spacer (?)
    m_tabWidget->setTabsClosable(true);
    m_tabWidget->setMovable(true);
    connect(m_tabWidget, &QTabWidget::tabCloseRequested,
            this, [this](int index) { closeTab(index); });

    connect(m_tabWidget, &QTabWidget::currentChanged,
            this, &AppOutputPane::tabChanged);
    connect(m_tabWidget, &QWidget::customContextMenuRequested,
            this, &AppOutputPane::contextMenuRequested);

    connect(SessionManager::instance(), &SessionManager::aboutToUnloadSession,
            this, &AppOutputPane::aboutToUnloadSession);
    connect(ProjectManager::instance(), &ProjectManager::projectRemoved,
            this, &AppOutputPane::projectRemoved);

    connect(&settings().overwriteBackground, &Utils::BaseAspect::changed,
            this, &AppOutputPane::updateFromSettings);
    connect(&settings().backgroundColor, &Utils::BaseAspect::changed,
            this, &AppOutputPane::updateFromSettings);

    setupFilterUi("AppOutputPane.Filter", "ProjectExplorer::Internal::AppOutputPane");
    setFilteringEnabled(false);
    setZoomButtonsEnabled(false);
    setupContext("Core.AppOutputPane", m_tabWidget);

    auto findSupport = new DelegatingFindSupport([this]() -> IFindSupport * {
        const RunControlTab *tab = currentTab();
        if (!tab)
            return nullptr;
        return tab->window ? tab->window->findSupport() : nullptr;
    });
    Aggregation::aggregate({m_tabWidget, findSupport});
    connect(m_tabWidget, &QTabWidget::currentChanged, findSupport, [findSupport] {
        emit findSupport->changed();
    });
}

AppOutputPane::~AppOutputPane()
{
    qCDebug(appOutputLog) << "AppOutputPane::~AppOutputPane: Entries left" << m_runControlTabs.size();

    for (const RunControlTab &rt : std::as_const(m_runControlTabs)) {
        delete rt.window;
        delete rt.runControl;
    }
    delete m_tabWidget;
    ExtensionSystem::PluginManager::removeObject(m_handler);
    delete m_handler;
}

AppOutputPane::RunControlTab *AppOutputPane::currentTab()
{
    return tabFor(m_tabWidget->currentWidget());
}

const AppOutputPane::RunControlTab *AppOutputPane::currentTab() const
{
    return tabFor(m_tabWidget->currentWidget());
}

RunControl *AppOutputPane::currentRunControl() const
{
    if (const RunControlTab * const tab = currentTab())
        return tab->runControl;
    return nullptr;
}

AppOutputPane::RunControlTab *AppOutputPane::tabFor(const RunControl *rc)
{
    const auto it = std::find_if(m_runControlTabs.begin(), m_runControlTabs.end(),
                                 [rc](RunControlTab &t) { return t.runControl == rc; });
    if (it == m_runControlTabs.end())
        return nullptr;
    return &*it;
}

AppOutputPane::RunControlTab *AppOutputPane::tabFor(const QWidget *outputWindow)
{
    const auto it = std::find_if(m_runControlTabs.begin(), m_runControlTabs.end(),
            [outputWindow](RunControlTab &t) { return t.window == outputWindow; });
    if (it == m_runControlTabs.end())
        return nullptr;
    return &*it;
}

const AppOutputPane::RunControlTab *AppOutputPane::tabFor(const QWidget *outputWindow) const
{
    return const_cast<AppOutputPane *>(this)->tabFor(outputWindow);
}

void AppOutputPane::updateCloseActions()
{
    const int tabCount = m_tabWidget->count();
    m_closeCurrentTabAction->setEnabled(tabCount > 0);
    m_closeAllTabsAction->setEnabled(tabCount > 0);
    m_closeOtherTabsAction->setEnabled(tabCount > 1);
}

bool AppOutputPane::aboutToClose() const
{
    return Utils::allOf(m_runControlTabs, [](const RunControlTab &rt) {
        return !rt.runControl || !rt.runControl->isRunning() || rt.runControl->promptToStopOnQuit();
    });
}

void AppOutputPane::aboutToUnloadSession()
{
    closeTabs(CloseTabWithPrompt);
}

QWidget *AppOutputPane::outputWidget(QWidget *)
{
    return m_tabWidget;
}

QList<QWidget *> AppOutputPane::toolBarWidgets() const
{
    return QList<QWidget *>{m_reRunButton, m_stopButton, m_attachButton, m_settingsButton,
                m_formatterWidget} + IOutputPane::toolBarWidgets();
}

static bool filtersAtSource(const RunControl *runControl)
{
    return runControl && runControl->filtersOutputAtSource();
}

void AppOutputPane::clearContents()
{
    if (RunControl *runControl = currentRunControl()) {
        if (clearForRunControl(runControl))
            runControl->reportOutputCleared();
        return;
    }
    auto *currentWindow = qobject_cast<Core::OutputWindow *>(m_tabWidget->currentWidget());
    if (currentWindow)
        currentWindow->clear();
}

bool AppOutputPane::hasFocus() const
{
    QWidget *widget = m_tabWidget->currentWidget();
    if (!widget)
        return false;
    return widget->window()->focusWidget() == widget;
}

bool AppOutputPane::canFocus() const
{
    return m_tabWidget->currentWidget();
}

void AppOutputPane::setFocus()
{
    if (m_tabWidget->currentWidget())
        m_tabWidget->currentWidget()->setFocus();
}

void AppOutputPane::updateFilter()
{
    RunControlTab *const tab = currentTab();
    if (!tab)
        return;
    const QString filter = filterText();
    const bool changed = tab->sourceFilterText != filter;
    QTC_ASSERT(tab->window, return);
    tab->sourceFilterText = filter;
    tab->window->updateCategoriesProperties(tab->window->registry()->categories());
    applyFilter(*tab);
    if (changed && tab->runControl)
        tab->runControl->reportOutputFilterChanged(filter);
}

void AppOutputPane::applyFilter(const RunControlTab &tab)
{
    if (filtersAtSource(tab.runControl)) {
        tab.window->updateFilterProperties({}, Qt::CaseInsensitive, false, false, 0, 0);
        return;
    }
    if (!tab.window->updateFilterProperties(filterText(), filterCaseSensitivity(),
                                            filterUsesRegexp(), filterIsInverted(),
                                            beforeContext(), afterContext()))
        tab.window->filterNewContent();
}

const QList<Core::OutputWindow *> AppOutputPane::outputWindows() const
{
    QList<Core::OutputWindow *> windows;
    for (const RunControlTab &tab : std::as_const(m_runControlTabs)) {
        if (tab.window)
            windows << tab.window;
    }
    return windows;
}

bool AppOutputPane::clearForRunControl(const RunControl *runControl)
{
    RunControlTab * const tab = tabFor(runControl);
    if (!tab || !tab->window)
        return false;
    tab->window->reset();
    runControl->setupFormatter(tab->window->outputFormatter());
    tab->window->clear();
    return true;
}

void AppOutputPane::setFilterTextForRunControl(const RunControl *runControl, const QString &text)
{
    RunControlTab * const tab = tabFor(runControl);
    if (!tab)
        return;
    tab->sourceFilterText = text;
    if (currentRunControl() == runControl)
        setFilterFieldText(text);
}

void AppOutputPane::setFilterFieldText(const QString &text)
{
    auto * const edit = qobject_cast<QLineEdit *>(filterWidget());
    QTC_ASSERT(edit, return);
    if (edit->text() == text)
        return;
    edit->setText(text);
}

void AppOutputPane::ensureWindowVisible(Core::OutputWindow *ow)
{
    m_tabWidget->setCurrentWidget(ow);
}

void AppOutputPane::createNewOutputWindow(RunControl *rc)
{
    QTC_ASSERT(rc, return);

    auto runControlChanged = [this, rc] {
        RunControl *current = currentRunControl();
        if (current && current == rc)
            enableButtons(current); // RunControl::isRunning() cannot be trusted in signal handler.
    };

    // Queued: aboutToStart() is emitted before the task tree is started, so isRunning()
    // only becomes true after initiateStart() returns.
    connect(rc, &RunControl::aboutToStart, this, runControlChanged, Qt::QueuedConnection);
    connect(rc, &RunControl::started, this, runControlChanged);
    connect(rc, &RunControl::stopped, this, [this, rc] {
        QTimer::singleShot(0, this, [this, rc] { runControlFinished(rc); });
        for (const RunControlTab &t : std::as_const(m_runControlTabs)) {
            if (t.runControl == rc) {
                if (t.window)
                    t.window->flush();
                break;
            }
        }
    });
    connect(rc, &RunControl::restarting, this, [this, rc] {
        if (const RunControlTab * const tab = tabFor(rc))
            prepareReRun(*tab);
    });
    connect(rc, &RunControl::acceptsStandardInputChanged, this, [this, rc] {
        if (const RunControlTab * const tab = tabFor(rc))
            updateInputWidget(*tab);
    });
    connect(rc, &RunControl::applicationProcessHandleChanged,
            this, &AppOutputPane::enableDefaultButtons);
    connect(rc, &RunControl::toolTipChanged, this, [this, rc] {
        const RunControlTab * const tab = tabFor(rc);
        if (!tab || !tab->window)
            return;
        m_tabWidget->setTabToolTip(m_tabWidget->indexOf(tab->window), rc->toolTip());
    });
    connect(rc, &RunControl::outputPaneActionsEnabledChanged,
            this, &AppOutputPane::enableDefaultButtons);
    connect(rc, &RunControl::appendMessage,
            this, [this, rc](const QString &out, OutputFormat format) {
                appendMessage(rc, out, format);
            });

    // First look if we can reuse a tab
    const CommandLine thisCommand = rc->commandLine();
    const FilePath thisWorkingDirectory = rc->workingDirectory();
    const Environment thisEnvironment = rc->environment();
    const auto tab = std::find_if(
        m_runControlTabs.begin(), m_runControlTabs.end(), [&](const RunControlTab &tab) {
            if (!tab.runControl || !tab.runControl->isStopped())
                return false;
            return thisCommand == tab.runControl->commandLine()
                   && thisWorkingDirectory == tab.runControl->workingDirectory()
                   && thisEnvironment == tab.runControl->environment();
        });
    const auto updateOutputFileName = [this](int index, RunControl *rc) {
        qobject_cast<OutputWindow *>(m_tabWidget->widget(index))
        //: file name suggested for saving application output, %1 = run configuration display name
        ->setOutputFileNameHint(Tr::tr("application-output-%1.txt").arg(rc->displayName()));
    };
    const auto updateOutputFiltersWidget = [this](int index, RunControl *rc) {
        const auto aspect = rc->aspectData<EnableCategoriesFilterAspect>();
        const bool filterEnabled = aspect && aspect->value;
        m_tabWidget->filtersWidget(index)->setVisible(filterEnabled);
        qobject_cast<AppOutputWindow *>(m_tabWidget->widget(index))->setFilterEnabled(filterEnabled);
    };
    if (tab != m_runControlTabs.end()) {
        // Reuse this tab
        delete tab->runControl;

        tab->runControl = rc;
        // Keep the tab's filter unless the new run control brings its own.
        if (const QString text = rc->outputFilterText(); !text.isEmpty()) {
            tab->sourceFilterText = text;
            if (currentRunControl() == rc)
                setFilterFieldText(text);
        } else if (!tab->sourceFilterText.isEmpty()) {
            rc->reportOutputFilterChanged(tab->sourceFilterText);
        }
        tab->window->reset();
        rc->setupFormatter(tab->window->outputFormatter());

        handleOldOutput(tab->window);

        // Update the title.
        const int tabIndex = m_tabWidget->indexOf(tab->window);
        QTC_ASSERT(tabIndex != -1, return);
        m_tabWidget->setTabText(tabIndex, rc->displayName());
        m_tabWidget->setTabToolTip(tabIndex, rc->toolTip());
        updateOutputFileName(tabIndex, rc);
        updateOutputFiltersWidget(tabIndex, rc);

        tab->window->scrollToBottom();
        qCDebug(appOutputLog) << "AppOutputPane::createNewOutputWindow: Reusing tab"
                              << tabIndex << "for" << rc;
        return;
    }
    // Create new
    static int counter = 0;
    Id contextId = Id(C_APP_OUTPUT).withSuffix(counter++);
    Core::Context context(contextId);
    AppOutputWindow *ow = new AppOutputWindow(context, SETTINGS_KEY, m_tabWidget);
    ow->setWindowTitle(Tr::tr("Application Output Window"));
    ow->setWindowIcon(Icons::WINDOW.icon());
    ow->setWordWrapEnabled(settings().wrapOutput());
    ow->setMaxCharCount(settings().maxCharCount());
    ow->setDiscardExcessiveOutput(settings().discardExcessiveOutput());

    const QColor bgColor = settings().effectiveBackgroundColor();
    ow->outputFormatter()->setExplicitBackgroundColor(bgColor);
    StyleHelper::modifyPaletteBase(ow, bgColor);

    auto updateFontSettings = [ow] {
        ow->setBaseFont(TextEditor::globalFontSettings().data().font());
    };

    auto updateBehaviorSettings = [ow] {
        ow->setWheelZoomEnabled(
                    TextEditor::globalBehaviorSettings().scrollWheelZooming());
    };

    updateFontSettings();
    updateBehaviorSettings();

    connect(ow, &Core::OutputWindow::wheelZoom, this, [this, ow]() {
        float fontZoom = ow->fontZoom();
        for (const RunControlTab &tab : std::as_const(m_runControlTabs))
            tab.window->setFontZoom(fontZoom);
    });
    connect(&TextEditor::globalFontSettings(), &TextEditor::FontSettings::changed,
            ow, updateFontSettings);
    connect(&TextEditor::globalBehaviorSettings(), &Utils::AspectContainer::changed,
            ow, updateBehaviorSettings);

    auto qtInternal = new QToolButton;
    qtInternal->setIcon(Core::Icons::QTLOGO.icon());
    qtInternal->setToolTip(Tr::tr("Filter Qt Internal Log Categories"));
    qtInternal->setCheckable(false);

    LoggingCategoryModel *categoryModel = new LoggingCategoryModel(this);
    QSortFilterProxyModel *sortFilterModel = new QSortFilterProxyModel(this);
    sortFilterModel->setSourceModel(categoryModel);
    sortFilterModel->sort(LoggingCategoryModel::Column::Name);
    sortFilterModel->setFilterKeyColumn(LoggingCategoryModel::Column::Name);

    connect(ow->registry(), &LoggingCategoryRegistry::newLogCategory,
            categoryModel, &LoggingCategoryModel::append);
    connect(categoryModel,&LoggingCategoryModel::categoryChanged,
            this, &AppOutputPane::updateFilter);

    BaseTreeView *categoryView = new BaseTreeView;
    categoryView->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    categoryView->setFrameStyle(QFrame::Box);
    categoryView->setAttribute(Qt::WA_MacShowFocusRect, false);
    categoryView->setSelectionMode(QAbstractItemView::SingleSelection);
    categoryView->setContextMenuPolicy(Qt::CustomContextMenu);
    categoryView->setModel(sortFilterModel);

    for (int i = LoggingCategoryModel::Column::Name + 1; i < LoggingCategoryModel::Column::Info; i++)
        categoryView->resizeColumnToContents(i);

    auto filterEdit = new Utils::FancyLineEdit;
    filterEdit->setHistoryCompleter("LogFilterCompletionHistory");
    filterEdit->setFiltering(true);
    filterEdit->setPlaceholderText(Tr::tr("Filter categories by regular expression"));
    filterEdit->setValidationFunction(
        [](const QString &input) {
            return Utils::asyncRun([input]() -> Utils::Result<QString> {
                QRegularExpression re(input);
                if (re.isValid())
                    return input;

                return ResultError(
                    Tr::tr("Invalid regular expression: %1").arg(re.errorString()));
            });
        });
    connect(filterEdit,
            &Utils::FancyLineEdit::textChanged,
            sortFilterModel,
            [sortFilterModel](const QString &f) {
                QRegularExpression re(f);
                if (re.isValid())
                    sortFilterModel->setFilterRegularExpression(f);
            });

    connect(categoryView,
            &QAbstractItemView::customContextMenuRequested,
            this,
            [=] (const QPoint &pos) {
                QModelIndex idx = categoryView->indexAt(pos);

                QMenu m;
                auto uncheckAll = new QAction(Tr::tr("Uncheck All"), &m);

                auto isTypeColumn = [](int column) {
                    return column >= LoggingCategoryModel::Column::Debug
                           && column <= LoggingCategoryModel::Column::Info;
                };

                auto setChecked = [sortFilterModel](std::initializer_list<LoggingCategoryModel::Column> columns,
                                         Qt::CheckState checked) {
                    for (int row = 0, count = sortFilterModel->rowCount(); row < count; ++row) {
                        for (int column : columns) {
                            sortFilterModel->setData(sortFilterModel->index(row, column),
                                                       checked,
                                                       Qt::CheckStateRole);
                        }
                    }
                };

                if (idx.isValid() && isTypeColumn(idx.column())) {
                    const LoggingCategoryModel::Column column = static_cast<LoggingCategoryModel::Column>(
                        idx.column());
                    bool isChecked = idx.data(Qt::CheckStateRole).toInt() == Qt::Checked;
                    const QString uncheckText = isChecked ? Tr::tr("Uncheck All %1") : Tr::tr("Check All %1");

                    uncheckAll->setText(uncheckText.arg(messageTypeToString(
                        static_cast<QtMsgType>(column - LoggingCategoryModel::Column::Debug))));

                    Qt::CheckState newState = isChecked ? Qt::Unchecked : Qt::Checked;

                    connect(uncheckAll,
                            &QAction::triggered,
                            sortFilterModel,
                            [setChecked, column, newState]() { setChecked({column}, newState); });

                } else {
                    // No need to add Fatal here, as it is read-only
                    static auto allColumns = {LoggingCategoryModel::Column::Debug,
                                              LoggingCategoryModel::Column::Warning,
                                              LoggingCategoryModel::Column::Critical,
                                              LoggingCategoryModel::Column::Info};

                    connect(uncheckAll, &QAction::triggered, sortFilterModel, [setChecked]() {
                        setChecked(allColumns, Qt::Unchecked);
                    });
                }

                m.addAction(uncheckAll);
                m.exec(categoryView->mapToGlobal(pos));
            });

    connect(qtInternal, &QToolButton::clicked, filterEdit, [filterEdit] {
        filterEdit->setText("^(qt\\.).+");
    });

    connect(ow, &OutputWindow::cleanOldOutput, ow, [ow, categoryModel]() {
        categoryModel->reset();
        ow->updateCategoriesProperties({});
        ow->registry()->reset();
    });

    QWidget* cv = new QWidget;

    using namespace Layouting;
    // clang-format off
    Column {
        noMargin,
        Row {
            qtInternal,
            filterEdit,
        },
        categoryView,
    }.attachTo(cv);
    // clang-format on

    auto inputEdit = new FancyLineEdit;
    inputEdit->setHistoryCompleter("AppOutputInputHistory");
    inputEdit->setPlaceholderText(Tr::tr("Standard input"));

    auto eofButton = new QToolButton;
    eofButton->setText(Tr::tr("EOF"));
    eofButton->setToolTip(Tr::tr("Close the standard input channel of the application."));

    auto inputWidget = new QWidget;
    inputWidget->setVisible(false);

    auto outputWidget = new QWidget;

    // clang-format off
    Row {
        noMargin,
        inputEdit,
        eofButton,
    }.attachTo(inputWidget);

    Column {
        noMargin,
        spacing(0),
        ow,
        inputWidget,
    }.attachTo(outputWidget);
    // clang-format on

    connect(inputEdit, &QLineEdit::returnPressed, this, [this, ow, inputEdit] {
        const RunControlTab * const tab = tabFor(ow);
        if (!tab || !tab->runControl || !tab->runControl->acceptsStandardInput())
            return;
        const QString text = inputEdit->text();
        tab->runControl->postMessage(text, StdOutFormat);
        tab->runControl->writeStandardInput(text + '\n');
        inputEdit->clear();
    });
    connect(eofButton, &QAbstractButton::clicked, this, [this, ow] {
        const RunControlTab * const tab = tabFor(ow);
        if (!tab || !tab->runControl || !tab->runControl->acceptsStandardInput())
            return;
        tab->runControl->closeStandardInput();
    });

    m_runControlTabs.push_back(RunControlTab(rc, ow));
    m_runControlTabs.last().inputWidget = inputWidget;
    m_tabWidget->addTab(outputWidget, cv, rc->displayName());
    m_tabWidget->setTabToolTip(m_tabWidget->count() - 1, rc->toolTip());
    updateOutputFileName(m_tabWidget->count() - 1, rc);
    updateOutputFiltersWidget(m_tabWidget->count() - 1, rc);
    qCDebug(appOutputLog) << "AppOutputPane::createNewOutputWindow: Adding tab for" << rc;
    updateCloseActions();
    setFilteringEnabled(m_tabWidget->count() > 0);
}

bool AppOutputPane::handleOldOutput(Core::OutputWindow *window) const
{
    const bool cleared = settings().cleanOldOutput();
    if (cleared)
        window->clear();
    else
        window->grayOutOldContent();

    emit window->cleanOldOutput();
    return cleared;
}

void AppOutputPane::updateFromSettings()
{
    const QColor bgColor = settings().effectiveBackgroundColor();
    for (const RunControlTab &tab : std::as_const(m_runControlTabs)) {
        tab.window->setWordWrapEnabled(settings().wrapOutput());
        tab.window->setMaxCharCount(settings().maxCharCount());
        tab.window->setDiscardExcessiveOutput(settings().discardExcessiveOutput());
        tab.window->outputFormatter()->setExplicitBackgroundColor(bgColor);
        StyleHelper::modifyPaletteBase(tab.window, bgColor);
    }
}

void AppOutputPane::appendMessage(RunControl *rc, const QString &out, OutputFormat format)
{
    RunControlTab * const tab = tabFor(rc);
    if (!tab)
        return;

    QTC_ASSERT(tab->window, return);
    if (tab->window->filterEnabled()) {
        const QStringList lines = out.split('\n');
        for (const QString &line : lines) {
            if (line.contains("_logging_categories") && line.contains("CATEGORY:")) {
                tab->window->registry()->onNewCategory(
                    line.section("CATEGORY:", 1, 1).section('\n', 0, 0));
            }
        }
    }

    QString stringToWrite;
    if (!filtersAtSource(rc) && (format == NormalMessageFormat || format == ErrorMessageFormat)) {
        stringToWrite = QTime::currentTime().toString();
        stringToWrite += ": ";
    }
    stringToWrite += out;
    tab->window->appendMessage(stringToWrite, format);

    if (format != NormalMessageFormat) {
        switch (tab->behaviorOnOutput) {
        case AppOutputPaneMode::FlashOnOutput:
            flash();
            break;
        case AppOutputPaneMode::PopupOnFirstOutput:
            tab->behaviorOnOutput = AppOutputPaneMode::FlashOnOutput;
            Q_FALLTHROUGH();
        case AppOutputPaneMode::PopupOnOutput:
            popup(NoModeSwitch);
            break;
        }
    }
}

void AppOutputPane::prepareRunControlStart(RunControl *runControl)
{
    createNewOutputWindow(runControl);
    flash(); // one flash for starting
    showTabFor(runControl);
    // Tab reuse swaps the run control in without a currentChanged: reseed.
    updateOutputVisibility();
    Id runMode = runControl->runMode();
    const auto popupMode = runMode == Constants::NORMAL_RUN_MODE
            ? settings().runOutputMode.itemValue().value<AppOutputPaneMode>()
            : runMode == Constants::DEBUG_RUN_MODE
                ? settings().debugOutputMode.itemValue().value<AppOutputPaneMode>()
                : AppOutputPaneMode::FlashOnOutput;
    setBehaviorOnOutput(runControl, popupMode);
}

void AppOutputPane::showOutputPaneForRunControl(RunControl *runControl)
{
    showTabFor(runControl);
    popup(IOutputPane::NoModeSwitch | IOutputPane::WithFocus);
}

void AppOutputPane::closeTabsWithoutPrompt()
{
    closeTabs(CloseTabNoPrompt);
}

void AppOutputPane::detachTabForRunControl(RunControl *runControl)
{
    RunControlTab * const tab = tabFor(runControl);
    if (!tab)
        return;
    tab->runControl = nullptr;
    closeTab(m_tabWidget->indexOf(tab->window), CloseTabNoPrompt);
    runControl->setOutputVisible(false);
}

void AppOutputPane::showTabFor(RunControl *rc)
{
    if (RunControlTab * const tab = tabFor(rc))
        m_tabWidget->setCurrentWidget(tab->window);
}

void AppOutputPane::setBehaviorOnOutput(RunControl *rc, AppOutputPaneMode mode)
{
    if (RunControlTab * const tab = tabFor(rc))
        tab->behaviorOnOutput = mode;
}

void AppOutputPane::reRunRunControl()
{
    RunControlTab * const tab = currentTab();
    QTC_ASSERT(tab, return);
    QTC_ASSERT(tab->runControl, return);
    QTC_ASSERT(!tab->runControl->isRunning(), return);

    prepareReRun(*tab);
    tab->runControl->initiateStart();
}

void AppOutputPane::prepareReRun(const RunControlTab &tab) const
{
    tab.window->flush();
    if (handleOldOutput(tab.window))
        tab.runControl->reportOutputCleared();
    tab.window->scrollToBottom();
}

void AppOutputPane::attachToRunControl()
{
    RunControl * const rc = currentRunControl();
    QTC_ASSERT(rc, return);
    QTC_ASSERT(rc->isRunning(), return);
    ExtensionSystem::Invoker<void>(debuggerPlugin(), "attachExternalApplication", rc);
}

void AppOutputPane::stopRunControl()
{
    RunControl * const rc = currentRunControl();
    QTC_ASSERT(rc, return);

    if (rc->isRunning()) {
        if (optionallyPromptToStop(rc)) {
            rc->initiateStop();
            enableButtons(rc);
        }
    } else {
        QTC_CHECK(false);
        rc->forceStop();
    }

    qCDebug(appOutputLog) << "AppOutputPane::stopRunControl" << rc;
}

void AppOutputPane::closeTabs(CloseTabMode mode)
{
    for (int t = m_tabWidget->count() - 1; t >= 0; t--)
        closeTab(t, mode);
}

QList<RunControl *> AppOutputPane::allRunControls() const
{
    const QList<RunControl *> list = Utils::transform<QList>(m_runControlTabs,[](const RunControlTab &tab) {
        return tab.runControl.data();
    });
    return Utils::filtered(list, [](RunControl *rc) { return rc; });
}

AppOutputSettings &AppOutputPane::settings()
{
    static AppOutputSettings theSettings;
    return theSettings;
}

void AppOutputPane::closeTab(int tabIndex, CloseTabMode closeTabMode)
{
    QWidget * const tabWidget = m_tabWidget->widget(tabIndex);
    RunControlTab *tab = tabFor(tabWidget);
    QTC_ASSERT(tab, return);

    RunControl *runControl = tab->runControl;
    Core::OutputWindow *window = tab->window;
    qCDebug(appOutputLog) << "AppOutputPane::closeTab tab" << tabIndex << runControl << window;
    // Prompt user to stop
    if (closeTabMode == CloseTabWithPrompt) {
        if (runControl && runControl->isRunning() && !optionallyPromptToStopOnClose(runControl))
            return;
        // The event loop has run, thus the ordering might have changed, a tab might
        // have been closed, so do some strange things...
        tabIndex = m_tabWidget->indexOf(tabWidget);
        tab = tabFor(tabWidget);
        if (tabIndex == -1 || !tab)
            return;
    }

    m_tabWidget->removeTab(tabIndex);
    delete window;

    Utils::erase(m_runControlTabs, [runControl](const RunControlTab &t) {
        return t.runControl == runControl; });
    if (runControl) {
        if (runControl->isRunning()) {
            connect(runControl, &RunControl::stopped, runControl, &QObject::deleteLater);
            runControl->initiateStop();
        } else {
            delete runControl;
        }
    }
    updateCloseActions();
    setFilteringEnabled(m_tabWidget->count() > 0);

    if (m_runControlTabs.isEmpty())
        hide();
}

bool AppOutputPane::optionallyPromptToStop(RunControl *runControl)
{
    bool promptToStop = ProjectExplorerSettings::get(runControl).promptToStopRunControl();
    if (!runControl->promptToStop(&promptToStop))
        return false;
    setPromptToStopSettings(promptToStop);
    return true;
}

bool AppOutputPane::optionallyPromptToStopOnClose(RunControl *runControl)
{
    // Closing a tab has its own "don't ask again" state, separate from the stop
    // button: silently killing a still-running application when merely closing
    // its output tab is more surprising than when explicitly stopping it.
    bool promptToStop = ProjectExplorerSettings::get(runControl).promptToStopCloseTab();
    if (!runControl->promptToStop(&promptToStop))
        return false;
    setPromptToStopOnCloseTabSettings(promptToStop);
    return true;
}

void AppOutputPane::projectRemoved()
{
    tabChanged(m_tabWidget->currentIndex());
}

void AppOutputPane::enableDefaultButtons()
{
    enableButtons(currentRunControl());
}

void AppOutputPane::zoomIn(int range)
{
    for (const RunControlTab &tab : std::as_const(m_runControlTabs))
        tab.window->zoomIn(range);
}

void AppOutputPane::zoomOut(int range)
{
    for (const RunControlTab &tab : std::as_const(m_runControlTabs))
        tab.window->zoomOut(range);
}

void AppOutputPane::resetZoom()
{
    for (const RunControlTab &tab : std::as_const(m_runControlTabs))
        tab.window->resetZoom();
}

void AppOutputPane::updateInputWidget(const RunControlTab &tab)
{
    if (tab.inputWidget)
        tab.inputWidget->setVisible(tab.runControl && tab.runControl->acceptsStandardInput());
}

void AppOutputPane::enableButtons(const RunControl *rc)
{
    if (rc) {
        const bool actionsEnabled = rc->outputPaneActionsEnabled();
        const bool isRunning = rc->isRunning();
        m_reRunButton->setEnabled(rc->isStopped() && actionsEnabled);
        m_reRunButton->setIcon(rc->icon().icon());
        m_stopAction->setEnabled(isRunning && actionsEnabled);
        if (actionsEnabled && isRunning && debuggerPlugin()
                && rc->applicationProcessHandle().isValid()) {
            m_attachButton->setEnabled(true);
            const QString tip = Tr::tr("PID %1").arg(rc->applicationProcessHandle().pid());
            m_attachButton->setToolTip(msgAttachDebuggerTooltip(tip));
        } else {
            m_attachButton->setEnabled(false);
            m_attachButton->setToolTip(msgAttachDebuggerTooltip());
        }
        setZoomButtonsEnabled(true);
    } else {
        m_reRunButton->setEnabled(false);
        m_reRunButton->setIcon(Utils::Icons::RUN_SMALL_TOOLBAR.icon());
        m_attachButton->setEnabled(false);
        m_attachButton->setToolTip(msgAttachDebuggerTooltip());
        m_stopAction->setEnabled(false);
        setZoomButtonsEnabled(false);
    }
    m_formatterWidget->setVisible(m_formatterWidget->layout()->count());
}

void AppOutputPane::tabChanged(int i)
{
    RunControlTab * const controlTab = tabFor(m_tabWidget->widget(i));
    setFilterOptionsVisible(!filtersAtSource(currentRunControl()));
    if (i != -1 && controlTab && QTC_GUARD(controlTab->window)) {
        const QString text = controlTab->sourceFilterText;
        if (filterText() == text)
            updateFilter();
        else
            setFilterFieldText(text);
        enableButtons(controlTab->runControl);
    } else {
        enableDefaultButtons();
    }

    updateOutputVisibility();
}

void AppOutputPane::visibilityChanged(bool visible)
{
    m_paneVisible = visible;
    updateOutputVisibility();
}

void AppOutputPane::updateOutputVisibility()
{
    const RunControlTab * const current = currentTab();
    for (const RunControlTab &tab : std::as_const(m_runControlTabs)) {
        if (tab.runControl)
            tab.runControl->setOutputVisible(m_paneVisible && &tab == current);
    }
}

void AppOutputPane::contextMenuRequested(const QPoint &pos)
{
    const int index = m_tabWidget->tabBar()->tabAt(pos);
    const QList<QAction *> actions = {m_closeCurrentTabAction, m_closeAllTabsAction,
                                      m_closeOtherTabsAction, m_closeAllNonRunningTabsAction};
    QAction *action = QMenu::exec(actions, m_tabWidget->mapToGlobal(pos), nullptr, m_tabWidget);
    if (action == m_closeAllTabsAction) {
        closeTabs(AppOutputPane::CloseTabWithPrompt);
        return;
    }

    const int currentIdx = index != -1 ? index : m_tabWidget->currentIndex();
    if (action == m_closeCurrentTabAction) {
        if (currentIdx >= 0)
            closeTab(currentIdx);
    } else if (action == m_closeOtherTabsAction) {
        for (int t = m_tabWidget->count() - 1; t >= 0; t--)
            if (t != currentIdx)
                closeTab(t);
    } else if (action == m_closeAllNonRunningTabsAction) {
        for (int t = m_tabWidget->count() - 1; t >= 0; t--) {
            const RunControlTab * const tab = tabFor(m_tabWidget->widget(t));
            if (!tab || !tab->runControl || !tab->runControl->isRunning())
                closeTab(t);
        }
    }
}

void AppOutputPane::runControlFinished(RunControl *runControl)
{
    const RunControlTab * const tab = tabFor(runControl);

    // This slot is queued, so the stop() call in closeTab might lead to this slot, after closeTab already cleaned up
    if (!tab)
        return;

    updateInputWidget(*tab);

    // Enable buttons for current
    RunControl *current = currentRunControl();

    qCDebug(appOutputLog) << "AppOutputPane::runControlFinished" << runControl
                          << m_tabWidget->indexOf(tab->window)
                          << "current" << current << m_runControlTabs.size();

    if (current && current == runControl)
        enableButtons(current);

    ProjectExplorerPlugin::updateRunActions();

    const bool isRunning = Utils::anyOf(m_runControlTabs, [](const RunControlTab &rt) {
        return rt.runControl && rt.runControl->isRunning();
    });

    if (!isRunning)
        WinDebugInterface::stop();
}

bool AppOutputPane::canNext() const
{
    return false;
}

bool AppOutputPane::canPrevious() const
{
    return false;
}

void AppOutputPane::goToNext()
{

}

void AppOutputPane::goToPrev()
{

}

bool AppOutputPane::canNavigate() const
{
    return false;
}

bool AppOutputPane::hasFilterContext() const
{
    return true;
}

static QPointer<AppOutputPane> theAppOutputPane;

AppOutputPane &appOutputPane()
{
    QTC_CHECK(!theAppOutputPane.isNull());
    return *theAppOutputPane;
}

void setupAppOutputPane()
{
    QTC_CHECK(theAppOutputPane.isNull());
    theAppOutputPane = new AppOutputPane;
}

void destroyAppOutputPane()
{
    QTC_CHECK(!theAppOutputPane.isNull());
    delete theAppOutputPane;
}

QVariant OutputColorAspect::fromSettingsValue(const QVariant &savedValue) const
{
    const QColor color = savedValue.value<QColor>();
    return color.isValid() ? color : Utils::creatorColor(Utils::Theme::PaletteBase);
}

QVariant OutputMaxCharCountAspect::fromSettingsValue(const QVariant &savedValue) const
{
    return savedValue.toInt() * 100;
}

QVariant OutputMaxCharCountAspect::toSettingsValue(const QVariant &valueToSave) const
{
    return valueToSave.toInt() / 100;
}

AppOutputSettings::AppOutputSettings()
{
    setAutoApply(false);

    runOutputMode.setSettingsKey("ProjectExplorer/Settings/ShowRunOutput");
    runOutputMode.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
    runOutputMode.setLabelText(Tr::tr("Open Application Output when running:"));
    runOutputMode.setUseDataAsSavedValue();

    debugOutputMode.setSettingsKey("ProjectExplorer/Settings/ShowDebugOutput");
    debugOutputMode.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
    debugOutputMode.setLabelText(Tr::tr("Open Application Output when debugging:"));
    debugOutputMode.setUseDataAsSavedValue();

    const QList<SelectionAspect::Option> options = {
        {Tr::tr("Always"), {}, int(AppOutputPaneMode::PopupOnOutput)},
        {Tr::tr("Never"), {}, int(AppOutputPaneMode::FlashOnOutput)},
        {Tr::tr("On First Output Only"), {}, int(AppOutputPaneMode::PopupOnFirstOutput)},
    };
    for (const auto &[selection, defaultValue] : {std::tuple(&runOutputMode,
                                                             AppOutputPaneMode::PopupOnFirstOutput),
                                                  std::tuple(&debugOutputMode,
                                                             AppOutputPaneMode::FlashOnOutput)}) {
        for (const auto &option : options)
            selection->addOption(option);
        selection->setDefaultValue(selection->indexForItemValue((int)defaultValue));
    }

    cleanOldOutput.setSettingsKey("ProjectExplorer/Settings/CleanOldAppOutput");
    cleanOldOutput.setDefaultValue(false);
    cleanOldOutput.setLabelText(Tr::tr("Clear old output on a new run"));

    mergeChannels.setSettingsKey("ProjectExplorer/Settings/MergeStdErrAndStdOut");
    mergeChannels.setDefaultValue(false);
    mergeChannels.setLabelText(Tr::tr("Merge stderr and stdout"));

    forceStderrLogging.setSettingsKey("ProjectExplorer/Settings/ForceStderrLogging");
    forceStderrLogging.setDefaultValue(true);
    forceStderrLogging.setLabelText(Tr::tr("Force Qt logging to stderr"));
    forceStderrLogging.setToolTip(
        Tr::tr("Sets QT_FORCE_STDERR_LOGGING=1 for applications that are not run in a "
               "terminal, unless their run environment sets it. Without it, a Qt built with "
               "journald support can send its messages to the system journal."));
    forceStderrLogging.setVisible(HostOsInfo::isLinuxHost());

    wrapOutput.setSettingsKey("ProjectExplorer/Settings/WrapAppOutput");
    wrapOutput.setDefaultValue(true);
    wrapOutput.setLabelText(Tr::tr("Word-wrap output"));

    discardExcessiveOutput.setSettingsKey("ProjectExplorer/Settings/DiscardAppOutput");
    discardExcessiveOutput.setDefaultValue(false);
    discardExcessiveOutput.setLabelText(Tr::tr("Discard excessive output"));

    maxCharCount.setSettingsKey("ProjectExplorer/Settings/MaxAppOutputLines");
    maxCharCount.setRange(1, INT_MAX);
    maxCharCount.setDefaultValue(Core::Constants::DEFAULT_MAX_CHAR_COUNT);

    overwriteBackground.setSettingsKey("ProjectExplorer/Settings/OverwriteBackground");
    overwriteBackground.setDefaultValue(false);
    overwriteBackground.setLabelText(Tr::tr("Overwrite background color"));
    overwriteBackground.setToolTip(Tr::tr("Customize background color of the application output.\n"
                                          "Note: existing output will not get recolored."));

    backgroundColor.setSettingsKey("ProjectExplorer/Settings/BackgroundColor");
    backgroundColor.setDefaultValue(QColor{});
    backgroundColor.setEnabler(&overwriteBackground);

    setLayouter([this] {
        // clang-format off
        using namespace Layouting;
        const QString msg = Tr::tr("Limit output to %1 characters");
        const QStringList parts = msg.split("%1") << QString() << QString();
        return Column {
            wrapOutput,
            cleanOldOutput,
            discardExcessiveOutput,
            mergeChannels,
            forceStderrLogging,
            Form {
                runOutputMode, br,
                debugOutputMode, br,
            },
            Row { parts.at(0).trimmed(), maxCharCount, parts.at(1).trimmed(), st },
            Row { overwriteBackground, backgroundColor, st },
            If (ExtensionSystem::PluginManager::specExistsAndIsEnabled("android")) >> Then {
                // Created only when used, a skipped group would leak.
                [this] {
                    return Group {
                        title(Tr::tr("Android Logcat")),
                        Column {
                            Row { logcat.viewMode, st },
                            logcat.showTimestamp,
                            logcat.showPid,
                            logcat.showTag,
                            logcat.showPackage,
                        },
                    }.emerge();
                },
            },
            st,
        };
        // clang-format on
    });

    readSettings();
}

QColor AppOutputSettings::effectiveBackgroundColor() const
{
    QColor background;
    if (overwriteBackground())
        background = backgroundColor();
    if (!background.isValid())
        background = Utils::creatorColor(Utils::Theme::PaletteBase);

    return background;
}

class AppOutputSettingsPage : public Core::IOptionsPage
{
public:
    AppOutputSettingsPage()
    {
        setId(OPTIONS_PAGE_ID);
        setDisplayName(Tr::tr("Application Output"));
        setCategory(Constants::BUILD_AND_RUN_SETTINGS_CATEGORY);
        setSettingsProvider([] { return &AppOutputPane::settings(); });
    }
};

static const AppOutputSettingsPage settingsPage;

} // namespace ProjectExplorer::Internal

namespace ProjectExplorer {

LogcatSettings::LogcatSettings(AspectContainer *container, const IntegerAspect &maxCharCount)
    : AspectContainer(container)
    , viewMode{this}
    , showTimestamp{this}
    , showPid{this}
    , showTag{this}
    , showPackage{this}
    , maxCharCount(maxCharCount)
{
    viewMode.setSettingsKey("ProjectExplorer/Settings/LogcatViewMode");
    viewMode.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
    viewMode.setDefaultValue(CompactView);
    viewMode.addOption(Tr::tr("Compact"));
    viewMode.addOption(Tr::tr("Standard"));
    viewMode.setLabelText(Tr::tr("View mode:"));

    showTimestamp.setSettingsKey("ProjectExplorer/Settings/LogcatShowTimestamp");
    showTimestamp.setDefaultValue(true);
    showTimestamp.setLabelText(Tr::tr("Show date and time"));
    showTimestamp.setToolTip(Tr::tr("Shows when the line was logged, in the format yyyy-MM-dd hh:mm:ss.zzz."));

    showPid.setSettingsKey("ProjectExplorer/Settings/LogcatShowPid");
    showPid.setDefaultValue(false);
    showPid.setLabelText(Tr::tr("Show process and thread IDs"));
    showPid.setToolTip(Tr::tr("Shows the IDs of the emitting process and thread, for example \"1483-1507\"."));

    showTag.setSettingsKey("ProjectExplorer/Settings/LogcatShowTag");
    showTag.setDefaultValue(true);
    showTag.setLabelText(Tr::tr("Show tag"));
    showTag.setToolTip(Tr::tr("Shows the log tag of the emitter, for example \"ActivityManager\"."));

    showPackage.setSettingsKey("ProjectExplorer/Settings/LogcatShowPackage");
    showPackage.setDefaultValue(true);
    showPackage.setLabelText(Tr::tr("Show package name"));
    showPackage.setToolTip(Tr::tr("Shows the package name of the emitting application, for example \"do.main.mypackage\"."));

    viewMode.addOnVolatileValueChanged(this, [this] { updateColumnToggles(); });
}

void LogcatSettings::readSettings()
{
    AspectContainer::readSettings();
    updateColumnToggles();
}

void LogcatSettings::updateColumnToggles()
{
    const bool standard = viewMode.volatileValue() == StandardView;
    for (BoolAspect *column : {&showTimestamp, &showPid, &showTag, &showPackage})
        column->setEnabled(standard);
}

const LogcatSettings &logcatSettings()
{
    return Internal::AppOutputPane::settings().logcat;
}

} // namespace ProjectExplorer

#include "appoutputpane.moc"
