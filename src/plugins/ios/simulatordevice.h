// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/result.h>

#include <QImage>
#include <QObject>
#include <QSet>
#include <QTransform>

#include <memory>

QT_BEGIN_NAMESPACE
class QKeyEvent;
class QPainter;
QT_END_NAMESPACE

namespace Ios::Internal {

class SimulatorDevicePrivate;
class SimulatorStateWatcherPrivate;

enum class DeviceOrientation { Portrait = 1, PortraitUpsideDown = 2, LandscapeLeft = 3, LandscapeRight = 4 };
enum class TouchPhase { Begin, Move, End };

// The device orientation for the interface orientation a screen reports.
DeviceOrientation deviceOrientationForInterface(unsigned interfaceOrientation);
// How far the screen is turned clockwise for display when the device is held so.
qreal rotationForOrientation(DeviceOrientation orientation);
// Maps a screen's native pixels to the pixels shown when the device is held so.
QTransform displayTransformFor(const QSize &screenPixels, DeviceOrientation orientation);
// The scale that keeps a device drawn at deviceSize within bounds while it is turned.
qreal turningScale(const QSizeF &deviceSize, const QSizeF &bounds, qreal degrees);

// Hinge angles of the postures a foldable device is put into.
inline constexpr qreal foldedHingeAngle = 0;
inline constexpr qreal halfFoldedHingeAngle = 100;
inline constexpr qreal unfoldedHingeAngle = 180;

// The device frame a view drew last, which it keeps for its next frames.
class ChromeCache
{
public:
    QImage image;
    unsigned screenId = 0;
    QSizeF screen;
    QSet<int> pressedButtons;
};

class SimulatorDevice final : public QObject
{
    Q_OBJECT

public:
    static Utils::Result<std::shared_ptr<SimulatorDevice>> open(const QString &udid);
    ~SimulatorDevice() override;

    QString udid() const;
    bool hasFrame() const;
    unsigned activeScreenId() const;

    QImage screenshot() const;
    QImage renderDevice(qreal pixelsPerPoint) const;

    QTransform canvasTransform(const QRectF &bounds, bool withChrome) const;
    QRectF deviceRect(const QRectF &bounds, bool withChrome) const;
    void paint(QPainter &painter, const QRectF &bounds, qreal devicePixelRatio, bool withChrome,
               ChromeCache &cache) const;
    bool isOnScreen(const QPointF &canvasPos, bool withChrome) const;
    QPointF canvasToNative(const QPointF &canvasPos, bool withChrome) const;
    QPointF displayToNative(const QPointF &displayPixel) const;
    QSize displaySize() const;
    int buttonAt(const QPointF &canvasPos) const;

    Utils::Result<> touch(TouchPhase phase, const QPointF &nativePixel);
    bool sendKeyEvent(QKeyEvent *event);
    void releaseKeys();
    Utils::Result<> typeText(const QString &text);
    Utils::Result<> pressKey(const QString &key);

    QStringList buttonNames() const;
    Utils::Result<> setButtonPressed(const QString &name, bool pressed);
    void pressButton(int index);
    void releaseButton(int index);
    Utils::Result<> setHomeButtonPressed(bool pressed);

    DeviceOrientation orientation() const;
    Utils::Result<> setOrientation(DeviceOrientation orientation);
    void rotateLeft();
    void rotateRight();

    bool isFoldable() const;
    Utils::Result<> setHingeAngle(qreal degrees);

signals:
    void frameChanged();
    void layoutChanged();

private:
    SimulatorDevice();

    friend class SimulatorDevicePrivate;
    SimulatorDevicePrivate *d;
};

class SimulatorStateWatcher final : public QObject
{
    Q_OBJECT

public:
    SimulatorStateWatcher();
    ~SimulatorStateWatcher() override;

signals:
    void stateChanged();

private:
    SimulatorStateWatcherPrivate *d;
};

} // Ios::Internal
