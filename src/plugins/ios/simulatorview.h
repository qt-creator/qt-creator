// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "simulatorcontrol.h"

#include <utils/temporaryfile.h>
#include <utils/theme/theme.h>

#include <QList>
#include <QWidget>

#include <memory>
#include <optional>

QT_BEGIN_NAMESPACE
class QAbstractButton;
class QComboBox;
class QLabel;
class QTimer;
QT_END_NAMESPACE

namespace Utils {
class Process;
class QtcButton;
class QtcIconButton;
}

namespace Ios::Internal {

class SimulatorScreen;
class SimulatorStateWatcher;
class StatusDot;

void setupIosSimulatorView();
void showIosSimulator(const QString &udid);
QWidget *createIosSimulatorDeviceView(const QString &udid);

class SimulatorView final : public QWidget
{
    Q_OBJECT

public:
    explicit SimulatorView(QWidget *parent = nullptr);

    void selectDevice(const QString &udid);
    QAbstractButton *popOutButton() const;

private:
    friend class SimulatorTest;

    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

    void updateDevices();
    void populateDeviceBox();
    void updateButtonStates();
    void updateScreenStream();
    void stopScreenStream();
    void updateScreenButtons();
    void showStatus(Utils::Theme::Color dotColor, const QString &state,
                    const QString &detail = {});
    void showError(const QString &udid, const QString &message);
    void updateBlockShortcutsToolTip();
    void updateSimulatorAppButton();

    void boot();
    void shutdownDevice();
    void toggleRunning();
    void grabScreenshot();
    void handleScreenshot();

    SimulatorInfo currentSimulator() const;
    QString currentDeviceId() const;
    QString simulatorState(const QString &udid) const;

    QComboBox *m_deviceBox;
    Utils::QtcButton *m_runButton;
    Utils::QtcButton *m_simulatorAppButton;
    Utils::QtcIconButton *m_popOutButton;
    Utils::QtcIconButton *m_rotateLeftButton;
    Utils::QtcIconButton *m_homeButton;
    Utils::QtcIconButton *m_rotateRightButton;
    Utils::QtcIconButton *m_foldButton;
    Utils::QtcIconButton *m_halfFoldButton;
    Utils::QtcIconButton *m_unfoldButton;
    Utils::QtcIconButton *m_deviceFrameButton;
    Utils::QtcIconButton *m_blockShortcutsButton;
    StatusDot *m_statusDot;
    QLabel *m_stateLabel;
    QLabel *m_detailLabel;
    QLabel *m_identifierLabel;
    SimulatorScreen *m_screen;
    Utils::Process *m_captureProcess;
    std::unique_ptr<Utils::TemporaryFilePath> m_shotFile;
    QTimer *m_streamTimer;
    QList<SimulatorInfo> m_devices;
    QString m_pendingDeviceId;
    SimulatorStateWatcher *m_stateWatcher = nullptr;
    bool m_updatingDevices = false;
    bool m_devicesOutdated = false;

    struct DeviceError
    {
        QString udid;
        QString message;
        std::optional<QString> state;
    };
    std::optional<DeviceError> m_error;
};

} // Ios::Internal
