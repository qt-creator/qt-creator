// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <utils/filepath.h>
#include <utils/result.h>

#include <QImage>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QSize>

#include <functional>
#include <memory>
#include <optional>

namespace Android::Internal {

// The values match the emulator's PostureValue.
enum class EmulatorPosture { Closed = 1, HalfOpen = 2, Open = 3, Flipped = 4, Tent = 5 };

class RunningEmulator
{
public:
    QString avdName;
    QString serialNumber;
    int grpcPort = 0;
    QByteArray grpcToken;
    bool hasKeyboard = false;
    Utils::FilePath skinDirectory;
    QSize touchSize;
    QList<EmulatorPosture> postures;
    EmulatorPosture foldPosture = EmulatorPosture::Closed;
};

QList<RunningEmulator> runningEmulators();
std::optional<RunningEmulator> runningEmulator(const QString &avdName);

QStringList emulatorAvdNames();
QStringList emulatorAvdNames(const QList<RunningEmulator> &running);
Utils::Result<> launchEmulator(const QString &avdName);
void setLaunchedWithoutWindow(const QString &avdName, bool withoutWindow);
bool wasLaunchedWithoutWindow(const QString &avdName);

// Longer than Android's long-press timeout, which is 400 or 500 ms.
const int emulatorLongPressMs = 500;

enum class TouchPhase { Begin, Move, End };
enum class KeyAction { Down, Up, Press };

// The values match the emulator's SkinRotation: quarter turns counterclockwise.
enum class EmulatorRotation { Portrait, Landscape, ReversePortrait, ReverseLandscape };

class EmulatorConnection final : public QObject,
                                 public std::enable_shared_from_this<EmulatorConnection>
{
    Q_OBJECT

public:
    using Done = std::function<void(const Utils::Result<> &)>;

    static Utils::Result<std::shared_ptr<EmulatorConnection>> open(const QString &avdName);
    static void waitForBoot(const QString &avdName, QObject *context,
                            const std::function<void(
                                const Utils::Result<std::shared_ptr<EmulatorConnection>> &)> &done);
    ~EmulatorConnection() override;

    QString avdName() const;
    QString serialNumber() const;
    bool hasKeyboard() const;
    Utils::FilePath skinDirectory() const;

    void refresh(const Done &done);
    bool isBooted() const;

    void startStreaming(const QObject *client, const QSize &maxSize);
    void stopStreaming(const QObject *client);
    QImage frame() const;

    EmulatorRotation rotation() const;
    QSize screenSize() const;
    QSize displaySize() const;
    QPoint displayToNative(const QPointF &displayPos) const;

    void screenshot(const std::function<void(const Utils::Result<QImage> &)> &done);

    void touch(TouchPhase phase, const QPointF &displayPos, const Done &done = {});
    void sendKey(const QString &key, KeyAction action, const Done &done = {});
    void sendKeyChord(const QStringList &keys, KeyAction action, const Done &done = {});
    void typeText(const QString &text, const Done &done = {});

    void setRotation(EmulatorRotation rotation, const Done &done = {});
    void rotateLeft();
    void rotateRight();

    QList<EmulatorPosture> postures() const;
    EmulatorPosture foldPosture() const;
    bool isFolded() const;
    void setPosture(EmulatorPosture posture, const Done &done = {});

    void shutdown(const Done &done);

signals:
    void frameChanged();
    void streamStopped(const QString &reason);

private:
    friend class EmulatorConnectionPrivate;

    explicit EmulatorConnection(const RunningEmulator &emulator);

    void startStream(const QSize &maxSize);

    class EmulatorConnectionPrivate *d;
};

#ifdef WITH_TESTS
QObject *createEmulatorConnectionTest();
#endif

} // Android::Internal
