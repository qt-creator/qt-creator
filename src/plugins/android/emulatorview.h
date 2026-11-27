// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/theme/theme.h>

#include <QSet>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QAbstractButton;
class QComboBox;
class QLabel;
class QTimer;
QT_END_NAMESPACE

namespace Utils {
class QtcButton;
class QtcIconButton;
}

namespace Android::Internal {

class EmulatorScreen;

void setupAndroidEmulatorView();
void showAndroidEmulator(const QString &avdName);
QWidget *createAndroidEmulatorDeviceView(const QString &avdName);

class EmulatorView final : public QWidget
{
    Q_OBJECT

public:
    explicit EmulatorView(QWidget *parent = nullptr);

    void selectAvd(const QString &avdName);
    QAbstractButton *popOutButton() const;

private:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

    void updateEmulators();
    void updateButtonStates();
    void updateScreen();
    void updateFoldButton();
    void showStatus(int dotColor, const QString &state, const QString &detail = {});
    void showError(const QString &message);

    void startEmulator();
    void shutdownEmulator();
    void toggleRunning();
    void connectKeys(QAbstractButton *button, const QStringList &keys);
    void toggleFold();

    QString currentAvd() const;
    bool isRunning(const QString &avdName) const;
    Utils::Theme::Color stateColor(const QString &avdName) const;

    QComboBox *m_avdBox;
    Utils::QtcButton *m_runButton;
    Utils::QtcIconButton *m_popOutButton;
    Utils::QtcIconButton *m_backButton;
    Utils::QtcIconButton *m_homeButton;
    Utils::QtcIconButton *m_overviewButton;
    Utils::QtcIconButton *m_powerButton;
    Utils::QtcIconButton *m_volumeUpButton;
    Utils::QtcIconButton *m_volumeDownButton;
    Utils::QtcIconButton *m_powerVolumeUpButton;
    Utils::QtcIconButton *m_powerVolumeDownButton;
    Utils::QtcIconButton *m_rotateLeftButton;
    Utils::QtcIconButton *m_rotateRightButton;
    Utils::QtcIconButton *m_deviceFrameButton;
    Utils::QtcIconButton *m_foldButton;
    QWidget *m_statusDot;
    QLabel *m_stateLabel;
    QLabel *m_detailLabel;
    QLabel *m_serialLabel;
    QLabel *m_postureLabel;
    EmulatorScreen *m_screen;
    QTimer *m_pollTimer;
    QStringList m_avds;
    QSet<QString> m_runningAvds;
    QSet<QString> m_startingAvds;
    QString m_connectingAvd;
    QString m_pendingAvd;
    bool m_changingPosture = false;
};

} // Android::Internal
