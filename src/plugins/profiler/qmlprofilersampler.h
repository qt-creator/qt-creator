// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "qmlrecordingtimeline.h"
#include "sampler.h"

#include <memory>
#include <optional>

namespace Profiler::Internal {
class QmlProfilerClientManager;
class QmlProfilerModelManager;
class QmlProfilerStateManager;
}

namespace Profiler::Internal {

// Settings for the QML profiler backend: whether to connect to a running QML debug
// server (host/port) or launch the configured executable, and the set of profiler
// features to record.
class QmlProfilerSamplerSettings : public SamplerSettings
{
    Q_OBJECT

public:
    QmlProfilerSamplerSettings();

    Utils::Result<std::shared_ptr<RecordingSession>> createSession() const override;
    void setLaunchTarget(const Utils::CommandLine &command) override;

    Utils::BoolAspect connectToServer{this}; // Connect to host/port instead of launching.
    Utils::StringAspect host{this};
    Utils::IntegerAspect port{this};

    // The QmlDebug::ProfileFeature bitmask to request, OR'd from the checked
    // feature toggles.
    quint64 requestedFeatures() const;

    // One toggle per QmlDebug::ProfileFeature, indexed by the feature value.
    QList<Utils::BoolAspect *> featureAspects;

protected:
    void fillOptions(RecordingSession &session) const override;
    void updateTargetEnabled() override;
};

// Records a real QML profiler trace (.qtd) over the QML debug protocol, either by
// launching an executable (injecting -qmljsdebugger) or by connecting to an
// already-running QML debug server. Available on every platform.
class PROFILER_EXPORT QmlProfilerSampler : public Sampler
{
public:
    QmlProfilerSampler();
    ~QmlProfilerSampler() override;

    Utils::Id id() const override { return SamplerIds::Qml; }
    QString displayName() const override;
    bool isAvailable(QString *error = nullptr) const override;
    void prepareLaunch(const std::shared_ptr<RecordingSession> &session) const override;
    QtTaskTree::ExecutableItem captureRecipe(
        const std::shared_ptr<RecordingSession> &session) const override;
    bool needsQmlChannel() const override { return true; }
    bool supportsPause() const override { return true; }

    SamplerSettings *settings() const override;

#ifdef WITH_TESTS
    QmlProfilerClientManager *clientManager() const { return m_clientManager.get(); }
#endif

private:
    std::unique_ptr<QmlProfilerSamplerSettings> m_settings;
    std::unique_ptr<Profiler::Internal::QmlProfilerModelManager> m_modelManager;
    std::unique_ptr<Profiler::Internal::QmlProfilerStateManager> m_stateManager;
    std::unique_ptr<Profiler::Internal::QmlProfilerClientManager> m_clientManager;

    mutable QmlPauseTracker m_pauseTracker;
    mutable bool m_initialized = false; // The model is set up for the recording.
};

// Why a recording that was stopped before it reached the QML debug server has
// no trace.
QString stoppedBeforeConnectedMessage();

} // namespace Profiler::Internal
