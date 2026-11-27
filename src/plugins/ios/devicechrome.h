// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/filepath.h>

#include <QImage>
#include <QList>
#include <QMarginsF>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QSizeF>

#include <optional>

namespace Ios::Internal {

class DeviceChrome
{
public:
    struct Button
    {
        QString name;
        uint32_t usagePage = 0;
        uint32_t usage = 0;
        bool isSwitch = false;
    };

    static std::optional<DeviceChrome> find(const QString &identifier);
    static std::optional<DeviceChrome> load(const Utils::FilePath &resources);

    QSizeF canvasSize(const QSizeF &screen) const;
    QRectF screenRect(const QSizeF &screen) const;
    QImage render(const QSizeF &screen, const QSize &pixelSize, const QSet<int> &pressed) const;

    int buttonAt(const QSizeF &screen, const QPointF &pos) const;
    int buttonIndex(const QString &name) const;
    QList<Button> buttons() const;

private:
    struct Piece
    {
        Utils::FilePath pdf;
        QSizeF size;
    };

    struct Input
    {
        Piece piece;
        std::optional<Piece> pressedPiece;
        QString pressedMode;
        QString anchor;
        QString align;
        QPointF offset;
        bool onTop = false;
        Button button;
    };

    QRectF bodyRect(const QSizeF &screen) const;
    QRectF inputRect(const Input &input, const QSizeF &size, const QRectF &body) const;
    void appendInput(QList<std::pair<Piece, QRectF>> &pieces, const Input &input, bool pressed,
                     const QRectF &body) const;
    QList<std::pair<Piece, QRectF>> pieces(const QSizeF &screen, const QSet<int> &pressed) const;

    Piece m_topLeft, m_top, m_topRight, m_right, m_bottomRight, m_bottom, m_bottomLeft, m_left;
    std::optional<Piece> m_composite;
    QMarginsF m_sizing;
    QMarginsF m_padding;
    QList<Input> m_inputs;
};

} // Ios::Internal
