// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "simulatordevice.h"

#include <utils/result.h>

#include <QImage>
#include <QVariantAnimation>
#include <QWidget>

#include <memory>
#include <optional>

namespace Ios::Internal {

class SimulatorScreen final : public QWidget
{
public:
    explicit SimulatorScreen(QWidget *parent = nullptr);
    ~SimulatorScreen() override;

    Utils::Result<> attach(const QString &udid);
    void detach();
    QString attachedDevice() const;

    void setImage(const QImage &image);
    void setShowDeviceFrame(bool show);
    void setBlockShortcuts(bool block);

    void setHomeButtonPressed(bool pressed);
    void rotateLeft();
    void rotateRight();
    bool isFoldable() const;
    void setHingeAngle(qreal degrees);

private:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

    void followRotation();
    qreal turn() const;

    QPointF toCanvas(const QPointF &pos) const;

    std::shared_ptr<SimulatorDevice> m_device;
    ChromeCache m_chromeCache;
    std::optional<qreal> m_shownRotation;
    QVariantAnimation m_turnAnimation;
    QImage m_image;
    bool m_showDeviceFrame = true;
    bool m_blockShortcuts = false;
    bool m_touching = false;
    int m_heldButton = -1;
    bool m_homeButtonPressed = false;
};

} // Ios::Internal
