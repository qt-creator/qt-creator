// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qtdesignstyle_global.h"

#include <QCommonStyle>

#include <functional>
#include <optional>

class QTDESIGNSTYLE_EXPORT QtDesignStyle : public QCommonStyle
{
    Q_OBJECT

public:
    QtDesignStyle();
    ~QtDesignStyle() override;

    static void setColorScheme(Qt::ColorScheme scheme);
    static Qt::ColorScheme colorScheme();

    static bool loadTokens(const QString &fileName, QString *errorMessage = nullptr);
    static QByteArray tokensToJson();

    void setTransientScrollBars(bool transient);
    void setFallbackStyle(QStyle *style,
                          const std::function<bool(const QWidget *)> &usesFallback);
    QStyle *fallbackStyle() const;

    QPalette standardPalette() const override;
    void polish(QPalette &palette) override;

    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget = nullptr) const override;
    void drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                     const QWidget *widget = nullptr) const override;
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex *option,
                            QPainter *painter, const QWidget *widget = nullptr) const override;

    QSize sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size,
                           const QWidget *widget) const override;
    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget) const override;
    QRect subControlRect(ComplexControl control, const QStyleOptionComplex *option,
                         SubControl subControl, const QWidget *widget) const override;
    SubControl hitTestComplexControl(ComplexControl control, const QStyleOptionComplex *option,
                                     const QPoint &position,
                                     const QWidget *widget = nullptr) const override;

    int pixelMetric(PixelMetric metric, const QStyleOption *option = nullptr,
                    const QWidget *widget = nullptr) const override;
    int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr,
                  QStyleHintReturn *returnData = nullptr) const override;
    QIcon standardIcon(StandardPixmap standardIcon, const QStyleOption *option = nullptr,
                       const QWidget *widget = nullptr) const override;

    void polish(QWidget *widget) override;
    void unpolish(QWidget *widget) override;
    using QCommonStyle::polish;
    using QCommonStyle::unpolish;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    bool usesFallback(const QWidget *widget) const;

    std::optional<bool> m_transientScrollBars;
    QStyle *m_fallbackStyle = nullptr;
    std::function<bool(const QWidget *)> m_usesFallback;
};
