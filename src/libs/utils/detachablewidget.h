// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "utils_global.h"

#include <QWidget>

QT_BEGIN_NAMESPACE
class QAbstractButton;
QT_END_NAMESPACE

namespace Utils {

class DetachableWidgetPrivate;

class QTCREATOR_UTILS_EXPORT DetachableWidget : public QWidget
{
    Q_OBJECT

public:
    DetachableWidget(QWidget *content,
                     QAbstractButton *detachButton,
                     const QString &placeholderText,
                     QWidget *parent = nullptr);
    ~DetachableWidget() override;

    QWidget *content() const;

    bool isDetached() const;
    void setDetached(bool detached);

private:
    bool eventFilter(QObject *watched, QEvent *event) override;

    DetachableWidgetPrivate *d;
};

} // namespace Utils
