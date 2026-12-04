// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "simulatorscreen.h"

#include "iosconstants.h"
#include "iostr.h"
#include "simulatordevice.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <cmath>

using namespace Utils;

namespace Ios::Internal {

const int turnMs = 300;

SimulatorScreen::SimulatorScreen(QWidget *parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::ClickFocus);
    m_turnAnimation.setDuration(turnMs);
    m_turnAnimation.setEasingCurve(QEasingCurve::InOutCubic);
    connect(&m_turnAnimation, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
}

SimulatorScreen::~SimulatorScreen() = default;

Result<> SimulatorScreen::attach(const QString &udid)
{
    detach();
    const Result<std::shared_ptr<SimulatorDevice>> device = SimulatorDevice::open(udid);
    if (!device)
        return ResultError(device.error());
    m_device = *device;
    m_image = {};
    connect(m_device.get(), &SimulatorDevice::frameChanged, this, qOverload<>(&QWidget::update));
    m_shownRotation = rotationForOrientation(m_device->orientation());
    connect(m_device.get(), &SimulatorDevice::layoutChanged, this, [this] {
        followRotation();
        update();
    });
    update();
    return ResultOk;
}

void SimulatorScreen::detach()
{
    if (m_device) {
        disconnect(m_device.get(), nullptr, this, nullptr);
        m_device->releaseKeys();
        if (m_heldButton >= 0)
            m_device->releaseButton(m_heldButton);
        if (m_homeButtonPressed)
            m_device->setHomeButtonPressed(false);
    }
    m_device.reset();
    m_chromeCache = {};
    m_shownRotation.reset();
    m_turnAnimation.stop();
    m_heldButton = -1;
    m_homeButtonPressed = false;
    m_touching = false;
    update();
}

QString SimulatorScreen::attachedDevice() const
{
    return m_device ? m_device->udid() : QString();
}

void SimulatorScreen::setImage(const QImage &image)
{
    m_image = image;
    update();
}

void SimulatorScreen::setShowDeviceFrame(bool show)
{
    m_showDeviceFrame = show;
    update();
}

/*!
    Sets whether the keys of Qt Creator shortcuts go to the simulator while the screen has
    the focus. Otherwise, only keys that are not shortcuts go to the simulator.
*/
void SimulatorScreen::setBlockShortcuts(bool block)
{
    m_blockShortcuts = block;
}

void SimulatorScreen::setHomeButtonPressed(bool pressed)
{
    if (!m_device || pressed == m_homeButtonPressed)
        return;
    if (m_device->setHomeButtonPressed(pressed))
        m_homeButtonPressed = pressed;
}

void SimulatorScreen::rotateLeft()
{
    if (m_device)
        m_device->rotateLeft();
}

void SimulatorScreen::rotateRight()
{
    if (m_device)
        m_device->rotateRight();
}

bool SimulatorScreen::isFoldable() const
{
    return m_device && m_device->isFoldable();
}

void SimulatorScreen::setHingeAngle(qreal degrees)
{
    if (!m_device)
        return;
    if (const Result<> set = m_device->setHingeAngle(degrees); !set)
        qCDebug(iosLog) << set.error();
}

// When the device turns, it is drawn in its new orientation at once, turned back by
// what is still left of the turn.
void SimulatorScreen::followRotation()
{
    const qreal rotation = rotationForOrientation(m_device->orientation());
    if (m_shownRotation && !qFuzzyCompare(*m_shownRotation, rotation)) {
        const qreal left = std::remainder(turn() + *m_shownRotation - rotation, 360);
        m_turnAnimation.stop();
        m_turnAnimation.setStartValue(left);
        m_turnAnimation.setEndValue(0.0);
        m_turnAnimation.start();
    }
    m_shownRotation = rotation;
}

qreal SimulatorScreen::turn() const
{
    return m_turnAnimation.state() == QAbstractAnimation::Running
               ? m_turnAnimation.currentValue().toReal()
               : 0;
}

QPointF SimulatorScreen::toCanvas(const QPointF &pos) const
{
    return m_device->canvasTransform(QRectF(rect()), m_showDeviceFrame).inverted().map(pos);
}

bool SimulatorScreen::event(QEvent *event)
{
    switch (event->type()) {
    case QEvent::ShortcutOverride:
        if (m_device && m_blockShortcuts
            && !(static_cast<QKeyEvent *>(event)->modifiers() & Qt::ControlModifier)) {
            event->accept();
            return true;
        }
        break;
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
        if (m_device && m_device->sendKeyEvent(static_cast<QKeyEvent *>(event)))
            return true;
        break;
    default:
        break;
    }
    return QWidget::event(event);
}

void SimulatorScreen::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    if (m_device && m_device->hasFrame()) {
        // While it turns, the device is scaled to fit, from its size in the old
        // orientation to the one in the new orientation.
        if (const qreal degrees = turn(); !qFuzzyIsNull(degrees)) {
            const QRectF bounds(rect());
            const qreal scale = turningScale(
                m_device->deviceRect(bounds, m_showDeviceFrame).size(), bounds.size(), degrees);
            painter.translate(bounds.center());
            painter.rotate(degrees);
            painter.scale(scale, scale);
            painter.translate(-bounds.center());
        }
        m_device->paint(painter, QRectF(rect()), devicePixelRatio(), m_showDeviceFrame,
                        m_chromeCache);
        return;
    }
    if (!m_image.isNull()) {
        QRect target({}, m_image.size().scaled(size(), Qt::KeepAspectRatio));
        target.moveCenter(rect().center());
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, m_image);
        return;
    }
    painter.drawText(rect(), Qt::AlignCenter, Tr::tr("No screen content."));
}

void SimulatorScreen::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_device || !m_device->hasFrame()) {
        QWidget::mousePressEvent(event);
        return;
    }
    const QPointF canvasPos = toCanvas(event->position());
    if (m_device->isOnScreen(canvasPos, m_showDeviceFrame)) {
        m_touching = true;
        if (const Result<> touched = m_device->touch(
                TouchPhase::Begin, m_device->canvasToNative(canvasPos, m_showDeviceFrame));
            !touched) {
            qCDebug(iosLog) << touched.error();
        }
        return;
    }
    const int index = m_showDeviceFrame ? m_device->buttonAt(canvasPos) : -1;
    if (index < 0) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_device->pressButton(index);
    m_heldButton = index;
}

void SimulatorScreen::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_touching || !m_device) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    m_device->touch(TouchPhase::Move,
                    m_device->canvasToNative(toCanvas(event->position()), m_showDeviceFrame));
}

void SimulatorScreen::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_device) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    if (m_heldButton >= 0) {
        m_device->releaseButton(m_heldButton);
        m_heldButton = -1;
        return;
    }
    if (!m_touching) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_touching = false;
    m_device->touch(TouchPhase::End,
                    m_device->canvasToNative(toCanvas(event->position()), m_showDeviceFrame));
}

void SimulatorScreen::focusOutEvent(QFocusEvent *event)
{
    if (m_device)
        m_device->releaseKeys();
    QWidget::focusOutEvent(event);
}

} // Ios::Internal
