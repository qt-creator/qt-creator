// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "emulatorscreen.h"

#include "androidtr.h"
#include "emulatorconnection.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>

namespace Android::Internal {

const int resizeDelayMs = 200;

static QString keyName(const QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Backspace:
        return "Backspace";
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return "Enter";
    case Qt::Key_Tab:
        return "Tab";
    case Qt::Key_Escape:
        return "Escape";
    case Qt::Key_Delete:
        return "Delete";
    case Qt::Key_Left:
        return "ArrowLeft";
    case Qt::Key_Right:
        return "ArrowRight";
    case Qt::Key_Up:
        return "ArrowUp";
    case Qt::Key_Down:
        return "ArrowDown";
    case Qt::Key_Home:
        return "Home";
    case Qt::Key_End:
        return "End";
    case Qt::Key_PageUp:
        return "PageUp";
    case Qt::Key_PageDown:
        return "PageDown";
    default:
        break;
    }
    const QString text = event->text();
    if (text.size() == 1 && text.at(0).unicode() >= 32 && text.at(0).unicode() < 127)
        return text;
    return {};
}

EmulatorScreen::EmulatorScreen(QWidget *parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::ClickFocus);

    m_resizeTimer = new QTimer(this);
    m_resizeTimer->setSingleShot(true);
    m_resizeTimer->setInterval(resizeDelayMs);
    connect(m_resizeTimer, &QTimer::timeout, this, &EmulatorScreen::restartStream);
}

EmulatorScreen::~EmulatorScreen()
{
    detach();
}

void EmulatorScreen::attach(const std::shared_ptr<EmulatorConnection> &connection)
{
    if (m_connection == connection)
        return;
    detach();
    m_connection = connection;
    if (!m_connection)
        return;
    connect(m_connection.get(), &EmulatorConnection::frameChanged, this, [this] {
        updateSkin();
        // The stream is sized for the screen as it was turned, and the
        // emulator scales the turned screen down into that size.
        if (m_connection->rotation() != m_streamRotation)
            restartStream();
        update();
    });
    updateSkin();
    restartStream();
}

void EmulatorScreen::detach()
{
    if (m_connection) {
        disconnect(m_connection.get(), nullptr, this, nullptr);
        if (m_touching)
            m_connection->touch(TouchPhase::End, {});
        m_connection->stopStreaming(this);
    }
    m_connection.reset();
    m_skin.reset();
    m_skinScreenSize = {};
    m_touching = false;
    update();
}

std::shared_ptr<EmulatorConnection> EmulatorScreen::connection() const
{
    return m_connection;
}

void EmulatorScreen::setShowDeviceFrame(bool show)
{
    m_showDeviceFrame = show;
    restartStream();
    update();
}

void EmulatorScreen::restartStream()
{
    if (!m_connection)
        return;
    const QRectF target = imageRect();
    const QSizeF size = target.isEmpty() ? QSizeF(this->size()) : target.size();
    m_streamRotation = m_connection->rotation();
    m_connection->startStreaming(this, (size * devicePixelRatio()).toSize());
}

// A foldable shows another screen, and another skin, in each of its states.
void EmulatorScreen::updateSkin()
{
    const QSize screenSize = m_connection ? m_connection->screenSize() : QSize();
    if (screenSize == m_skinScreenSize)
        return;
    m_skinScreenSize = screenSize;
    m_skin.reset();
    if (!m_connection)
        return;
    if (!m_connection->skinDirectory().isEmpty() && !screenSize.isEmpty()) {
        if (Utils::Result<EmulatorSkin> skin = EmulatorSkin::load(m_connection->skinDirectory(),
                                                                  screenSize)) {
            m_skin = *skin;
        }
    }
    restartStream();
}

const EmulatorSkin *EmulatorScreen::activeSkin() const
{
    return m_showDeviceFrame && m_skin ? &*m_skin : nullptr;
}

QRectF EmulatorScreen::imageRect() const
{
    if (!m_connection)
        return {};
    if (const EmulatorSkin *skin = activeSkin())
        return skin->screenRect(QRectF(rect()), m_connection->rotation());
    const QSize displaySize = m_connection->displaySize();
    if (displaySize.isEmpty())
        return {};
    QRectF target({}, QSizeF(displaySize).scaled(QSizeF(size()), Qt::KeepAspectRatio));
    target.moveCenter(QRectF(rect()).center());
    return target;
}

QPointF EmulatorScreen::toDisplay(const QPointF &pos) const
{
    const QRectF target = imageRect();
    const QSize displaySize = m_connection->displaySize();
    return {(pos.x() - target.left()) * displaySize.width() / target.width(),
            (pos.y() - target.top()) * displaySize.height() / target.height()};
}

bool EmulatorScreen::event(QEvent *event)
{
    switch (event->type()) {
    case QEvent::ShortcutOverride:
        if (m_connection && !(static_cast<QKeyEvent *>(event)->modifiers() & Qt::ControlModifier)) {
            event->accept();
            return true;
        }
        break;
    case QEvent::KeyPress:
    case QEvent::KeyRelease: {
        auto keyEvent = static_cast<QKeyEvent *>(event);
        const QString key = m_connection ? keyName(keyEvent) : QString();
        if (!key.isEmpty()) {
            // Without a hardware keyboard each press is an adb process, which
            // takes longer than the auto-repeat interval, so repeats would queue.
            if (keyEvent->isAutoRepeat() && !m_connection->hasKeyboard())
                return true;
            m_connection->sendKey(key, event->type() == QEvent::KeyPress ? KeyAction::Down
                                                                         : KeyAction::Up);
            return true;
        }
        break;
    }
    default:
        break;
    }
    return QWidget::event(event);
}

void EmulatorScreen::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const QImage frame = m_connection ? m_connection->frame() : QImage();
    const QRectF target = imageRect();
    if (frame.isNull() || target.isEmpty()) {
        painter.drawText(rect(), Qt::AlignCenter, Tr::tr("No screen content."));
        return;
    }
    if (const EmulatorSkin *skin = activeSkin()) {
        skin->paint(painter, QRectF(rect()), m_connection->rotation(), frame);
        return;
    }
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(target, frame);
}

void EmulatorScreen::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_connection)
        m_resizeTimer->start();
}

void EmulatorScreen::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_connection
        || !imageRect().contains(event->position())) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_touching = true;
    m_connection->touch(TouchPhase::Begin, toDisplay(event->position()));
}

void EmulatorScreen::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_touching || !m_connection) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    m_connection->touch(TouchPhase::Move, toDisplay(event->position()));
}

void EmulatorScreen::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_touching || !m_connection) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_touching = false;
    m_connection->touch(TouchPhase::End, toDisplay(event->position()));
}

} // Android::Internal
