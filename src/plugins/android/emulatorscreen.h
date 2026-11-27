// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "emulatorskin.h"

#include <QWidget>

#include <memory>
#include <optional>

QT_BEGIN_NAMESPACE
class QTimer;
QT_END_NAMESPACE

namespace Android::Internal {

class EmulatorConnection;

class EmulatorScreen final : public QWidget
{
public:
    explicit EmulatorScreen(QWidget *parent = nullptr);
    ~EmulatorScreen() override;

    void attach(const std::shared_ptr<EmulatorConnection> &connection);
    void detach();
    std::shared_ptr<EmulatorConnection> connection() const;

    void setShowDeviceFrame(bool show);

private:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

    void restartStream();
    void updateSkin();
    const EmulatorSkin *activeSkin() const;
    QRectF imageRect() const;
    QPointF toDisplay(const QPointF &pos) const;

    std::shared_ptr<EmulatorConnection> m_connection;
    QTimer *m_resizeTimer;
    bool m_touching = false;
    bool m_showDeviceFrame = true;
    std::optional<EmulatorSkin> m_skin;
    QSize m_skinScreenSize;
    EmulatorRotation m_streamRotation = EmulatorRotation::Portrait;
};

} // Android::Internal
