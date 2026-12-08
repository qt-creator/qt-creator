// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "utils_global.h"

#include <QMap>
#include <QMessageBox>

namespace Utils {

class Key;
class QtcSettings;

class QTCREATOR_UTILS_EXPORT CheckableDecider
{
public:
    CheckableDecider() = default;
    CheckableDecider(const Key &settingsSubKey);
    CheckableDecider(bool *doNotAskAgain);
    enum AskAgainScope { OnAcceptButton, OnAnyButton };
    // Work around GCC bug 122029: copying a std::function made from a
    // captureless lambda triggers a false -Wmaybe-uninitialized.
    CheckableDecider(std::function<bool()> should, std::function<void()> doNot,
                     AskAgainScope scope = OnAcceptButton)
        : shouldAskAgain(std::move(should))
        , doNotAskAgain(std::move(doNot))
        , askAgainScope(scope)
    {}

    std::function<bool()> shouldAskAgain;
    std::function<void()> doNotAskAgain;
    AskAgainScope askAgainScope = OnAcceptButton;
};

class QTCREATOR_UTILS_EXPORT CheckableMessageBox
{
public:
    static QMessageBox::StandardButton question(
        const QString &title,
        const QString &question,
        const CheckableDecider &decider,
        QMessageBox::StandardButtons buttons = QMessageBox::Yes | QMessageBox::No,
        QMessageBox::StandardButton defaultButton = QMessageBox::No,
        QMessageBox::StandardButton acceptButton = QMessageBox::Yes,
        QMap<QMessageBox::StandardButton, QString> buttonTextOverrides = {},
        const QString &msg = {});

    static void question_async(
        const QString &title,
        const QString &question,
        const CheckableDecider &decider,
        QObject *guard = nullptr,
        std::function<void(QMessageBox::StandardButton choosenBtn)> callback = nullptr,
        QMessageBox::StandardButtons buttons = QMessageBox::Yes | QMessageBox::No,
        QMessageBox::StandardButton defaultButton = QMessageBox::No,
        QMessageBox::StandardButton acceptButton = QMessageBox::Yes,
        QMap<QMessageBox::StandardButton, QString> buttonTextOverrides = {},
        const QString &msg = {});

    static QMessageBox::StandardButton information(
        const QString &title,
        const QString &text,
        const CheckableDecider &decider,
        QMessageBox::StandardButtons buttons = QMessageBox::Ok,
        QMessageBox::StandardButton defaultButton = QMessageBox::Ok,
        QMap<QMessageBox::StandardButton, QString> buttonTextOverrides = {},
        const QString &msg = {});

    static void information_async(
        const QString &title,
        const QString &text,
        const CheckableDecider &decider,
        QObject *guard = nullptr,
        std::function<void(QMessageBox::StandardButton choosenBtn)> callback = nullptr,
        QMessageBox::StandardButtons buttons = QMessageBox::Ok,
        QMessageBox::StandardButton defaultButton = QMessageBox::Ok,
        QMap<QMessageBox::StandardButton, QString> buttonTextOverrides = {},
        const QString &msg = {});

    // Conversion convenience
    static void resetAllDoNotAskAgainQuestions();
    static bool hasSuppressedQuestions();
    static QString msgDoNotAskAgain();
    static QString msgDoNotShowAgain();

    static void initialize(QtcSettings *settings);
};

} // namespace Utils
