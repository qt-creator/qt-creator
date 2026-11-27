// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "emulatorconnection.h"

#include <utils/filepath.h>
#include <utils/result.h>

#include <QColor>
#include <QImage>
#include <QList>
#include <QRect>
#include <QTransform>

QT_BEGIN_NAMESPACE
class QPainter;
QT_END_NAMESPACE

namespace Android::Internal {

class EmulatorSkin
{
public:
    static Utils::Result<EmulatorSkin> load(const Utils::FilePath &skinDirectory,
                                            const QSize &screenSize);

    QSize screenSize() const;
    QSize size(EmulatorRotation rotation) const;
    QTransform transform(const QRectF &target, EmulatorRotation rotation) const;
    QRectF screenRect(const QRectF &target, EmulatorRotation rotation) const;
    void paint(QPainter &painter, const QRectF &target, EmulatorRotation rotation,
               const QImage &screen) const;

private:
    class Background
    {
    public:
        QImage image;
        QPoint position;
    };

    QSize m_size;
    QColor m_color;
    QList<Background> m_backgrounds;
    QRect m_screenRect;
    QImage m_mask;
};

#ifdef WITH_TESTS
QObject *createEmulatorSkinTest();
#endif

} // Android::Internal
