// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "profiler_global.h"
#include "sampler.h"

#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/id.h>

#include <QObject>
#include <QStringList>

#include <chrono>
#include <optional>

QT_BEGIN_NAMESPACE
class QWidget;
QT_END_NAMESPACE

namespace Utils { class CommandLine; }

namespace Profiler::Internal {

class Sampler;

// Drives the recording backends: which of them are usable here, which one is
// selected, its configuration controls, and the recording itself. It owns no
// GUI, so the standalone viewer and Qt Creator's Profile mode can share one
// implementation; both drive a WelcomePage and a RecordingPage from it.
class PROFILER_EXPORT ProfilerRecorder : public QObject
{
    Q_OBJECT

public:
    explicit ProfilerRecorder(QObject *parent = nullptr);
    ~ProfilerRecorder() override;

    // Whether this build can only view traces, not record them (e.g. WASM build in browser).
    static constexpr bool isTraceViewerOnly()
    {
#ifdef Q_OS_WASM
        return true;
#else
        return false;
#endif
    }

    // The backends offered here, in display order. Backends that cannot run in
    // this environment are left out (see Sampler::isAvailable).
    QStringList backendNames() const;
    // Their ids, in the same order, for a frontend that pairs a backend with
    // its own way of profiling the same thing.
    QList<Utils::Id> backendIds() const;

    int currentBackend() const;
    void setCurrentBackend(int index);
    // Selects a backend by its id, whole or its last part ("CallStack" for
    // "Profiler.Sampler.CallStack"), or else by a part of its display name, all
    // case-insensitively. The id comes first because it stays the same across
    // renames and UI languages. Returns false if none matches.
    bool selectBackend(const QString &name);

    // The current backend's own configuration controls, or null when it has
    // none. The caller takes ownership.
    QWidget *createConfigWidget() const;

    // Points every backend at a target the frontend knows about: the command
    // line passed on the command line, the active run configuration, and so on.
    // Values the user has edited since the last seed are left alone.
    void seedLaunchTarget(const Utils::CommandLine &command,
                          const Utils::FilePath &workingDirectory,
                          const Utils::Environment &environment = {});

    // Points every backend at a target that was named rather than offered -- the
    // standalone tool's --launch. Unlike seedLaunchTarget(), this overrides what
    // the backends have persisted, including a start mode that would not launch
    // at all: a target given on the command line is the one to record, not a
    // suggestion a previous session's settings can outvote. Every backend is set,
    // so switching backend in the UI keeps the target. Nothing of it is saved:
    // writeSettings() still writes what it replaced.
    void setLaunchTarget(const Utils::CommandLine &command);

    // Whether the target comes from somewhere other than the backends' own
    // settings -- a run configuration, say. The settings that pick a target then
    // go read-only, leaving the rest of a backend's options alone.
    void setTargetChosenElsewhere(bool chosen);
    // Whether the backends' own options come from somewhere else as well, which
    // makes those read-only too.
    void setOptionsChosenElsewhere(bool chosen);

    // The backend with this id among those offered here, or null.
    Sampler *backendById(Utils::Id id) const;

    bool isRecording() const;
    // Whether the running recording's backend is capturing yet (see
    // captureStarted()), what it records, and for how long it has captured,
    // leaving out its pauses. For a frontend that comes back to a recording.
    bool isCapturing() const;
    // Whether capture is over and the backend still processing what it got,
    // and how far it has come.
    bool isProcessing() const;
    int processingProgress() const;
    QString currentTarget() const;
    std::chrono::milliseconds recordedTime() const;

    void start();
    // Like start(), but the capture begins paused: nothing is recorded until
    // resume(). Only meaningful when canPause() is true for the backend.
    void startPaused();

    // Starts a recording whose target Qt Creator's run machinery launches (see
    // profilersamplerruncontrol.cpp): the recorder builds the session from the
    // backend's options, then watches and reports it exactly as one it runs
    // itself, while the caller supplies the process. The caller drives the
    // returned session's capture and must call endRunControlRecording() when
    // that is over, however it ended. With `paused`, the recording begins
    // paused when the backend can pause.
    Utils::Result<std::shared_ptr<RecordingSession>> beginRunControlRecording(
        Utils::Id backendId, const QString &target, bool paused);
    // Ends the recording `session` belongs to. A no-op when another recording
    // has begun since, so a late caller cannot end its successor.
    void endRunControlRecording(const std::shared_ptr<RecordingSession> &session);

    // Starts, then stops again `duration` after the backend actually goes live,
    // so launch and connect time is not counted against the span.
    void startTimed(std::chrono::milliseconds duration);
    void stop();

    // Whether the selected backend can start a recording paused, and pause it.
    bool currentBackendCanPause() const;
    // Whether the running recording's backend can pause.
    bool canPause() const;
    bool isPaused() const;
    void pause();
    void resume();

    // Stops and pumps events until the recording has wound down. Needed on
    // shutdown: a still-running worker would block the global thread pool at
    // exit and leave the launched process behind.
    void stopAndWait();

    void writeSettings() const;

signals:
    void currentBackendChanged(int index);
    // A recording has begun; `target` names what is being recorded.
    void started(const QString &target);
    // The backend is capturing. Whatever the start took -- launching the
    // target, bringing up a debug connection, answering a consent prompt --
    // is over by now, and the recording's clock runs from here.
    void captureStarted();
    // Capture was suspended or continued; also emitted for a recording that
    // starts paused, before captureStarted().
    void pausedChanged(bool paused);
    // Capture is over, but the backend is still symbolizing and writing.
    void processingStarted();
    void progressChanged(int percent);
    // What post-processing is waiting on, ready for a status line; empty once
    // the wait is over. `toolTip` carries the detail too long to show inline.
    void statusChanged(const QString &text, const QString &toolTip);
    // The recording produced the trace at `tracePath`.
    void finished(const Utils::FilePath &tracePath);
    // `fix` is a system setting the backend says would make recording work,
    // for the frontend to offer next to the message.
    void error(const QString &message, const std::optional<SamplerFix> &fix = {});

private:
    void startImpl(bool paused);

    class ProfilerRecorderPrivate *d;
};

} // namespace Profiler::Internal
