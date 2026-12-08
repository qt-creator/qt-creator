// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "modemanager.h"

#include "actionmanager/actionmanager.h"
#include "actionmanager/command.h"
#include "coreplugintr.h"
#include "fancyactionbar.h"
#include "fancytabwidget.h"
#include "icore.h"
#include "imode.h"

#include <extensionsystem/pluginmanager.h>

#include <utils/algorithm.h>
#include <utils/qtcassert.h>

#include <QAction>
#include <QActionGroup>
#include <QDebug>
#include <QMap>
#include <QMouseEvent>
#include <QSet>
#include <QVector>

#ifdef WITH_TESTS
#include "coreconstants.h"

#include <QTest>
#include <QWidget>
#endif

using namespace Utils;

const char kModeOrderKey[] = "Core/ModeOrder";

namespace Core {

/*!
    \class Core::ModeManager
    \inheaderfile coreplugin/modemanager.h
    \ingroup mainclasses
    \inmodule QtCreator

    \brief The ModeManager class manages the activation of modes and the
    actions in the mode selector's tool bar.

    Modes are implemented with the IMode class. Use the ModeManager to
    force activation of a mode, or to be notified when the active mode changed.

    The ModeManager also manages the actions that are visible in the mode
    selector's toolbar. Adding actions to the tool bar should be done very
    sparingly.
*/

/*!
    \enum ModeManager::Style
    \internal
*/

/*!
    \fn void ModeManager::currentModeAboutToChange(Utils::Id mode)

    Emitted before the current mode changes to \a mode.
*/

/*!
    \fn void ModeManager::currentModeChanged(Utils::Id mode, Utils::Id oldMode)

    Emitted after the current mode changed from \a oldMode to \a mode.
*/

struct ModeManagerPrivate
{
    void showMenu(int index, QMouseEvent *event);
    void appendMode(IMode *mode, int originalIndex);
    void ensureVisibleEnabledMode();
    void enabledStateChanged(IMode *mode);
    void visibleChanged(IMode *mode);
    void activateModeHelper(Id id);
    void registerModeSelectorStyleActions();
    void updateModeSelectorStyleMenu();
    void extensionsInitializedHelper();
    void saveSettings();

    void addPendingMode(IMode *mode);

    static QList<QPointer<IMode>> modesInPriorityOrder(const QList<QPointer<IMode>> &modes);
    static QList<QPointer<IMode>> modesInPreferenceOrder(const QList<QPointer<IMode>> &modes);

    Internal::FancyTabWidget *m_modeStack;
    Internal::FancyActionBar *m_actionBar;
    QHash<QAction *, int> m_actions;
    QList<QPointer<IMode>> m_modes; // One per tab of m_modeStack, in the same order.
    QList<QPointer<IMode>> m_pendingModes; // Added, but without a tab yet.
    QList<QPointer<Command>> m_modeCommands;
    Context m_addedContexts;
    QPointer<IMode> m_previousMode;
    ModeManager::Style m_modeStyle = ModeManager::Style::IconsAndText;
    QAction *m_setModeSelectorStyleIconsAndTextAction = nullptr;
    QAction *m_setModeSelectorStyleHiddenAction = nullptr;
    QAction *m_setModeSelectorStyleIconsOnlyAction = nullptr;

    QList<Id> m_previousModes; // Includes current.

    bool m_startingUp = true;
    Id m_pendingActiveMode; // Activated while still in m_pendingModes.
};

static ModeManagerPrivate *d;
static ModeManager *m_instance = nullptr;

static auto hasId(Id id)
{
    return [id](const QPointer<IMode> &mode) { return mode && mode->id() == id; };
}

static int indexOf(Id id)
{
    for (int i = 0; i < d->m_modes.count(); ++i) {
        if (d->m_modes.at(i) && d->m_modes.at(i)->id() == id)
            return i;
    }
    qDebug() << "Warning, no such mode:" << id.toString();
    return -1;
}

void ModeManagerPrivate::showMenu(int index, QMouseEvent *event)
{
    if (index < 0) {
        ActionContainer *viewContainer = ActionManager::actionContainer(
            Constants::M_VIEW_MODESTYLES);
        QTC_ASSERT(viewContainer, return);
        QMenu *viewMenu = viewContainer->menu();
        QTC_ASSERT(viewMenu, return);
        const QList<QAction *> actions = viewMenu->actions();
        if (actions.isEmpty())
            return;
        auto menu = new QMenu(m_actionBar);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        for (QAction *a : actions)
            menu->addAction(a);
        menu->popup(event->globalPosition().toPoint());
        return;
    }
    IMode *mode = m_modes.value(index);
    QTC_ASSERT(mode, return);
    auto menu = new QMenu(m_actionBar);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    mode->addToMenu(menu);
    menu->addSeparator();
    menu->addAction(Tr::tr("Hide"), mode, [mode] { mode->setVisible(false); });
    menu->addSeparator();
    menu->addAction(m_setModeSelectorStyleIconsAndTextAction);
    menu->addAction(m_setModeSelectorStyleIconsOnlyAction);
    menu->addAction(m_setModeSelectorStyleHiddenAction);
    menu->popup(event->globalPosition().toPoint());
}

ModeManager::ModeManager(Internal::FancyTabWidget *modeStack)
{
    m_instance = this;
    d = new ModeManagerPrivate();
    d->m_modeStack = modeStack;
    d->m_previousMode.clear();
    d->m_actionBar = new Internal::FancyActionBar(modeStack);
    d->m_modeStack->addCornerWidget(d->m_actionBar);
    setModeStyle(d->m_modeStyle);

    connect(d->m_modeStack, &Internal::FancyTabWidget::currentAboutToShow,
            this, &ModeManager::currentTabAboutToChange);
    connect(d->m_modeStack, &Internal::FancyTabWidget::currentChanged,
            this, &ModeManager::currentTabChanged);
    connect(d->m_modeStack, &Internal::FancyTabWidget::menuTriggered,
            this, [](int index, QMouseEvent *e) { d->showMenu(index, e); });
    connect(d->m_modeStack, &Internal::FancyTabWidget::tabDragged, this, &ModeManager::moveMode);
}

ModeManager::~ModeManager()
{
    delete d;
    d = nullptr;
    m_instance = nullptr;
}

/*!
    Returns the id of the current mode.

    \sa activateMode()
    \sa currentMode()
*/
Id ModeManager::currentModeId()
{
    int currentIndex = d->m_modeStack->currentIndex();
    if (currentIndex < 0)
        return Id();
    QTC_ASSERT(currentIndex < d->m_modes.size() && d->m_modes.at(currentIndex), return Id());
    return d->m_modes.at(currentIndex)->id();
}

/*!
    Returns the mode with the ID \a id, or \c nullptr if no such mode
    has been registered.

    \sa activateMode()
    \sa currentMode()
*/
IMode *ModeManager::findMode(Id id)
{
    if (IMode *mode = Utils::findOrDefault(d->m_modes, hasId(id)))
        return mode;
    return Utils::findOrDefault(d->m_pendingModes, hasId(id));
}

/*!
    Makes the mode with ID \a id the current mode.

    \sa currentMode()
    \sa currentModeId()
    \sa currentModeAboutToChange()
    \sa currentModeChanged()
*/
void ModeManager::activateMode(Id id)
{
    d->activateModeHelper(id);
}

void ModeManager::activatePreviousMode()
{
    if (d->m_previousModes.size() >= 2) {
        d->m_previousModes.takeLast(); // The current mode.
        activateMode(d->m_previousModes.takeLast());
    }
}

void ModeManagerPrivate::activateModeHelper(Id id)
{
    if (ExtensionSystem::PluginManager::isShuttingDown())
        return;
    if (m_startingUp || (id.isValid() && Utils::anyOf(m_pendingModes, hasId(id)))) {
        m_pendingActiveMode = id;
    } else {
        m_pendingActiveMode = {};
        const int currentIndex = m_modeStack->currentIndex();
        const int newIndex = id.isValid() ? indexOf(id) : -1;
        if (newIndex >= 0 && newIndex != currentIndex) {
            m_modes.at(newIndex)->setVisible(true);
            m_modeStack->setCurrentIndex(newIndex);
        }
    }
}

void ModeManagerPrivate::registerModeSelectorStyleActions()
{
    ActionContainer *mview = ActionManager::actionContainer(Constants::M_VIEW);

    // Cycle Mode Selector Styles
    ActionBuilder(m_instance, Constants::CYCLE_MODE_SELECTOR_STYLE)
        .setText(Tr::tr("Cycle Mode Selector Styles"))
        .addOnTriggered([] { ModeManager::cycleModeStyle(); });

    // Mode Selector Styles
    ActionContainer *mmodeLayouts = ActionManager::createMenu(Constants::M_VIEW_MODESTYLES);
    mview->addMenu(mmodeLayouts, Constants::G_VIEW_MODES);
    QMenu *styleMenu = mmodeLayouts->menu();
    styleMenu->setTitle(Tr::tr("Modes"));
    auto *stylesGroup = new QActionGroup(styleMenu);
    stylesGroup->setExclusive(true);

    mmodeLayouts->addSeparator(Constants::G_DEFAULT_THREE);

    ActionBuilder(m_instance, "QtCreator.Modes.IconsAndText")
        .setText(Tr::tr("Icons and Text"))
        .setCheckable(true)
        .addOnTriggered([] { ModeManager::setModeStyle(ModeManager::Style::IconsAndText); })
        .addToContainer(Constants::M_VIEW_MODESTYLES, Constants::G_DEFAULT_THREE)
        .bindContextAction(&m_setModeSelectorStyleIconsAndTextAction);
    stylesGroup->addAction(m_setModeSelectorStyleIconsAndTextAction);

    ActionBuilder(m_instance, "QtCreator.Modes.IconsOnly")
        .setText(Tr::tr("Icons Only"))
        .setCheckable(true)
        .addOnTriggered([] { ModeManager::setModeStyle(ModeManager::Style::IconsOnly); })
        .addToContainer(Constants::M_VIEW_MODESTYLES, Constants::G_DEFAULT_THREE)
        .bindContextAction(&m_setModeSelectorStyleIconsOnlyAction);
    stylesGroup->addAction(m_setModeSelectorStyleIconsOnlyAction);

    ActionBuilder(m_instance, "QtCreator.Modes.Hidden")
        .setText(Tr::tr("Hidden"))
        .setCheckable(true)
        .addOnTriggered([] { ModeManager::setModeStyle(ModeManager::Style::Hidden); })
        .addToContainer(Constants::M_VIEW_MODESTYLES, Constants::G_DEFAULT_THREE)
        .bindContextAction(&m_setModeSelectorStyleHiddenAction);
    stylesGroup->addAction(m_setModeSelectorStyleHiddenAction);
    updateModeSelectorStyleMenu();
}

void ModeManagerPrivate::updateModeSelectorStyleMenu()
{
    if (!m_setModeSelectorStyleHiddenAction) // actions not yet created
        return;
    switch (m_modeStyle) {
    case ModeManager::Style::IconsAndText:
        m_setModeSelectorStyleIconsAndTextAction->setChecked(true);
        break;
    case ModeManager::Style::IconsOnly:
        m_setModeSelectorStyleIconsOnlyAction->setChecked(true);
        break;
    case ModeManager::Style::Hidden:
        m_setModeSelectorStyleHiddenAction->setChecked(true);
        break;
    }
}

void ModeManager::extensionsInitialized()
{
    connect(
        ICore::instance(),
        &ICore::saveSettingsRequested,
        m_instance,
        [](ICore::SaveSettingsReason reason) {
            if (reason == ICore::MainWindowClosing)
                d->saveSettings();
        });
    d->extensionsInitializedHelper();
}

QList<QPointer<IMode>> ModeManagerPrivate::modesInPriorityOrder(const QList<QPointer<IMode>> &modes)
{
    QList<QPointer<IMode>> result = filtered(modes, [](QPointer<IMode> m) { return !m.isNull(); });
    Utils::sort(result, &IMode::priority);
    std::reverse(result.begin(), result.end());
    return result;
}

QList<QPointer<IMode>> ModeManagerPrivate::modesInPreferenceOrder(
    const QList<QPointer<IMode>> &modes)
{
    const auto ids
        = Utils::transform(ICore::settings()->value(kModeOrderKey).toList(), &Id::fromSetting);
    if (ids.isEmpty())
        return modesInPriorityOrder(modes);
    QSet<IMode *> toAdd = Utils::transform<QSet>(modes, [](const QPointer<IMode> &m) {
        return m.data();
    });
    QList<QPointer<IMode>> result;
    for (const Id &id : ids) {
        IMode *mode = Utils::findOrDefault(modes, hasId(id));
        if (!mode)
            continue;
        result.append(mode);
        toAdd.remove(mode);
    }
    // Add everything that didn't appear in the settings
    // Try to order by priority as best as possible
    for (IMode *mode : std::as_const(toAdd)) {
        if (!mode)
            continue;
        for (int i = 0; i <= result.size(); i++) {
            if (i == result.size() || mode->priority() >= result.at(i)->priority()) {
                result.insert(i, mode);
                break;
            }
        }
    }
    return result;
}

void ModeManagerPrivate::extensionsInitializedHelper()
{
    m_startingUp = false;
    registerModeSelectorStyleActions();

    const QList<QPointer<IMode>> modes = std::exchange(m_pendingModes, {});
    const QList<QPointer<IMode>> originalOrder = modesInPriorityOrder(modes);
    const QList<QPointer<IMode>> preferenceOrder = modesInPreferenceOrder(modes);
    for (const QPointer<IMode> &mode : preferenceOrder) {
        if (!mode)
            continue;
        appendMode(mode, originalOrder.indexOf(mode));
    }

    if (m_pendingActiveMode.isValid())
        activateModeHelper(m_pendingActiveMode);
}

void ModeManagerPrivate::saveSettings()
{
    if (m_modes == modesInPriorityOrder(m_modes)) {
        ICore::settings()->remove(kModeOrderKey);
    } else {
        ICore::settings()
            ->setValue(kModeOrderKey, Utils::transform(m_modes, [](const QPointer<IMode> &m) {
                           return m ? m->id().toSetting() : QVariant();
                       }));
    }
}

void ModeManager::addMode(IMode *mode)
{
    QTC_ASSERT(mode, return);
    d->m_pendingModes.append(mode);
    if (d->m_startingUp)
        return;

    // The initial batch of modes has already been laid out, so a mode added at
    // runtime (e.g. by a Lua script plugin loaded after startup) must build its
    // tab now. But IMode's constructor calls addMode() before the caller has
    // set the id/widget/..., so defer the tab creation to the next event-loop
    // turn, by which time the mode is fully configured. removeMode() undoes it.
    const QPointer<IMode> guarded(mode);
    QMetaObject::invokeMethod(
        ICore::instance(), [guarded] { d->addPendingMode(guarded); }, Qt::QueuedConnection);
}

void ModeManagerPrivate::addPendingMode(IMode *mode)
{
    m_pendingModes.removeIf([](const QPointer<IMode> &m) { return m.isNull(); });
    if (!mode || !m_pendingModes.removeOne(mode))
        return; // Removed in the meantime.

    appendMode(mode, m_modes.size());

    if (m_pendingActiveMode.isValid() && m_pendingActiveMode == mode->id()) {
        m_pendingActiveMode = {};
        activateModeHelper(mode->id());
    }
}

void ModeManagerPrivate::appendMode(IMode *mode, int originalIndex)
{
    const int index = m_modeCommands.count();

    m_modes.append(mode);

    m_modeStack->insertTab(index, mode->widget(), mode->icon(), mode->displayName(), mode->hasMenu());
    m_modeStack->setTabEnabled(index, mode->isEnabled());
    m_modeStack->setTabVisible(index, mode->isVisible());

    // Register mode shortcut
    const Id actionId = mode->id().withPrefix("QtCreator.Mode.");
    QAction *action = new QAction(Tr::tr("Switch to %1 Mode").arg("<b>" + mode->displayName() + "</b>"), m_instance);
    Command *cmd = ActionManager::registerAction(action, actionId);
    cmd->setDefaultKeySequence(QKeySequence(
        useMacShortcuts ? QString("Meta+%1").arg(originalIndex + 1)
                        : QString("Ctrl+%1").arg(originalIndex + 1)));
    m_modeCommands.append(cmd);

    m_modeStack->setTabToolTip(index, cmd->action()->toolTip());
    QObject::connect(cmd, &Command::keySequenceChanged, m_instance, [cmd, mode, this] {
        const int index = m_modes.indexOf(mode);
        QTC_ASSERT(index >= 0, return);
        m_modeStack->setTabToolTip(index, cmd->action()->toolTip());
    });

    Id id = mode->id();
    QObject::connect(action, &QAction::triggered, m_instance, [this, id] {
        ModeManager::activateMode(id);
        ICore::raiseWindow(m_modeStack);
    });

    QObject::connect(mode, &IMode::enabledStateChanged,
                     m_instance, [this, mode] { enabledStateChanged(mode); });

    // view action
    QAction *toggleAction;
    ActionBuilder(m_instance, mode->id().withPrefix("QtCreator.Modes.View."))
        //: %1 = name of a mode
        .setText(Tr::tr("Show %1").arg(mode->displayName()))
        .setCheckable(true)
        .setChecked(mode->isVisible())
        .addToContainer(Constants::M_VIEW_MODESTYLES)
        .bindContextAction(&toggleAction)
        .addOnTriggered(mode, [mode](bool checked) { mode->setVisible(checked); });
    QObject::connect(
        mode, &IMode::visibleChanged, m_instance, [this, mode, toggleAction](bool visible) {
            toggleAction->setChecked(visible);
            visibleChanged(mode);
        });
}

void ModeManager::removeMode(IMode *mode)
{
    if (d->m_pendingModes.removeOne(mode)) {
        if (d->m_pendingActiveMode.isValid() && d->m_pendingActiveMode == mode->id())
            d->m_pendingActiveMode = {};
        return;
    }

    const int index = d->m_modes.indexOf(mode);
    QTC_ASSERT(index >= 0, return);

    // Any other mode stays current. Otherwise the closest usable one takes over,
    // preferring the ones before.
    if (index == d->m_modeStack->currentIndex()) {
        const auto isUsable = [](int i) {
            const IMode * const other = d->m_modes.value(i);
            return other && other->isEnabled() && other->isVisible();
        };
        for (int distance = 1; distance < d->m_modes.size(); ++distance) {
            if (isUsable(index - distance)) {
                d->m_modeStack->setCurrentIndex(index - distance);
                break;
            }
            if (isUsable(index + distance)) {
                d->m_modeStack->setCurrentIndex(index + distance);
                break;
            }
        }
        QTC_CHECK(d->m_modeStack->currentIndex() != index);
    }
    d->m_modes.remove(index);
    d->m_modeCommands.remove(index);
    d->m_modeStack->removeTab(index);
}

void ModeManagerPrivate::ensureVisibleEnabledMode()
{
    // Make sure we leave any disabled mode to prevent possible crashes:
    IMode *mode = ModeManager::currentMode();
    if (!mode || !mode->isEnabled() || !mode->isVisible()) {
        // This assumes that there is always at least one enabled mode.
        for (int i = 0; i < m_modes.count(); ++i) {
            IMode *other = m_modes.at(i);
            if (other && other->isEnabled() && other->isVisible()) {
                ModeManager::activateMode(other->id());
                return;
            }
        }
        ModeManager::activateMode({});
    }
}

void ModeManagerPrivate::enabledStateChanged(IMode *mode)
{
    int index = m_modes.indexOf(mode);
    QTC_ASSERT(index >= 0, return);
    m_modeStack->setTabEnabled(index, mode->isEnabled());

    ensureVisibleEnabledMode();
}

void ModeManagerPrivate::visibleChanged(IMode *mode)
{
    int index = m_modes.indexOf(mode);
    QTC_ASSERT(index >= 0, return);
    m_modeStack->setTabVisible(index, mode->isVisible());

    ensureVisibleEnabledMode();
}

/*!
    Adds the \a action to the mode selector's tool bar.
    Actions are sorted by \a priority in descending order.
    The visible actions in \a contextMenuActions are offered in the
    context menu of the action's button.
    Use this functionality very sparingly.
*/
void ModeManager::addAction(QAction *action, int priority,
                            const QList<QAction *> &contextMenuActions)
{
    d->m_actions.insert(action, priority);

    // Count the number of commands with a higher priority
    int index = 0;
    for (int p : std::as_const(d->m_actions)) {
        if (p > priority)
            ++index;
    }

    d->m_actionBar->insertAction(index, action, contextMenuActions);
}

/*!
    \internal
*/
void ModeManager::addProjectSelector(QAction *action)
{
    d->m_actionBar->addProjectSelector(action);
    d->m_actions.insert(0, INT_MAX);
}

void ModeManager::currentTabAboutToChange(int index, bool *okToSwitch)
{
    Id oldModeId = d->m_previousMode ? d->m_previousMode->id() : Id();

    IMode *mode = d->m_modes.value(index, nullptr);
    emit currentModeAboutToChange(mode ? mode->id() : Id(), oldModeId, okToSwitch);
}

void ModeManager::currentTabChanged(int index)
{
    // Tab index changes to -1 when there is no tab left.
    if (index < 0)
        return;

    IMode *mode = d->m_modes.at(index);
    if (!mode)
        return;

    if (mode == d->m_previousMode)
        return;

    IMode *oldMode = d->m_previousMode;
    d->m_previousMode = mode;

    // Set the mode's context regardless of focus widget.
    // Whenever a mode is active, it's Context is active.
    ICore::updateAdditionalContexts(d->m_addedContexts, mode->context());
    d->m_addedContexts = mode->context();

    // Trim stack a bit if it is getting too long.
    if (d->m_previousModes.size() >= 10)
        d->m_previousModes.takeFirst();

    const Id modeId = mode->id();
    d->m_previousModes.append(modeId);

    emit currentModeChanged(modeId, oldMode ? oldMode->id() : Id());
    emit currentMainWindowChanged();
}

void ModeManager::moveMode(int fromIndex, int toIndex)
{
    IMode *mode = d->m_modes.at(fromIndex);
    Command *cmd = d->m_modeCommands.at(fromIndex);

    d->m_modes.removeAt(fromIndex);
    d->m_modeCommands.removeAt(fromIndex);

    d->m_modes.insert(toIndex, mode);
    d->m_modeCommands.insert(toIndex, cmd);

    d->m_modeStack->moveTab(fromIndex, toIndex);
}

void ModeManager::aboutToShutdown()
{
    disconnect(d->m_modeStack, nullptr, this, nullptr);
}

/*!
    \internal
*/
void ModeManager::setFocusToCurrentMode()
{
    IMode *mode = findMode(currentModeId());
    QTC_ASSERT(mode, return);
    QWidget *widget = mode->widget();
    if (widget) {
        QWidget *focusWidget = widget->focusWidget();
        if (!focusWidget)
            focusWidget = widget;
        focusWidget->setFocus();
    }
}

/*!
    \internal
*/
void ModeManager::setModeStyle(ModeManager::Style style)
{
    const bool visible = style != Style::Hidden;
    const bool iconsOnly = style == Style::IconsOnly;

    d->m_modeStyle = style;
    d->m_actionBar->setIconsOnly(iconsOnly);
    d->m_modeStack->setIconsOnly(iconsOnly);
    d->m_modeStack->setSelectionWidgetVisible(visible);

    d->updateModeSelectorStyleMenu();
}

/*!
    \internal
*/
void ModeManager::cycleModeStyle()
{
    auto nextStyle = Style((int(modeStyle()) + 1) % 3);
    setModeStyle(nextStyle);
}

static QSet<Id> &modesWithOwnLayout()
{
    static QSet<Id> theModes;
    return theModes;
}

void ModeManager::setModeKeepsOwnLayout(Id mode)
{
    modesWithOwnLayout().insert(mode);
}

bool ModeManager::modeKeepsOwnLayout(Id mode)
{
    return modesWithOwnLayout().contains(mode);
}

/*!
    \internal
*/
ModeManager::Style ModeManager::modeStyle()
{
    return d->m_modeStyle;
}

/*!
    Returns the pointer to the instance. Only use for connecting to signals.
*/
ModeManager *ModeManager::instance()
{
    return m_instance;
}

/*!
    Returns a pointer to the current mode.

    \sa activateMode()
    \sa currentModeId()
*/
IMode *ModeManager::currentMode()
{
    const int currentIndex = d->m_modeStack->currentIndex();
    return currentIndex < 0 ? nullptr : d->m_modes.at(currentIndex);
}

} // namespace Core

#ifdef WITH_TESTS

namespace Core::Internal {

// Modes added at runtime, as a script plugin adds them. They come after all others.
class TestModes final
{
public:
    ~TestModes()
    {
        for (IMode *mode : std::as_const(m_modes)) {
            if (ModeManager::findMode(mode->id()) == mode)
                ModeManager::removeMode(mode);
            delete mode;
        }
    }

    IMode *add(Id id)
    {
        auto mode = new IMode;
        mode->setId(id);
        mode->setDisplayName(id.toString());
        mode->setWidgetCreator([] { return new QWidget; });
        m_modes.append(mode);
        return mode;
    }

    // The tabs of modes added at runtime come with the next event loop turn.
    static bool waitForTabs()
    {
        return QTest::qWaitFor([] { return d->m_pendingModes.isEmpty(); });
    }

private:
    QList<IMode *> m_modes;
};

static bool isShown(IMode *mode)
{
    return mode->widget()->isVisibleTo(mode->widget()->window());
}

class ModeManagerTest final : public QObject
{
    Q_OBJECT

private slots:
    void cleanup() { ModeManager::activateMode(Constants::MODE_EDIT); }

    void testRemovingOtherModesKeepsTheCurrentOne()
    {
        TestModes modes;
        IMode * const first = modes.add("Test.Others.FirstMode");
        IMode * const second = modes.add("Test.Others.SecondMode");
        QVERIFY(modes.waitForTabs());
        ModeManager::activateMode(Constants::MODE_EDIT);

        // Removing the last mode must not change the current one, either.
        ModeManager::removeMode(second);
        ModeManager::removeMode(first);
        QCOMPARE(ModeManager::currentModeId(), Id(Constants::MODE_EDIT));
    }

    void testRemovingAnEarlierModeKeepsTheCurrentOne()
    {
        TestModes modes;
        IMode * const first = modes.add("Test.Earlier.FirstMode");
        IMode * const second = modes.add("Test.Earlier.SecondMode");
        QVERIFY(modes.waitForTabs());
        ModeManager::activateMode(second->id());

        ModeManager::removeMode(first);
        QCOMPARE(ModeManager::currentMode(), second);
        QVERIFY(isShown(second));
    }

    void testRemovingTheCurrentModeMakesTheOneBeforeCurrent()
    {
        TestModes modes;
        IMode * const first = modes.add("Test.Current.FirstMode");
        IMode * const second = modes.add("Test.Current.SecondMode");
        QVERIFY(modes.waitForTabs());
        ModeManager::activateMode(first->id());
        const int index = d->m_modes.indexOf(first);
        QVERIFY(index > 0);
        IMode * const before = d->m_modes.at(index - 1);

        ModeManager::removeMode(first);
        QCOMPARE(ModeManager::currentMode(), before);
        QVERIFY(isShown(before));
        QVERIFY(!isShown(second));
    }

    void testRemovingTheCurrentModeSkipsHiddenAndDisabledModes()
    {
        TestModes modes;
        IMode * const hidden = modes.add("Test.Skips.HiddenMode");
        IMode * const disabled = modes.add("Test.Skips.DisabledMode");
        IMode * const current = modes.add("Test.Skips.CurrentMode");
        QVERIFY(modes.waitForTabs());
        ModeManager::activateMode(current->id());
        hidden->setVisible(false);
        disabled->setEnabled(false);
        const int index = d->m_modes.indexOf(hidden);
        QVERIFY(index > 0);
        IMode * const before = d->m_modes.at(index - 1);
        QVERIFY(before->isEnabled() && before->isVisible());

        ModeManager::removeMode(current);
        QCOMPARE(ModeManager::currentMode(), before);
        QVERIFY(isShown(before));
    }

    void testRemovingAModeBeforeItHasATab()
    {
        TestModes modes;
        IMode * const removed = modes.add("Test.Pending.RemovedMode");
        const int tabCount = d->m_modes.size();
        QCOMPARE(ModeManager::findMode(removed->id()), removed);

        ModeManager::removeMode(removed);
        QCOMPARE(ModeManager::findMode(removed->id()), nullptr);
        IMode * const later = modes.add("Test.Pending.LaterMode");
        QVERIFY(modes.waitForTabs());
        QCOMPARE(d->m_modes.size(), tabCount + 1);
        QCOMPARE(d->m_modes.last(), later);
    }

    void testActivatingAModeBeforeItHasATab()
    {
        TestModes modes;
        IMode * const mode = modes.add("Test.Pending.ActivatedMode");

        ModeManager::activateMode(mode->id());
        QVERIFY(modes.waitForTabs());
        QCOMPARE(ModeManager::currentMode(), mode);
        QVERIFY(isShown(mode));
    }

    void testAModeAddedAtRuntimeGetsItsOwnShortcut()
    {
        TestModes modes;
        modes.add("Test.Shortcut.Mode");
        QVERIFY(modes.waitForTabs());

        const QList<QKeySequence> keys = d->m_modeCommands.last()->defaultKeySequences();
        QCOMPARE(keys.size(), 1);
        for (int i = 0; i < d->m_modeCommands.size() - 1; ++i)
            QVERIFY(!d->m_modeCommands.at(i)->defaultKeySequences().contains(keys.first()));
    }
};

QObject *createModeManagerTest()
{
    return new ModeManagerTest;
}

} // namespace Core::Internal

#include "modemanager.moc"

#endif // WITH_TESTS
