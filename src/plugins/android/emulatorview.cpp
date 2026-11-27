// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "emulatorview.h"

#include "androidtr.h"
#include "emulatorconnection.h"
#include "emulatorscreen.h"

#include <coreplugin/icore.h>
#include <coreplugin/inavigationwidgetfactory.h>
#include <coreplugin/navigationwidget.h>

#include <projectexplorer/devicesupport/devicemanager.h>

#include <utils/algorithm.h>
#include <utils/detachablewidget.h>
#include <utils/icon.h>
#include <utils/qtcsettings.h>
#include <utils/qtdesignwidgets.h>
#include <utils/stylehelper.h>
#include <utils/theme/theme.h>
#include <utils/utilsicons.h>

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QVariantAnimation>
#include <QVBoxLayout>

using namespace Core;
using namespace Utils;

namespace Android::Internal {

const int pollIntervalMs = 2000;
const char emulatorViewId[] = "Android.EmulatorView";
const char showDeviceFrameKey[] = "AndroidEmulatorView/ShowDeviceFrame";
const qreal holdRingWidth = 2.0;

static QIcon emulatorIcon(const QString &name)
{
    return Icon({{FilePath::fromString(":/android/images/emulator_" + name + ".png"),
                  Theme::IconsBaseColor}})
        .icon();
}

static void setTextColor(QLabel *label, Theme::Color color)
{
    QPalette palette = label->palette();
    palette.setColor(QPalette::WindowText, creatorColor(color));
    label->setPalette(palette);
}

static void paintStatusDot(QPainter &painter, const QRectF &rect, Theme::Color color)
{
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(creatorColor(color));
    const int diameter = StyleHelper::SpacingTokens::PrimitiveM;
    QRectF dot(0, 0, diameter, diameter);
    dot.moveCenter(rect.center());
    painter.drawEllipse(dot);
}

// The status dot as the icon of an AVD in the list.
static QIcon statusIcon(Theme::Color color, qreal devicePixelRatio)
{
    const int side = StyleHelper::SpacingTokens::PrimitiveXl;
    QPixmap pixmap(QSize(side, side) * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    paintStatusDot(painter, QRectF(0, 0, side, side), color);
    return pixmap;
}

// The dot in front of the state of the emulator.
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

static QtcIconButton *iconButton(QtcIconButton *button, const QString &text, const QIcon &icon)
{
    button->setText(text);
    button->setToolTip(text);
    button->setIcon(icon);
    button->setFocusPolicy(Qt::TabFocus);
    return button;
}

/*
    A button for a key of the device, which is held as long as the button.
    While it is down, a ring fills up until the key counts as long pressed.
*/
class EmulatorKeyButton final : public QtcIconButton
{
public:
    EmulatorKeyButton(const QString &text, const QIcon &icon)
    {
        iconButton(this, text, icon);
        m_hold = new QVariantAnimation(this);
        m_hold->setStartValue(0.0);
        m_hold->setEndValue(1.0);
        m_hold->setDuration(emulatorLongPressMs);
        connect(m_hold, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
        connect(this, &QAbstractButton::pressed, m_hold, [this] { m_hold->start(); });
        connect(this, &QAbstractButton::released, this, [this] {
            m_hold->stop();
            update();
        });
    }

private:
    void paintEvent(QPaintEvent *event) final
    {
        QtcIconButton::paintEvent(event);
        if (!isDown())
            return;
        const qreal progress = m_hold->currentValue().toReal();
        if (progress <= 0)
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPen pen(creatorColor(Theme::Token_Accent_Default), holdRingWidth);
        pen.setCapStyle(Qt::RoundCap);
        painter.setPen(pen);
        const qreal side = qMin(width(), height()) - holdRingWidth;
        QRectF ring(0, 0, side, side);
        ring.moveCenter(QRectF(rect()).center());
        painter.drawArc(ring, 90 * 16, -qRound(progress * 360 * 16));
    }

    QVariantAnimation *m_hold;
};

EmulatorView::EmulatorView(QWidget *parent)
    : QWidget(parent)
{
    m_avdBox = new QtcComboBox(QtcComboBox::SmallPrimary);
    m_runButton = new QtcButton(Tr::tr("Start"), QtcButton::SmallSecondary);
    m_popOutButton = iconButton(new QtcIconButton, Tr::tr("Open in Separate Window"),
                                Icons::POP_OUT_TOOLBAR.icon());
    m_backButton = new EmulatorKeyButton(Tr::tr("Back"), Icons::PREV_NEUTRAL.icon());
    m_homeButton = new EmulatorKeyButton(Tr::tr("Home"), Icons::HOME_TOOLBAR.icon());
    m_overviewButton = new EmulatorKeyButton(Tr::tr("Overview"), emulatorIcon("overview"));
    m_powerButton = new EmulatorKeyButton(Tr::tr("Power"), Icons::POWER_TOOLBAR.icon());
    m_volumeUpButton = new EmulatorKeyButton(Tr::tr("Volume Up"), emulatorIcon("volumeup"));
    m_volumeDownButton = new EmulatorKeyButton(Tr::tr("Volume Down"),
                                               emulatorIcon("volumedown"));
    m_powerVolumeUpButton = new EmulatorKeyButton(Tr::tr("Power + Volume Up"),
                                                  emulatorIcon("powervolumeup"));
    m_powerVolumeDownButton = new EmulatorKeyButton(Tr::tr("Power + Volume Down"),
                                                    emulatorIcon("powervolumedown"));
    m_rotateLeftButton = iconButton(new QtcIconButton, Tr::tr("Rotate Left"),
                                    Icons::ROTATE_LEFT_TOOLBAR.icon());
    m_rotateRightButton = iconButton(new QtcIconButton, Tr::tr("Rotate Right"),
                                     Icons::ROTATE_RIGHT_TOOLBAR.icon());
    m_foldButton = iconButton(new QtcIconButton, Tr::tr("Fold"), Icons::FOLDABLE_TOOLBAR.icon());
    m_foldButton->setVisible(false);
    m_deviceFrameButton = iconButton(new QtcIconButton, Tr::tr("Device Frame"),
                                     Icons::DEVICE_FRAME_TOOLBAR.icon());
    m_deviceFrameButton->setCheckable(true);
    m_deviceFrameButton->setChecked(ICore::settings()->value(showDeviceFrameKey, true).toBool());
    m_statusDot = new StatusDot;
    m_stateLabel = new QLabel;
    m_stateLabel->setFont(StyleHelper::uiFont(StyleHelper::UiElementH6));
    setTextColor(m_stateLabel, Theme::Token_Text_Default);
    m_detailLabel = new QLabel;
    m_detailLabel->setWordWrap(true);
    m_detailLabel->setFont(StyleHelper::uiFont(StyleHelper::UiElementBody2));
    setTextColor(m_detailLabel, Theme::Token_Text_Muted);
    m_serialLabel = new QLabel;
    m_serialLabel->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_serialLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setTextColor(m_serialLabel, Theme::Token_Text_Muted);
    m_postureLabel = new QLabel;
    m_postureLabel->setFont(StyleHelper::uiFont(StyleHelper::UiElementBody2));
    setTextColor(m_postureLabel, Theme::Token_Text_Muted);
    m_screen = new EmulatorScreen;
    m_screen->setObjectName("EmulatorScreen");
    m_screen->setShowDeviceFrame(m_deviceFrameButton->isChecked());

    connect(m_runButton, &QAbstractButton::clicked, this, &EmulatorView::toggleRunning);
    connectKeys(m_backButton, {"GoBack"});
    connectKeys(m_homeButton, {"GoHome"});
    connectKeys(m_overviewButton, {"AppSwitch"});
    connectKeys(m_powerButton, {"Power"});
    connectKeys(m_volumeUpButton, {"AudioVolumeUp"});
    connectKeys(m_volumeDownButton, {"AudioVolumeDown"});
    connectKeys(m_powerVolumeUpButton, {"Power", "AudioVolumeUp"});
    connectKeys(m_powerVolumeDownButton, {"Power", "AudioVolumeDown"});
    connect(m_rotateLeftButton, &QAbstractButton::clicked, this, [this] {
        if (const std::shared_ptr<EmulatorConnection> connection = m_screen->connection())
            connection->rotateLeft();
    });
    connect(m_rotateRightButton, &QAbstractButton::clicked, this, [this] {
        if (const std::shared_ptr<EmulatorConnection> connection = m_screen->connection())
            connection->rotateRight();
    });
    connect(m_foldButton, &QAbstractButton::clicked, this, &EmulatorView::toggleFold);
    connect(m_deviceFrameButton, &QAbstractButton::toggled, this, [this](bool show) {
        ICore::settings()->setValue(showDeviceFrameKey, show);
        m_screen->setShowDeviceFrame(show);
    });
    connect(m_avdBox, &QComboBox::currentIndexChanged, this, [this] {
        updateButtonStates();
        updateScreen();
    });

    using namespace StyleHelper::SpacingTokens;

    auto headerLayout = new QHBoxLayout;
    headerLayout->setContentsMargins(PaddingHM, PaddingVM, PaddingHM, PaddingVM);
    headerLayout->setSpacing(GapHM);
    headerLayout->addWidget(m_avdBox, 1);
    headerLayout->addWidget(m_runButton);
    headerLayout->addWidget(m_popOutButton);

    auto statusLayout = new QHBoxLayout;
    statusLayout->setContentsMargins(PaddingHL, PaddingVL, PaddingHL, 0);
    statusLayout->setSpacing(GapHM);
    statusLayout->addWidget(m_statusDot);
    // The serial number sits in the middle, between two halves that stretch alike.
    statusLayout->addWidget(m_stateLabel, 0, Qt::AlignBaseline);
    statusLayout->addWidget(m_detailLabel, 1, Qt::AlignBaseline);
    statusLayout->addWidget(m_serialLabel, 0, Qt::AlignBaseline);
    statusLayout->addStretch(1);
    statusLayout->addWidget(m_postureLabel, 0, Qt::AlignBaseline);

    auto panel = new ButtonPanel;
    auto panelLayout = new QHBoxLayout(panel);
    panelLayout->setContentsMargins(PaddingHS, PaddingVXs, PaddingHS, PaddingVXs);
    panelLayout->setSpacing(GapHXs);
    const QList<QList<QWidget *>> groups{
        {m_rotateLeftButton, m_rotateRightButton},
        {m_foldButton, m_deviceFrameButton},
        {m_backButton, m_homeButton, m_overviewButton},
        {m_powerButton, m_volumeDownButton, m_volumeUpButton, m_powerVolumeDownButton,
         m_powerVolumeUpButton}};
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

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(pollIntervalMs);
    connect(m_pollTimer, &QTimer::timeout, this, &EmulatorView::updateEmulators);

    connect(ProjectExplorer::DeviceManager::instance(), &ProjectExplorer::DeviceManager::updated,
            this, &EmulatorView::updateEmulators);

    updateEmulators();
}

void EmulatorView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    m_pollTimer->start();
    updateEmulators();
}

void EmulatorView::hideEvent(QHideEvent *event)
{
    m_pollTimer->stop();
    m_screen->detach();
    QWidget::hideEvent(event);
}

/*!
    Returns the button that moves the view into a separate window and back.
*/
QAbstractButton *EmulatorView::popOutButton() const
{
    return m_popOutButton;
}

void EmulatorView::selectAvd(const QString &avdName)
{
    m_pendingAvd = avdName;
    if (const int index = m_avdBox->findData(avdName); index >= 0) {
        m_pendingAvd.clear();
        m_avdBox->setCurrentIndex(index);
    }
    updateEmulators();
}

QString EmulatorView::currentAvd() const
{
    return m_avdBox->currentData().toString();
}

bool EmulatorView::isRunning(const QString &avdName) const
{
    return m_runningAvds.contains(avdName);
}

void EmulatorView::updateEmulators()
{
    const QList<RunningEmulator> emulators = runningEmulators();
    QSet<QString> running;
    for (const RunningEmulator &emulator : emulators)
        running.insert(emulator.avdName);
    const QStringList avds = emulatorAvdNames(emulators);

    // Rebuilding the items would reset an open drop-down list.
    if (avds == m_avds && running == m_runningAvds) {
        for (int i = 0; i < m_avdBox->count(); ++i) {
            const QString avd = m_avdBox->itemData(i).toString();
            m_avdBox->setItemIcon(i, statusIcon(stateColor(avd), devicePixelRatioF()));
        }
        updateButtonStates();
        updateScreen();
        return;
    }
    m_avds = avds;
    m_runningAvds = running;

    const QString previous = m_pendingAvd.isEmpty() ? currentAvd() : m_pendingAvd;
    {
        QSignalBlocker blocker(m_avdBox);
        m_avdBox->clear();
        for (const QString &avd : std::as_const(avds))
            m_avdBox->addItem(statusIcon(stateColor(avd), devicePixelRatioF()), avd, avd);
        int index = m_avdBox->findData(previous);
        if (index >= 0)
            m_pendingAvd.clear();
        if (index < 0)
            index = qMax(0, Utils::indexOf(avds, [this](const QString &avd) {
                return isRunning(avd);
            }));
        m_avdBox->setCurrentIndex(index);
    }
    updateButtonStates();
    updateScreen();
}

Theme::Color EmulatorView::stateColor(const QString &avdName) const
{
    if (m_startingAvds.contains(avdName))
        return Theme::Token_Notification_Alert_Default;
    if (isRunning(avdName))
        return Theme::Token_Notification_Success_Default;
    return Theme::Token_Text_Subtle;
}

void EmulatorView::updateButtonStates()
{
    const QString avd = currentAvd();
    const bool running = isRunning(avd);
    const bool starting = m_startingAvds.contains(avd);
    const bool attached = m_screen->connection() != nullptr;
    m_runButton->setText(running ? Tr::tr("Shut Down") : Tr::tr("Start"));
    m_runButton->setThemedPixmap(running ? Icons::POWER_TOOLBAR : Icons::RUN_SMALL_TOOLBAR);
    m_runButton->setEnabled(running || (!avd.isEmpty() && !starting));
    m_runButton->updateGeometry();
    for (QtcIconButton *button : {m_backButton, m_homeButton, m_overviewButton, m_powerButton,
                                m_volumeUpButton, m_volumeDownButton, m_powerVolumeUpButton,
                                m_powerVolumeDownButton,
                                m_rotateLeftButton, m_rotateRightButton}) {
        button->setEnabled(attached);
    }
    m_foldButton->setEnabled(attached && !m_changingPosture);
    updateFoldButton();

    if (avd.isEmpty()) {
        showStatus(Theme::Token_Text_Subtle, Tr::tr("No Android Virtual Devices found"));
    } else if (attached) {
        showStatus(Theme::Token_Notification_Success_Default, Tr::tr("Running"));
    } else if (starting || running) {
        showStatus(Theme::Token_Notification_Alert_Default, Tr::tr("Starting"));
    } else {
        showStatus(Theme::Token_Text_Subtle, Tr::tr("Not running"));
    }
    m_serialLabel->setText(attached ? m_screen->connection()->serialNumber() : QString());
}

void EmulatorView::showStatus(int dotColor, const QString &state, const QString &detail)
{
    static_cast<StatusDot *>(m_statusDot)->setColor(Theme::Color(dotColor));
    m_stateLabel->setText(state);
    m_detailLabel->setText(detail);
}

void EmulatorView::showError(const QString &message)
{
    showStatus(Theme::Token_Notification_Danger_Default, Tr::tr("Error"), message);
}

void EmulatorView::toggleRunning()
{
    if (isRunning(currentAvd()))
        shutdownEmulator();
    else
        startEmulator();
}

void EmulatorView::updateScreen()
{
    const QString avd = currentAvd();
    if (!isVisible() || !isRunning(avd)) {
        m_screen->detach();
        return;
    }
    const Result<std::shared_ptr<EmulatorConnection>> connection = EmulatorConnection::open(avd);
    if (!connection) {
        m_screen->detach();
        showError(connection.error());
        return;
    }
    if (m_screen->connection() == *connection || m_connectingAvd == avd)
        return;

    m_connectingAvd = avd;
    (*connection)->refresh([guard = QPointer<EmulatorView>(this), connection = *connection,
                            avd](const Result<> &result) {
        if (!guard)
            return;
        guard->m_connectingAvd.clear();
        if (guard->currentAvd() != avd || !guard->isVisible())
            return;
        if (!result) {
            guard->showError(result.error());
            return;
        }
        if (!connection->isBooted()) {
            guard->updateButtonStates();
            return;
        }
        guard->m_screen->attach(connection);
        disconnect(connection.get(), &EmulatorConnection::streamStopped, guard, nullptr);
        disconnect(connection.get(), &EmulatorConnection::frameChanged, guard, nullptr);
        connect(connection.get(), &EmulatorConnection::frameChanged,
                guard, &EmulatorView::updateFoldButton);
        connect(connection.get(), &EmulatorConnection::streamStopped, guard, [guard] {
            guard->m_screen->detach();
            guard->updateButtonStates();
        });
        guard->updateButtonStates();
    });
}

void EmulatorView::startEmulator()
{
    const QString avd = currentAvd();
    if (avd.isEmpty())
        return;
    if (const Result<> launched = launchEmulator(avd); !launched) {
        showError(launched.error());
        return;
    }
    m_startingAvds.insert(avd);
    updateButtonStates();
    EmulatorConnection::waitForBoot(
        avd, this,
        [this, avd](const Result<std::shared_ptr<EmulatorConnection>> &connection) {
            m_startingAvds.remove(avd);
            if (!connection)
                showError(connection.error());
            updateEmulators();
        });
}

void EmulatorView::shutdownEmulator()
{
    const QString avd = currentAvd();
    const Result<std::shared_ptr<EmulatorConnection>> connection = EmulatorConnection::open(avd);
    if (!connection) {
        showError(connection.error());
        return;
    }
    m_screen->detach();
    (*connection)->shutdown([guard = QPointer<EmulatorView>(this)](const Result<> &result) {
        if (guard && !result)
            guard->showError(result.error());
    });
    updateButtonStates();
}

void EmulatorView::updateFoldButton()
{
    const std::shared_ptr<EmulatorConnection> connection = m_screen->connection();
    m_foldButton->setVisible(connection
                             && connection->postures().contains(connection->foldPosture())
                             && connection->postures().contains(EmulatorPosture::Open));
    const QString foldText = connection && connection->isFolded() ? Tr::tr("Unfold")
                                                                  : Tr::tr("Fold");
    m_foldButton->setText(foldText);
    m_foldButton->setToolTip(foldText);
    m_postureLabel->setVisible(m_foldButton->isVisibleTo(this));
    m_postureLabel->setText(connection && connection->isFolded() ? Tr::tr("Folded")
                                                                 : Tr::tr("Unfolded"));
}

void EmulatorView::toggleFold()
{
    const std::shared_ptr<EmulatorConnection> connection = m_screen->connection();
    if (!connection)
        return;
    m_changingPosture = true;
    m_foldButton->setEnabled(false);
    connection->setPosture(connection->isFolded() ? EmulatorPosture::Open
                                                  : connection->foldPosture(),
                           [guard = QPointer<EmulatorView>(this)](const Result<> &result) {
                               if (!guard)
                                   return;
                               if (!result)
                                   guard->showError(result.error());
                               guard->m_changingPosture = false;
                               guard->m_foldButton->setEnabled(true);
                               guard->updateFoldButton();
                           });
}

// The keys are held as long as their buttons, for the long presses of Android.
void EmulatorView::connectKeys(QAbstractButton *button, const QStringList &keys)
{
    connect(button, &QAbstractButton::pressed, this, [this, keys] {
        if (const std::shared_ptr<EmulatorConnection> connection = m_screen->connection())
            connection->sendKeyChord(keys, KeyAction::Down);
    });
    connect(button, &QAbstractButton::released, this, [this, keys] {
        if (const std::shared_ptr<EmulatorConnection> connection = m_screen->connection())
            connection->sendKeyChord(keys, KeyAction::Up);
    });
}

static DetachableWidget *createDetachableEmulatorView()
{
    auto view = new EmulatorView;
    view->setWindowTitle(Tr::tr("Android Emulator"));
    return new DetachableWidget(view, view->popOutButton(),
                                Tr::tr("The emulator is shown in a separate window."));
}

class EmulatorViewFactory final : public INavigationWidgetFactory
{
public:
    EmulatorViewFactory()
    {
        setDisplayName(Tr::tr("Android Emulator"));
        setPriority(800);
        setId(emulatorViewId);
    }

private:
    NavigationView createWidget() final { return {createDetachableEmulatorView(), {}}; }
};

void setupAndroidEmulatorView()
{
    static EmulatorViewFactory theEmulatorViewFactory;
}

/*!
    Shows the emulator of the AVD \a avdName in the emulator view in the
    navigation side bar, as when an application is run on it.
*/
void showAndroidEmulator(const QString &avdName)
{
    auto widget = qobject_cast<DetachableWidget *>(
        NavigationWidget::showSubWidget(emulatorViewId, Side::Right));
    if (auto view = widget ? qobject_cast<EmulatorView *>(widget->content()) : nullptr)
        view->selectAvd(avdName);
}

/*!
    Creates an emulator view that shows the emulator of the AVD \a avdName,
    for the views of the debugger while an application is debugged on it.
*/
QWidget *createAndroidEmulatorDeviceView(const QString &avdName)
{
    DetachableWidget *widget = createDetachableEmulatorView();
    static_cast<EmulatorView *>(widget->content())->selectAvd(avdName);
    return widget;
}

} // Android::Internal
