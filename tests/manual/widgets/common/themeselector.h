// Copyright (C) 2020 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include<QComboBox>

#include <functional>

QT_FORWARD_DECLARE_CLASS(QStyle)

namespace ManualTest {

class ThemeSelector : public QComboBox {
public:
    ThemeSelector(QWidget *parent = nullptr);

    static void setTheme(const QString &themeFile);

    using StyleCreator = std::function<QStyle *(const QString &baseStyleName)>;
    // Set before the first ThemeSelector is created. ManhattanStyle by default.
    static void setStyleCreator(const StyleCreator &creator);
};

} // namespace ManualTest
