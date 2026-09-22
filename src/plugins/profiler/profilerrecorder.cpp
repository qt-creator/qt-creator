// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "profilerrecorder.h"

#include "callstacksampler.h"
#include "combinedsampler.h"
#include "perfsampler.h"
#include "profilertr.h"
#include "profilerusage.h"
#include "qmlprofilersampler.h"
#include "qttracesampler.h"
#include "sampler.h"

#include <utils/commandline.h>
#include <utils/layoutbuilder.h>
#include <utils/qtcassert.h>
#include <utils/qtcsettings.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <QRegularExpression>
#include <QUrl>
#include <QTimer>
#include <QWidget>

#include <memory>
#include <optional>
#include <vector>

using namespace Utils;
using namespace Qt::StringLiterals;

using namespace std::chrono;

namespace Profiler::Internal {

static const Key selectedBackendKey("Profiler/SelectedBackend");

// The host names behind a whitespace-separated URL list, for the recording page's
// status line. What the Perf sampler reports is the DEBUGINFOD_URLS list it asks
// (see PerfSymbolizer::fetchDebugFiles()); the host is the part that identifies
// who is being waited on, and the only part short enough for one line. A request
// URL, whose build-id path says nothing a user needs, would come out the same.
static QString debugInfoServerNames(const QString &urls)
{
    static const QRegularExpression whitespace("\\s+"_L1);
    QStringList hosts;
    const QStringList entries = urls.split(whitespace, Qt::SkipEmptyParts);
    for (const QString &entry : entries) {
        const QString host = QUrl(entry).host();
        hosts << (host.isEmpty() ? entry : host);
    }
    hosts.removeDuplicates();
    return hosts.join(", "_L1);
}

class ProfilerRecorderPrivate : public QObject
{
public:
    explicit ProfilerRecorderPrivate(ProfilerRecorder *recorder);

    void startRecording(const QString &target);
    void beginRecording(const QString &target);
    void finishRecording();
    // Passes on what the session reports; connected to its reporter.
    void updateReports();
    Sampler *backend() const;
    Sampler *backendById(Utils::Id id) const;

    ProfilerRecorder *q = nullptr;

    std::vector<std::unique_ptr<Sampler>> backends;
    // Indices into `backends` that are offered here (see Sampler::isOffered),
    // in display order. This is what the frontend offers.
    std::vector<int> offered;
    // The environment to launch in. It comes from the frontend's target rather
    // than the settings, so it is not persisted with them.
    Environment seededEnvironment;
    int current = 0; // Index into `offered`.

    std::shared_ptr<RecordingSession> session; // Non-null while recording.
    // The backend of the running recording, which outlives a change of the
    // selected one -- and which the run-control path does not select at all.
    Sampler *active = nullptr;
    QtTaskTree::QSingleTaskTreeRunner runner;
    bool ownsRecipe = false; // The recorder runs the capture itself.
    QTimer downloadDelay;    // Before a debug-info download is worth naming.
    bool downloadNameable = false;
    bool recording = false;
    bool capturing = false;               // Set once the backend went live.
    QString target;                       // What the running recording records.
    bool pausedReported = false;          // What pausedChanged() last said.
    bool waitingForShutdown = false;      // Set while stopAndWait() runs.
    std::optional<milliseconds> duration; // Set by startTimed(); auto-stop span.
    // How long the capture had run when it was asked to stop. recordedTime() keeps
    // counting through the post-processing, which is not what was recorded.
    std::optional<milliseconds> recordedWhenStopped;
};

ProfilerRecorderPrivate::ProfilerRecorderPrivate(ProfilerRecorder *recorder)
    : QObject(recorder)
    , q(recorder)
{
    // The native call-stack samplers first (macOS mach-based, Linux perf-based),
    // then the QML-protocol profiler, then the composite that records a native
    // sampler and the QML profiler against one target at once (see
    // design-docs/native-mixed-profiler-design.md), and last the trace the
    // target writes for itself.
    backends.push_back(std::make_unique<CallStackSampler>());
    backends.push_back(std::make_unique<PerfSampler>());
    backends.push_back(std::make_unique<QmlProfilerSampler>());
    backends.push_back(std::make_unique<CombinedSampler>());
    backends.push_back(std::make_unique<QtTraceSampler>());

    LaunchTargetSettings::instance().readSettings();
    for (const std::unique_ptr<Sampler> &backend : backends) {
        if (SamplerSettings *settings = backend->settings())
            settings->readSettings();
    }

    for (int i = 0; i < int(backends.size()); ++i) {
        if (backends[i]->isOffered())
            offered.push_back(i);
    }
    // Should not happen -- QmlProfilerSampler is available everywhere -- but an
    // empty selector would leave the frontend with nothing to explain.
    if (offered.empty()) {
        for (int i = 0; i < int(backends.size()); ++i)
            offered.push_back(i);
    }

    const Id selectedBackend = Id::fromSetting(Utils::userSettings().value(selectedBackendKey));
    for (int index = 0; index < int(offered.size()); ++index) {
        if (backends[offered[index]]->id() == selectedBackend) {
            current = index;
            break;
        }
    }

    // A query answered from this machine passes through the download state in
    // microseconds, so a download is only named once it has lasted long enough
    // to be a wait somebody is sitting through. One shot, armed when a download
    // appears: a delay, not a watch.
    downloadDelay.setSingleShot(true);
    downloadDelay.setInterval(300ms);
    connect(&downloadDelay, &QTimer::timeout, this, [this] {
        downloadNameable = true;
        updateReports();
    });
}

void ProfilerRecorderPrivate::updateReports()
{
    if (!session)
        return;
    // Report the switch to capturing exactly once. A startTimed() span is
    // measured from here too, so that launching the target, connecting to it or
    // elevating the capture is not counted against it.
    if (session->isPaused() != pausedReported) {
        pausedReported = session->isPaused();
        emit q->pausedChanged(pausedReported);
    }
    if (!capturing && session->isStarted()) {
        capturing = true;
        emit q->captureStarted();
        if (duration) {
            QTimer::singleShot(*duration, this, [this] {
                if (session)
                    session->requestStop();
            });
        }
    }
    emit q->progressChanged(session->progressPercent());

    // A debug-info download holds up post-processing without moving the
    // progress bar, for as long as the server takes to answer -- which may be
    // forever. Name it, so the wait is at least attributable (the Perf
    // backend's "Download missing debug information" setting turns it off).
    const RecordingSession::DebugInfoDownload download = session->debugInfoDownload();
    if (download.percent < 0) {
        downloadDelay.stop();
        downloadNameable = false;
        emit q->statusChanged({}, {});
        return;
    }
    if (!downloadNameable) {
        if (!downloadDelay.isActive())
            downloadDelay.start();
        return;
    }
    const QString server = debugInfoServerNames(download.url);
    QString text;
    if (server.isEmpty()) {
        text = download.percent == 0
                   ? Tr::tr("Downloading debug information...")
                   : Tr::tr("Downloading debug information... %1%").arg(download.percent);
    } else {
        text = download.percent == 0
                   ? Tr::tr("Downloading debug information from %1...").arg(server)
                   : Tr::tr("Downloading debug information from %1... %2%")
                         .arg(server).arg(download.percent);
    }
    // The line names the servers; the whole URL, which carries a build id long
    // enough to crowd everything else out, goes in the tool tip.
    emit q->statusChanged(text, download.url);
}

Sampler *ProfilerRecorderPrivate::backend() const
{
    if (current < 0 || current >= int(offered.size()))
        return nullptr;
    return backends[offered[current]].get();
}

Sampler *ProfilerRecorderPrivate::backendById(Id id) const
{
    for (int index : offered) {
        if (backends[index]->id() == id)
            return backends[index].get();
    }
    return nullptr;
}

void ProfilerRecorderPrivate::startRecording(const QString &target)
{
    recording = true;
    capturing = false;
    this->target = target;
    pausedReported = false;
    downloadNameable = false;
    recordedWhenStopped.reset();
    // The recipe (or the user) ends the capture; either way that is the switch
    // from recording to post-processing. Reported from the request itself, so
    // nothing has to watch the flag for it.
    // A recording that failed to start can still be asked to stop as it is torn
    // down, after it has finished.
    session->onStopRequested(this, [this] {
        if (!recording)
            return;
        recordedWhenStopped = duration_cast<milliseconds>(session->recordedTime());
        emit q->processingStarted();
    });
    // Likewise for progress, the debug-info download and capture going live:
    // the session says when they move, rather than being asked.
    connect(session->reporter(), &RecordingReporter::changed,
            this, &ProfilerRecorderPrivate::updateReports);
    emit q->started(target);
    if (active)
        ProfilerUsage::recordingStarted(active->id().toString());
}

void ProfilerRecorderPrivate::beginRecording(const QString &target)
{
    ownsRecipe = true;
    startRecording(target);

    // The backend owns the complete recipe: it launches the target (when
    // session->launchCommand is set), captures it, and tears it down.
    runner.start(QtTaskTree::Group{active->recordRecipe(session)}, [] {},
                 [this](QtTaskTree::DoneWith) { finishRecording(); });
}

void ProfilerRecorderPrivate::finishRecording()
{
    if (!recording)
        return;
    recording = false;
    capturing = false;
    ownsRecipe = false;
    downloadDelay.stop();
    duration.reset(); // One-shot: do not auto-stop a later manual recording.

    const std::shared_ptr<RecordingSession> finished = session;
    const milliseconds recordedTime = recordedWhenStopped.value_or(
        finished ? duration_cast<milliseconds>(finished->recordedTime()) : 0ms);
    session.reset();
    Sampler *sampler = active;
    active = nullptr;

    if (waitingForShutdown)
        return; // Shutting down: don't hand a trace to a frontend that is going away.

    if (sampler) {
        ProfilerUsage::recordingFinished(sampler->id().toString(),
                                         finished && finished->result && *finished->result,
                                         recordedTime);
    }

    if (!finished || !finished->result) {
        emit q->error(Tr::tr("Recording did not produce a trace."));
        return;
    }
    const Result<FilePath> &result = *finished->result;
    if (!result) {
        emit q->error(result.error(), sampler ? sampler->availableFix() : std::nullopt);
        return;
    }
    emit q->finished(*result);
}

ProfilerRecorder::ProfilerRecorder(QObject *parent)
    : QObject(parent)
    , d(new ProfilerRecorderPrivate(this))
{}

ProfilerRecorder::~ProfilerRecorder()
{
    stopAndWait();
}

QStringList ProfilerRecorder::backendNames() const
{
    QStringList names;
    for (int index : d->offered)
        names << d->backends[index]->displayName();
    return names;
}

QList<Id> ProfilerRecorder::backendIds() const
{
    QList<Id> ids;
    for (int index : d->offered)
        ids << d->backends[index]->id();
    return ids;
}

void ProfilerRecorder::setTargetChosenElsewhere(bool chosen)
{
    for (const std::unique_ptr<Sampler> &backend : d->backends) {
        if (SamplerSettings *settings = backend->settings())
            settings->setTargetChosenElsewhere(chosen);
    }
}

void ProfilerRecorder::setOptionsChosenElsewhere(bool chosen)
{
    for (const std::unique_ptr<Sampler> &backend : d->backends) {
        if (SamplerSettings *settings = backend->settings())
            settings->setOptionsChosenElsewhere(chosen);
    }
}

Sampler *ProfilerRecorder::backendById(Id id) const
{
    return d->backendById(id);
}

int ProfilerRecorder::currentBackend() const
{
    return d->current;
}

void ProfilerRecorder::setCurrentBackend(int index)
{
    if (index < 0 || index >= int(d->offered.size()) || index == d->current)
        return;
    d->current = index;
    emit currentBackendChanged(index);
}

bool ProfilerRecorder::selectBackend(const QString &name)
{
    for (int i = 0; i < int(d->offered.size()); ++i) {
        const QString id = d->backends[d->offered[i]]->id().toString();
        if (id.compare(name, Qt::CaseInsensitive) == 0
            || id.endsWith(u'.' + name, Qt::CaseInsensitive)) {
            setCurrentBackend(i);
            return true;
        }
    }
    for (int i = 0; i < int(d->offered.size()); ++i) {
        if (d->backends[d->offered[i]]->displayName().contains(name, Qt::CaseInsensitive)) {
            setCurrentBackend(i);
            return true;
        }
    }
    return false;
}

QWidget *ProfilerRecorder::createConfigWidget() const
{
#ifdef UTILS_NOWIDGETS
    return nullptr;
#else
    Sampler *backend = d->backend();
    SamplerSettings *settings = backend ? backend->settings() : nullptr;
    if (!settings)
        return nullptr;
    settings->refreshTargetEnabled();
    auto widget = new QWidget;
    settings->layouter()().attachTo(widget);
    return widget;
#endif
}

void ProfilerRecorder::seedLaunchTarget(const CommandLine &command,
                                        const FilePath &workingDirectory,
                                        const Environment &environment)
{
    // A field the user has typed over reads as neither empty nor what we put
    // there last time, and is left alone.
    const auto seed = [](auto &field, auto &lastSeeded, const auto &value) {
        if (!field().isEmpty() && field() != lastSeeded())
            return;
        field.setValue(value);
        lastSeeded.setValue(value);
    };

    LaunchTargetSettings &target = LaunchTargetSettings::instance();
    seed(target.executable, target.seededExecutable, command.executable());
    seed(target.arguments, target.seededArguments, command.arguments());
    seed(target.workingDirectory, target.seededWorkingDirectory, workingDirectory);
    d->seededEnvironment = environment;
}

void ProfilerRecorder::setLaunchTarget(const CommandLine &command)
{
    // Every backend, for the same reason seedLaunchTarget() seeds all of them:
    // the target has to survive the user switching backend.
    for (const std::unique_ptr<Sampler> &backend : d->backends) {
        if (SamplerSettings *settings = backend->settings())
            settings->setLaunchTarget(command);
    }
}

bool ProfilerRecorder::isRecording() const
{
    return d->recording;
}

bool ProfilerRecorder::isCapturing() const
{
    return d->recording && d->capturing;
}

bool ProfilerRecorder::isProcessing() const
{
    return d->recording && d->session && d->session->isStopRequested();
}

int ProfilerRecorder::processingProgress() const
{
    return d->session ? d->session->progressPercent() : 0;
}

QString ProfilerRecorder::currentTarget() const
{
    return d->recording ? d->target : QString();
}

milliseconds ProfilerRecorder::recordedTime() const
{
    return d->session ? duration_cast<milliseconds>(d->session->recordedTime()) : 0ms;
}

void ProfilerRecorder::start()
{
    startImpl(false);
}

void ProfilerRecorder::startPaused()
{
    startImpl(true);
}

void ProfilerRecorder::startImpl(bool paused)
{
    if (d->recording)
        return;

    Sampler *backend = d->backend();
    QTC_ASSERT(backend, return);

    QString reason;
    if (!backend->isAvailable(&reason)) {
        emit error(reason);
        return;
    }

    SamplerSettings *settings = backend->settings();
    if (!settings) {
        emit error(Tr::tr("This backend cannot be configured for recording."));
        return;
    }

    const Result<std::shared_ptr<RecordingSession>> created = settings->createSession();
    if (!created) {
        emit error(created.error());
        return;
    }
    d->session = *created;
    d->session->launchEnvironment = d->seededEnvironment;
    d->active = backend;
    if (paused && backend->supportsPause())
        d->session->setPaused(true);

    // Name the recording for the frontend: the launched command, the attach
    // target, or the connect endpoint.
    QString target;
    if (d->session->launchCommand)
        target = d->session->launchCommand->executable().fileName();
    else if (!d->session->processName.isEmpty())
        target = d->session->processName;
    else if (!d->session->serverUrl.isEmpty())
        target = d->session->serverUrl.host() + u':' + QString::number(d->session->serverUrl.port());
    d->beginRecording(target);
}

void ProfilerRecorder::startTimed(milliseconds duration)
{
    start();
    if (!d->recording)
        return; // start() reported the error already.
    d->duration = duration;
}

Result<std::shared_ptr<RecordingSession>> ProfilerRecorder::beginRunControlRecording(
    Id backendId, const QString &target, bool paused)
{
    if (d->recording)
        return ResultError(Tr::tr("A recording is already running."));

    Sampler *backend = d->backendById(backendId);
    QTC_ASSERT(backend, return ResultError(Tr::tr("Unknown profiling backend.")));

    QString reason;
    if (!backend->isAvailable(&reason))
        return ResultError(reason);

    SamplerSettings *settings = backend->settings();
    if (!settings)
        return ResultError(Tr::tr("This backend cannot be configured for recording."));

    d->active = backend;
    d->session = settings->createRunControlSession();
    if (paused && backend->supportsPause())
        d->session->setPaused(true);
    d->startRecording(target);
    return d->session;
}

void ProfilerRecorder::endRunControlRecording(const std::shared_ptr<RecordingSession> &session)
{
    if (d->session != session)
        return;
    if (!d->ownsRecipe)
        d->finishRecording();
}

void ProfilerRecorder::stop()
{
    if (d->session)
        d->session->requestStop();
}

bool ProfilerRecorder::currentBackendCanPause() const
{
    const Sampler *backend = d->backend();
    return backend && backend->supportsPause();
}

bool ProfilerRecorder::canPause() const
{
    return d->session && d->active && d->active->supportsPause();
}

bool ProfilerRecorder::isPaused() const
{
    return d->session && d->session->isPaused();
}

void ProfilerRecorder::pause()
{
    if (canPause())
        d->session->setPaused(true);
}

void ProfilerRecorder::resume()
{
    if (canPause())
        d->session->setPaused(false);
}

void ProfilerRecorder::stopAndWait()
{
    if (!d->recording || !d->session)
        return;
    // Whatever the trace still becomes is not for a frontend that is going
    // away, so leave the recording unreported.
    d->waitingForShutdown = true;

    // Ask the capture to end on its own terms first: the sampling worker polls
    // this flag, and perf's recipe stops "perf record" by it.
    d->session->requestStop();

    // A capture the run machinery drives winds down with its run control, which
    // is not ours to end. Both callers are shutting down, so nothing follows
    // that would want waitingForShutdown cleared.
    if (!d->ownsRecipe)
        return;

    // Ours is, so end it. Cancelling runs the recipe's done handler, leaving
    // the recording finished once this returns, and it is what bounds the wait:
    // a backend that would not come back on its own -- one stalled on an
    // unresponsive debuginfod server, say -- has its tasks cancelled rather
    // than waited for.
    d->runner.cancel();
    d->waitingForShutdown = false;
}

void ProfilerRecorder::writeSettings() const
{
    if (Sampler *backend = d->backend())
        Utils::userSettings().setValue(selectedBackendKey, backend->id().toSetting());
    LaunchTargetSettings::instance().writeSettings();
    for (const std::unique_ptr<Sampler> &backend : d->backends) {
        if (SamplerSettings *settings = backend->settings())
            settings->writeSettings();
    }
}

} // namespace Profiler::Internal
