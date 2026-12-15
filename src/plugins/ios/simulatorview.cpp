// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulatorview.h"

#include "iosconstants.h"
#include "iostr.h"
#include "simulatorcontrol.h"
#include "simulatordevice.h"
#include "simulatorscreen.h"

#include <coreplugin/icore.h>
#include <coreplugin/inavigationwidgetfactory.h>
#include <coreplugin/navigationwidget.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/detachablewidget.h>
#include <utils/filepath.h>
#include <utils/globaltasktree.h>
#include <utils/icon.h>
#include <utils/qtcprocess.h>
#include <utils/qtcsettings.h>
#include <utils/qtdesignwidgets.h>
#include <utils/shutdownguard.h>
#include <utils/stylehelper.h>
#include <utils/temporarydirectory.h>
#include <utils/temporaryfile.h>
#include <utils/theme/theme.h>
#include <utils/utilsicons.h>

#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

using namespace Core;
using namespace Utils;

namespace Ios::Internal {

namespace {

constexpr int screenshotIntervalMs = 1000;
const char showDeviceFrameKey[] = "IosSimulatorView/ShowDeviceFrame";
const char blockShortcutsKey[] = "IosSimulatorView/BlockShortcuts";

FilePath xcrunPath()
{
    static FilePath xcrun = FilePath::fromString("xcrun").searchInPath();
    return xcrun;
}

QString deviceItemText(const SimulatorInfo &sim)
{
    return QStringLiteral("%1 (iOS %2)").arg(sim.name, sim.runtime.version);
}

Theme::Color stateColor(const SimulatorInfo &sim)
{
    if (sim.isBooted())
        return Theme::Token_Notification_Success_Default;
    if (sim.isShutdown() || sim.identifier.isEmpty())
        return Theme::Token_Text_Subtle;
    return Theme::Token_Notification_Alert_Default;
}

Icon simulatorIcon(const QString &name)
{
    return Icon({{FilePath::fromString(":/ios/images/simulator_" + name + ".png"),
                  Theme::IconsBaseColor}});
}

QtcIconButton *iconButton(const QString &text, const QIcon &icon)
{
    auto button = new QtcIconButton;
    button->setText(text);
    button->setToolTip(text);
    button->setIcon(icon);
    button->setFocusPolicy(Qt::TabFocus);
    return button;
}

void setTextColor(QLabel *label, Theme::Color color)
{
    QPalette palette = label->palette();
    palette.setColor(QPalette::WindowText, creatorColor(color));
    label->setPalette(palette);
}

void paintStatusDot(QPainter &painter, const QRectF &rect, Theme::Color color)
{
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(creatorColor(color));
    const int diameter = StyleHelper::SpacingTokens::PrimitiveM;
    QRectF dot(0, 0, diameter, diameter);
    dot.moveCenter(rect.center());
    painter.drawEllipse(dot);
}

// The status dot as the icon of a simulator in the list.
QIcon statusIcon(Theme::Color color, qreal devicePixelRatio)
{
    const int side = StyleHelper::SpacingTokens::PrimitiveXl;
    QPixmap pixmap(QSize(side, side) * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    paintStatusDot(painter, QRectF(0, 0, side, side), color);
    return pixmap;
}

class Separator final : public QWidget
{
public:
    explicit Separator(Qt::Orientation orientation)
    {
        if (orientation == Qt::Vertical) {
            setFixedWidth(1);
            setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        } else {
            setFixedHeight(1);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        }
    }

private:
    void paintEvent(QPaintEvent *) final
    {
        QPainter(this).fillRect(rect(), creatorColor(Theme::Token_Stroke_Subtle));
    }
};

// The panel around the buttons below the screen.
class ButtonPanel final : public QWidget
{
private:
    void paintEvent(QPaintEvent *) final
    {
        QPainter painter(this);
        StyleHelper::drawCardBg(&painter, rect(), creatorColor(Theme::Token_Background_Muted),
                                QPen(creatorColor(Theme::Token_Stroke_Subtle)));
    }
};

// Updates the list of simulators when it opens, as their states change elsewhere too.
class DeviceBox final : public QtcComboBox
{
public:
    explicit DeviceBox(const std::function<void()> &aboutToShowPopup)
        : QtcComboBox(QtcComboBox::SmallPrimary)
        , m_aboutToShowPopup(aboutToShowPopup)
    {}

private:
    void showPopup() final
    {
        m_aboutToShowPopup();
        QtcComboBox::showPopup();
    }

    std::function<void()> m_aboutToShowPopup;
};

} // namespace

// The dot in front of the state of the simulator.
class StatusDot final : public QWidget
{
public:
    StatusDot()
    {
        const int diameter = StyleHelper::SpacingTokens::PrimitiveM;
        setFixedSize(diameter, diameter);
    }

    void setColor(Theme::Color color)
    {
        m_color = color;
        update();
    }

private:
    void paintEvent(QPaintEvent *) final
    {
        QPainter painter(this);
        paintStatusDot(painter, rect(), m_color);
    }

    Theme::Color m_color = Theme::Token_Text_Subtle;
};

SimulatorView::SimulatorView(QWidget *parent)
    : QWidget(parent)
{
    m_deviceBox = new DeviceBox([this] { updateDevices(); });
    m_runButton = new QtcButton(Tr::tr("Boot"), QtcButton::SmallSecondary);
    m_simulatorAppButton = new QtcButton({}, QtcButton::SmallSecondary);
    m_popOutButton = iconButton(Tr::tr("Open in Separate Window"),
                                Icons::POP_OUT_TOOLBAR.icon());
    m_rotateLeftButton = iconButton(Tr::tr("Rotate Left"), Icons::ROTATE_LEFT_TOOLBAR.icon());
    m_rotateRightButton = iconButton(Tr::tr("Rotate Right"),
                                     Icons::ROTATE_RIGHT_TOOLBAR.icon());
    m_foldButton = iconButton(Tr::tr("Fold"), simulatorIcon("fold").icon());
    m_halfFoldButton = iconButton(Tr::tr("Half Fold"), Icons::FOLDABLE_TOOLBAR.icon());
    m_unfoldButton = iconButton(Tr::tr("Unfold"), simulatorIcon("unfold").icon());
    m_deviceFrameButton = iconButton(Tr::tr("Device Frame"),
                                     Icons::DEVICE_FRAME_TOOLBAR.icon());
    m_deviceFrameButton->setCheckable(true);
    m_deviceFrameButton->setChecked(ICore::settings()->value(showDeviceFrameKey, true).toBool());
    m_blockShortcutsButton = iconButton(Tr::tr("Block Shortcuts"),
                                        simulatorIcon("keyboardlock").icon());
    m_blockShortcutsButton->setCheckable(true);
    m_blockShortcutsButton->setChecked(ICore::settings()->value(blockShortcutsKey, false).toBool());
    m_homeButton = iconButton(Tr::tr("Home"), Icons::HOME_TOOLBAR.icon());

    m_statusDot = new StatusDot;
    m_stateLabel = new QLabel;
    m_stateLabel->setFont(StyleHelper::uiFont(StyleHelper::UiElementH6));
    setTextColor(m_stateLabel, Theme::Token_Text_Default);
    m_detailLabel = new QLabel;
    m_detailLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_detailLabel->setFont(StyleHelper::uiFont(StyleHelper::UiElementBody2));
    setTextColor(m_detailLabel, Theme::Token_Text_Muted);
    m_identifierLabel = new QLabel;
    m_identifierLabel->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_identifierLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setTextColor(m_identifierLabel, Theme::Token_Text_Muted);

    connect(m_runButton, &QAbstractButton::clicked, this, &SimulatorView::toggleRunning);
    connect(m_simulatorAppButton, &QAbstractButton::clicked, this, [] { openSimulatorApp(); });
    connect(m_rotateLeftButton, &QAbstractButton::clicked,
            this, [this] { m_screen->rotateLeft(); });
    connect(m_homeButton, &QAbstractButton::pressed,
            this, [this] { m_screen->setHomeButtonPressed(true); });
    connect(m_homeButton, &QAbstractButton::released,
            this, [this] { m_screen->setHomeButtonPressed(false); });
    connect(m_rotateRightButton, &QAbstractButton::clicked,
            this, [this] { m_screen->rotateRight(); });
    connect(m_foldButton, &QAbstractButton::clicked, this, [this] {
        m_screen->setHingeAngle(foldedHingeAngle);
    });
    connect(m_halfFoldButton, &QAbstractButton::clicked, this, [this] {
        m_screen->setHingeAngle(halfFoldedHingeAngle);
    });
    connect(m_unfoldButton, &QAbstractButton::clicked, this, [this] {
        m_screen->setHingeAngle(unfoldedHingeAngle);
    });
    connect(m_deviceFrameButton, &QAbstractButton::toggled, this, [this](bool show) {
        ICore::settings()->setValue(showDeviceFrameKey, show);
        m_screen->setShowDeviceFrame(show);
    });
    connect(m_blockShortcutsButton, &QAbstractButton::toggled, this, [this](bool block) {
        ICore::settings()->setValue(blockShortcutsKey, block);
        m_screen->setBlockShortcuts(block);
        updateBlockShortcutsToolTip();
    });
    connect(m_deviceBox, &QComboBox::currentIndexChanged, this, [this] {
        updateButtonStates();
        updateScreenStream();
    });

    m_screen = new SimulatorScreen;
    m_screen->setShowDeviceFrame(m_deviceFrameButton->isChecked());
    m_screen->setBlockShortcuts(m_blockShortcutsButton->isChecked());
    updateBlockShortcutsToolTip();

    using namespace StyleHelper::SpacingTokens;

    auto headerLayout = new QHBoxLayout;
    headerLayout->setContentsMargins(PaddingHM, PaddingVM, PaddingHM, PaddingVM);
    headerLayout->setSpacing(GapHM);
    headerLayout->addWidget(m_deviceBox, 1);
    headerLayout->addWidget(m_runButton);
    headerLayout->addWidget(m_simulatorAppButton);
    headerLayout->addWidget(m_popOutButton);

    auto statusLayout = new QHBoxLayout;
    statusLayout->setContentsMargins(PaddingHL, PaddingVL, PaddingHL, 0);
    statusLayout->setSpacing(GapHM);
    statusLayout->addWidget(m_statusDot);
    statusLayout->addWidget(m_stateLabel, 0, Qt::AlignBaseline);
    statusLayout->addWidget(m_detailLabel, 1, Qt::AlignBaseline);
    statusLayout->addWidget(m_identifierLabel, 0, Qt::AlignBaseline);

    auto panel = new ButtonPanel;
    auto panelLayout = new QHBoxLayout(panel);
    panelLayout->setContentsMargins(PaddingHS, PaddingVXs, PaddingHS, PaddingVXs);
    panelLayout->setSpacing(GapHXs);
    const QList<QList<QWidget *>> groups{
        {m_rotateLeftButton, m_rotateRightButton},
        {m_foldButton, m_halfFoldButton, m_unfoldButton, m_deviceFrameButton,
         m_blockShortcutsButton},
        {m_homeButton}};
    for (const QList<QWidget *> &group : groups) {
        if (panelLayout->count() > 0) {
            auto separator = new Separator(Qt::Vertical);
            separator->setContentsMargins(0, PaddingVXs, 0, PaddingVXs);
            panelLayout->addSpacing(GapHXs);
            panelLayout->addWidget(separator);
            panelLayout->addSpacing(GapHXs);
        }
        for (QWidget *button : group)
            panelLayout->addWidget(button);
    }

    auto panelRow = new QHBoxLayout;
    panelRow->setContentsMargins(PaddingHM, 0, PaddingHM, PaddingVL);
    panelRow->addStretch();
    panelRow->addWidget(panel);
    panelRow->addStretch();

    auto screenLayout = new QVBoxLayout;
    screenLayout->setContentsMargins(PaddingHXl, PaddingVXl, PaddingHXl, PaddingVXl);
    screenLayout->addWidget(m_screen);

    auto mainLayout = new QVBoxLayout;
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);
    mainLayout->addLayout(headerLayout);
    mainLayout->addWidget(new Separator(Qt::Horizontal));
    mainLayout->addLayout(statusLayout);
    mainLayout->addLayout(screenLayout, 1);
    mainLayout->addLayout(panelRow);
    setLayout(mainLayout);

    m_captureProcess = new Process(this);
    connect(m_captureProcess, &Process::done, this, &SimulatorView::handleScreenshot);

    m_streamTimer = new QTimer(this);
    m_streamTimer->setInterval(screenshotIntervalMs);
    connect(m_streamTimer, &QTimer::timeout, this, &SimulatorView::grabScreenshot);

    updateScreenButtons();
    updateDevices();
}

void SimulatorView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateSimulatorAppButton();
    if (!m_stateWatcher) {
        m_stateWatcher = new SimulatorStateWatcher;
        m_stateWatcher->setParent(this);
        connect(m_stateWatcher, &SimulatorStateWatcher::stateChanged, this, [this] {
            if (isVisible())
                updateDevices();
        });
    }
    updateDevices();
    updateScreenStream();
}

void SimulatorView::updateSimulatorAppButton()
{
    const QString appName = simulatorAppName();
    m_simulatorAppButton->setText(appName);
    m_simulatorAppButton->setToolTip(
        Tr::tr("Open %1, which shows the booted simulators.").arg(appName));
}

void SimulatorView::hideEvent(QHideEvent *event)
{
    stopScreenStream();
    QWidget::hideEvent(event);
}

/*!
    Returns the button that moves the view into a separate window and back.
*/
QAbstractButton *SimulatorView::popOutButton() const
{
    return m_popOutButton;
}

QString SimulatorView::currentDeviceId() const
{
    return m_deviceBox->currentData().toString();
}

QString SimulatorView::simulatorState(const QString &udid) const
{
    return findOrDefault(m_devices, [udid](const SimulatorInfo &sim) {
               return sim.identifier == udid;
           }).state;
}

SimulatorInfo SimulatorView::currentSimulator() const
{
    const QString id = currentDeviceId();
    if (id.isEmpty())
        return {};
    return findOrDefault(m_devices,
                         [id](const SimulatorInfo &sim) { return sim.identifier == id; });
}

// Only one update runs at a time, so that an earlier list cannot replace a later one.
void SimulatorView::updateDevices()
{
    if (m_updatingDevices) {
        m_devicesOutdated = true;
        return;
    }
    m_updatingDevices = true;
    m_devicesOutdated = false;
    QPointer<SimulatorView> guard(this);
    SimulatorControl::updateAvailableSimulators([guard] {
        if (!guard)
            return;
        guard->m_updatingDevices = false;
        if (guard->m_devicesOutdated) {
            guard->updateDevices();
            return;
        }
        guard->m_devices = SimulatorControl::availableSimulators();
        if (guard->m_error && !guard->m_error->state)
            guard->m_error->state = guard->simulatorState(guard->m_error->udid);
        guard->populateDeviceBox();
        guard->updateButtonStates();
        guard->updateScreenStream();
    });
}

/*!
    Selects the simulator \a udid, once the list of simulators is updated and
    if it has the simulator.
*/
void SimulatorView::selectDevice(const QString &udid)
{
    m_pendingDeviceId = udid;
    if (const int index = m_deviceBox->findData(udid); index >= 0) {
        m_pendingDeviceId.clear();
        m_deviceBox->setCurrentIndex(index);
    }
    updateDevices();
}

void SimulatorView::populateDeviceBox()
{
    const QString previousId = m_pendingDeviceId.isEmpty() ? currentDeviceId()
                                                           : m_pendingDeviceId;
    QSignalBlocker blocker(m_deviceBox);
    // The list may be open, so it is only rebuilt if other simulators are listed.
    bool sameDevices = m_deviceBox->count() == m_devices.size();
    for (int i = 0; sameDevices && i < m_devices.size(); ++i)
        sameDevices = m_deviceBox->itemData(i).toString() == m_devices.at(i).identifier;
    if (!sameDevices)
        m_deviceBox->clear();
    for (int i = 0; i < m_devices.size(); ++i) {
        const SimulatorInfo &sim = m_devices.at(i);
        const QIcon icon = statusIcon(stateColor(sim), devicePixelRatioF());
        if (sameDevices) {
            m_deviceBox->setItemIcon(i, icon);
            m_deviceBox->setItemText(i, deviceItemText(sim));
        } else {
            m_deviceBox->addItem(icon, deviceItemText(sim), sim.identifier);
        }
    }

    int index = m_deviceBox->findData(previousId);
    m_pendingDeviceId.clear();
    if (index < 0) {
        index = 0;
        for (int i = 0; i < m_devices.size(); ++i) {
            if (m_devices.at(i).isBooted()) {
                index = i;
                break;
            }
        }
    }
    m_deviceBox->setCurrentIndex(index);
}

void SimulatorView::updateButtonStates()
{
    const SimulatorInfo sim = currentSimulator();
    const bool hasDevice = !sim.identifier.isEmpty();
    const bool canShutDown = hasDevice && sim.isBooted();
    m_runButton->setText(canShutDown ? Tr::tr("Shut Down") : Tr::tr("Boot"));
    m_runButton->setThemedPixmap(canShutDown ? Icons::POWER_TOOLBAR : Icons::RUN_SMALL_TOOLBAR);
    m_runButton->setEnabled(canShutDown || (hasDevice && sim.isShutdown()));
    m_runButton->updateGeometry();
    // An error stays until the simulator changes the state it had after the error.
    if (m_error
        && (m_error->udid != sim.identifier || (m_error->state && *m_error->state != sim.state))) {
        m_error.reset();
    }
    if (m_error)
        showStatus(Theme::Token_Notification_Danger_Default, Tr::tr("Error"), m_error->message);
    else if (!hasDevice)
        showStatus(stateColor(sim), Tr::tr("No simulator devices found"));
    else if (sim.isBooted())
        showStatus(stateColor(sim), Tr::tr("Running"));
    else if (sim.isShutdown())
        showStatus(stateColor(sim), Tr::tr("Not running"));
    else
        showStatus(stateColor(sim), sim.state);
    m_identifierLabel->setText(sim.identifier);
    m_identifierLabel->setVisible(hasDevice);
}

void SimulatorView::showStatus(Theme::Color dotColor, const QString &state,
                               const QString &detail)
{
    m_statusDot->setColor(dotColor);
    m_stateLabel->setText(state);
    m_detailLabel->setText(detail);
}

void SimulatorView::updateBlockShortcutsToolTip()
{
    m_blockShortcutsButton->setToolTip(
        m_blockShortcutsButton->isChecked()
            ? Tr::tr("%1 shortcuts are blocked when the focus is in the simulator.")
                  .arg(QGuiApplication::applicationDisplayName())
            : Tr::tr("%1 shortcuts take precedence.").arg(QGuiApplication::applicationDisplayName()));
}

void SimulatorView::showError(const QString &udid, const QString &message)
{
    m_error = {udid, message, {}};
    updateButtonStates();
}

void SimulatorView::toggleRunning()
{
    if (currentSimulator().isBooted())
        shutdownDevice();
    else
        boot();
}

void SimulatorView::updateScreenStream()
{
    const SimulatorInfo sim = currentSimulator();
    if (!sim.isBooted() || !isVisible()) {
        stopScreenStream();
        return;
    }
    if (m_screen->attachedDevice() == sim.identifier)
        return;

    m_streamTimer->stop();
    if (const Result<> attached = m_screen->attach(sim.identifier); !attached) {
        qCDebug(iosLog) << "Cannot stream the simulator screen, taking screenshots instead:"
                        << attached.error();
        m_streamTimer->start();
        grabScreenshot();
    }
    updateScreenButtons();
}

// The buttons that act on the device only work while its screen is shown.
void SimulatorView::updateScreenButtons()
{
    const bool attached = !m_screen->attachedDevice().isEmpty();
    m_rotateLeftButton->setEnabled(attached);
    m_homeButton->setEnabled(attached);
    m_rotateRightButton->setEnabled(attached);
    const bool foldable = m_screen->isFoldable();
    m_foldButton->setVisible(foldable);
    m_halfFoldButton->setVisible(foldable);
    m_unfoldButton->setVisible(foldable);
}

void SimulatorView::stopScreenStream()
{
    m_streamTimer->stop();
    m_screen->detach();
    m_screen->setImage({});
    updateScreenButtons();
}

void SimulatorView::boot()
{
    const QString udid = currentDeviceId();
    if (udid.isEmpty())
        return;
    m_error.reset();
    updateButtonStates();

    const auto onSetup = [udid](Async<SimulatorControl::Response> &task) {
        task.setConcurrentCallData(bootSimulator, udid);
    };
    const auto onDone = [guard = QPointer<SimulatorView>(this), udid](
                            const Async<SimulatorControl::Response> &task) {
        if (!guard || !task.isResultAvailable())
            return;
        if (const SimulatorControl::Response &response = task.result(); !response)
            guard->showError(udid, response.error());
        guard->updateDevices();
    };
    GlobalTaskTree::start({AsyncTask<SimulatorControl::Response>(onSetup, onDone)});
}

void SimulatorView::shutdownDevice()
{
    const QString udid = currentDeviceId();
    if (udid.isEmpty())
        return;
    m_error.reset();
    updateButtonStates();
    stopScreenStream();

    const auto onSetup = [udid](Async<Result<>> &task) {
        task.setConcurrentCallData(shutdownSimulator, udid);
    };
    const auto onDone = [guard = QPointer<SimulatorView>(this), udid](
                            const Async<Result<>> &task) {
        if (!guard || !task.isResultAvailable())
            return;
        if (const Result<> result = task.result(); !result)
            guard->showError(udid, result.error());
        guard->updateDevices();
    };
    GlobalTaskTree::start({AsyncTask<Result<>>(onSetup, onDone)});
}

void SimulatorView::grabScreenshot()
{
    if (m_captureProcess->state() != ProcessState::NotRunning)
        return;
    const SimulatorInfo sim = currentSimulator();
    if (!sim.isBooted()) {
        m_streamTimer->stop();
        return;
    }
    if (!m_shotFile) {
        auto created = TemporaryFilePath::create(
            TemporaryDirectory::masterDirectoryFilePath() / "iossimulator-XXXXXXXX.png");
        if (!created)
            return;
        m_shotFile = std::move(*created);
    }
    m_captureProcess->setCommand({xcrunPath(),
                                  {"simctl", "io", sim.identifier,
                                   "screenshot", "--type=png", m_shotFile->filePath().nativePath()}});
    m_captureProcess->start();
}

void SimulatorView::handleScreenshot()
{
    if (!m_streamTimer->isActive())
        return;
    QImage image;
    if (m_captureProcess->result() == ProcessResult::FinishedWithSuccess && m_shotFile)
        image.load(m_shotFile->filePath().path());
    if (image.isNull()) {
        updateDevices();
        return;
    }
    m_screen->setImage(image);
}

const char simulatorViewId[] = "Ios.SimulatorView";
const char simulatorWindowContext[] = "Ios.SimulatorWindow";

// The views that show the simulator of an application run, unlike those among
// the views of the debugger.
static QList<QPointer<SimulatorView>> &runViews()
{
    static QList<QPointer<SimulatorView>> views;
    return views;
}

static DetachableWidget *createDetachableSimulatorView()
{
    auto view = new SimulatorView;
    view->setWindowTitle(Tr::tr("iOS Simulator"));
    auto widget = new DetachableWidget(view, view->popOutButton(),
                                       Tr::tr("The simulator is shown in a separate window."));
    QObject::connect(view->popOutButton(), &QAbstractButton::toggled, view, [view](bool detached) {
        if (detached)
            ICore::registerWindow(view->window(), Context(simulatorWindowContext));
    });
    return widget;
}

class SimulatorViewFactory final : public INavigationWidgetFactory
{
public:
    SimulatorViewFactory()
    {
        setDisplayName(Tr::tr("iOS Simulator"));
        setPriority(800);
        setId(simulatorViewId);
    }

private:
    NavigationView createWidget() final
    {
        DetachableWidget *widget = createDetachableSimulatorView();
        runViews().append(static_cast<SimulatorView *>(widget->content()));
        return {widget, {}};
    }
};

void setupIosSimulatorView()
{
    static SimulatorViewFactory theSimulatorViewFactory;
}

// A view in a window of its own, for modes without a side bar for it. Closing
// the window deletes the view.
static SimulatorView *showSeparateSimulatorView()
{
    auto view = new SimulatorView;
    runViews().append(view);
    view->setWindowTitle(Tr::tr("iOS Simulator"));
    view->setAttribute(Qt::WA_DeleteOnClose);
    view->setAttribute(Qt::WA_QuitOnClose, false);
    view->setAttribute(Qt::WA_ShowWithoutActivating);
    view->popOutButton()->hide();
    const QSize mainWindowSize = ICore::mainWindow()->size();
    view->resize(mainWindowSize.width() / 3, mainWindowSize.height() * 2 / 3);
    ICore::registerWindow(view, Context(simulatorWindowContext));
    QObject::connect(shutdownGuard(), &QObject::destroyed, view, [view] { delete view; });
    view->show();
    return view;
}

/*!
    Shows the simulator \a udid in the simulator view, as when an application
    is run on it. A view that is already in a window of its own is reused.
    Otherwise the view is shown in the navigation side bar, or in a window of
    its own if the current mode has no side bar for it.
*/
void showIosSimulator(const QString &udid)
{
    runViews().removeAll(nullptr);
    SimulatorView *view = Utils::findOrDefault(runViews(), [](const QPointer<SimulatorView> &v) {
        return v->window() != ICore::mainWindow() && v->window()->isVisible();
    });
    if (view) {
        view->window()->raise();
    } else if (auto widget = qobject_cast<DetachableWidget *>(
                   NavigationWidget::showSubWidget(simulatorViewId, Side::Right))) {
        view = qobject_cast<SimulatorView *>(widget->content());
    }
    if (!view)
        view = showSeparateSimulatorView();
    view->selectDevice(udid);
}

/*!
    Creates a simulator view that shows the simulator \a udid, for the views
    of the debugger while an application is debugged on it.
*/
QWidget *createIosSimulatorDeviceView(const QString &udid)
{
    DetachableWidget *widget = createDetachableSimulatorView();
    static_cast<SimulatorView *>(widget->content())->selectDevice(udid);
    return widget;
}

} // Ios::Internal
