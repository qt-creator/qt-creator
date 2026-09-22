// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtprofilerwindow.h"

#include "qtprofilerinsight.h"
#include "qtprofilerrpc.h"
#include "qtprofilersettings.h"
#include "qtprofilersidebar.h"

#include <profiler/combinedsampler.h>
#include <profiler/combinedtraceloader.h>
#include <profiler/ctfplainviewmanager.h>
#include <profiler/perfprofilertracebackend.h>
#include <profiler/profilerrecorder.h>
#include <profiler/profilertr.h>
#include <profiler/profilerusage.h>
#include <profiler/qmlprofilerconstants.h>
#include <profiler/qmlprofilerplainviewmanager.h>
#include <profiler/recordingpage.h>
#include <profiler/sampletrace.h>
#include <profiler/samplerviewmanager.h>
#include <profiler/traceformat.h>
#include <profiler/welcomepage.h>

#include <coreplugin/actionmanager/command.h>
#include <coreplugin/minisplitter.h>

#include <tracing/timelinedetailswidget.h>
#include <tracing/timelineformatdata.h>

#include <utils/commandline.h>
#include <utils/environment.h>
#include <utils/fancymainwindow.h>
#include <utils/fileutils.h>
#include <utils/guiutils.h>
#include <utils/hostosinfo.h>
#include <utils/layoutbuilder.h>
#include <utils/progressindicator.h>
#include <utils/qtcprocess.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QScopeGuard>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QSplitter>
#include <QStackedWidget>
#include <QTime>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>

#include <algorithm>
#include <iostream>

using namespace Profiler;
using namespace Profiler::Internal;
using namespace Utils;
using namespace Utils::StyleHelper;

using namespace Qt::StringLiterals;

using namespace std::chrono;

namespace QtProfiler {

using Format = TraceFormat;

// pkexec's exit code for "the user dismissed the authentication dialog".
constexpr int pkexecDismissed = 126;

// One set of dock widgets. The views are tabbed onto the first by default; when
// stackVertically is set the second is split below it and the rest are tabbed
// onto the second instead (the sampler stacks Call Stacks and the CPU Flame
// Graph below CPU Usage). The range details dock is not part of a group:
// every backend fills the same one (see WindowPrivate::timelineDetails).
struct ViewGroup
{
    QList<QDockWidget *> docks;         // List with original dock widgets order
    bool stackVertically = false;
    bool built = false;                 // Views created and docked lazily on first use
};

class WindowPrivate : public QObject
{
public:
    WindowPrivate(Window *window = nullptr);

    void showOpenFileDialog();
    void showOpenCtfDirDialog();
    void updateLoadMenu(QMenu *menu, const QList<QAction *> &fixedActions);
    void showBackendConfig();
    void showWelcomePage();

    void onError(const QString &error); // Connected to the loaders' failure signals.
    void showError(const QString &error, const std::optional<SamplerFix> &fix);
    void applyFix(const SamplerFix &fix);
    void onLoadFinished(const Utils::FilePath &trace, Format format);
    void onGotoSourceLocation(const QString &fileUrl, int lineNumber, int columnNumber,
                              const QString &module = {}, quint64 offset = 0);

    ViewGroup &groupFor(Format format);
    QList<ViewGroup *> groupsFor(Format format);
    void ensureGroupBuilt(Format format);
    void resetLayout(Format format);
    void resetActiveLayout();
    void setActiveFormat(Format format);
    void closeCurrentTrace();
    void showTrace(const Utils::FilePath &filePath);
    void doLoad(const Utils::FilePath &filePath);
    void setTraceDuration(milliseconds ms);
    milliseconds traceDuration(Format format) const;

    // Ties the load about to be started to the loadFinished() it will emit, so that
    // a load finishing after another one was started reports its own trace instead
    // of whatever is selected by then. A manager loads one trace at a time, so a new
    // load on it supersedes the pending connection.
    template <typename Manager>
    void awaitLoad(Manager *manager, const Utils::FilePath &trace, Format format)
    {
        QMetaObject::Connection &connection = loadConnections[manager];
        disconnect(connection);
        connection = connect(manager, &Manager::loadFinished, this,
                             [this, trace, format] { onLoadFinished(trace, format); },
                             Qt::SingleShotConnection);
    }

    static void openHelpInBrowser();

    Window *q = nullptr;
    QStackedWidget *rightPane = nullptr;  // Welcome / recording page or trace area.
    WelcomePage *welcomePage = nullptr;   // Shown while no trace is loaded.
    RecordingPage *recordingPage = nullptr; // Shown while a recording is running.
    FancyMainWindow *traceArea = nullptr; // Hosts the trace view docks (right pane).
    MainSidebar *sidebar = nullptr;       // List of opened traces (left pane).
    // The one range details panel every backend's views fill, and its dock. It is
    // shared rather than per-backend so a trace shows a single "Details" view --
    // combined traces would otherwise put the QML and sampler ones side by side.
    Timeline::TimelineDetailsWidget *timelineDetails = nullptr;
    QDockWidget *detailsDock = nullptr;   // Created with the first view group.
    ProfilerRecorder *recorder = nullptr;
    QmlProfilerPlainViewManager *qmlManager;
    CtfPlainViewManager *ctfManager;
    SamplerViewManager *samplerManager;
    PerfProfilerTraceBackend *perfBackend;
    CombinedTraceLoader *combinedLoader; // Merges a combined bundle into one sampler trace.
    Format activeFormat = Format::Qml;
    Format shownFormat = Format::Qml; // The format of the trace on show, as soon as it is chosen.
    int pendingLoadReports = 0;       // Loads of the trace being opened that are still to finish.
    bool layingOut = false;           // Docks are being shown and hidden by resetLayout() or doLoad().
    QHash<const QObject *, QMetaObject::Connection> loadConnections; // Pending loads.
    QString lastLoadError;
    QSet<Utils::FilePath> pendingRecentFiles; // Join the recent files once they loaded.
    // Set when --record-for asked for a recording. Nobody is watching a dialog
    // then, so a failure has to reach stderr to be seen at all -- and it stays
    // set, because the flag says how this run was started, not where it is now.
    bool timedRecordingRequested = false;
    QLabel *traceDurationLabel = nullptr;
    ProgressIndicator *progressIndicator;
    ViewGroup qmlGroup;
    ViewGroup ctfGroup;
    ViewGroup samplerGroup;
    ViewGroup perfGroup;
};

WindowPrivate::WindowPrivate(Window *window)
    : QObject(window)
    , q(window)
{
    traceArea = new FancyMainWindow(q);
    traceArea->setDockNestingEnabled(true);
    traceArea->setDocumentMode(true);

    sidebar = new MainSidebar(q);

    welcomePage = new WelcomePage(q);
    recordingPage = new RecordingPage(q);

    rightPane = new QStackedWidget(q);
    rightPane->addWidget(welcomePage);
    rightPane->addWidget(recordingPage);
    rightPane->addWidget(traceArea);
    rightPane->setCurrentWidget(welcomePage);
    connect(rightPane, &QStackedWidget::currentChanged, this, [this](int) {
        if (rightPane->currentWidget() == welcomePage)
            ProfilerUsage::welcomeShown();
        else if (rightPane->currentWidget() == recordingPage)
            ProfilerUsage::recordingShown();
    });
    ProfilerUsage::welcomeShown();

    recorder = new ProfilerRecorder(this);
    // A --launch command line names the target for this run, so it overrides
    // whatever each backend persisted -- the executable, the arguments, and a
    // start mode that would attach or connect instead of launching -- for this
    // run only, as what it replaced is still what gets saved. Without one,
    // seeding an empty target clears what a previous --launch left behind and
    // leaves everything the user set themselves alone.
    if (settings().recordExecutable().isEmpty())
        recorder->seedLaunchTarget({}, {});
    else
        recorder->setLaunchTarget({settings().recordExecutable(), settings().recordArguments(),
                                   CommandLine::Raw});
    welcomePage->setBackends(recorder->backendNames(), recorder->currentBackend());
    showBackendConfig();

    connect(welcomePage, &WelcomePage::startRecordingRequested,
            recorder, &ProfilerRecorder::start);
    connect(welcomePage, &WelcomePage::backendChanged,
            recorder, &ProfilerRecorder::setCurrentBackend);
    connect(recorder, &ProfilerRecorder::currentBackendChanged,
            this, &WindowPrivate::showBackendConfig);
    connect(welcomePage, &WelcomePage::startPausedRequested,
            recorder, &ProfilerRecorder::startPaused);
    connect(recordingPage, &RecordingPage::stopRequested,
            recorder, &ProfilerRecorder::stop);
    connect(recordingPage, &RecordingPage::pauseRequested,
            recorder, &ProfilerRecorder::pause);
    connect(recordingPage, &RecordingPage::resumeRequested,
            recorder, &ProfilerRecorder::resume);
    connect(recorder, &ProfilerRecorder::pausedChanged,
            recordingPage, &RecordingPage::setPaused);

    connect(recorder, &ProfilerRecorder::started,
            this, [this](const QString &target) {
        recordingPage->showWaiting(target);
        recordingPage->setPauseSupported(recorder->canPause());
        rightPane->setCurrentWidget(recordingPage);
    });
    connect(recorder, &ProfilerRecorder::captureStarted,
            recordingPage, &RecordingPage::captureStarted);
    connect(recorder, &ProfilerRecorder::processingStarted,
            recordingPage, &RecordingPage::setProcessing);
    connect(recorder, &ProfilerRecorder::statusChanged,
            recordingPage, &RecordingPage::setStatus);
    connect(recorder, &ProfilerRecorder::progressChanged,
            recordingPage, &RecordingPage::setProgress);
    connect(recorder, &ProfilerRecorder::finished,
            this, [this](const FilePath &tracePath) {
        recordingPage->stop();
        showTrace(tracePath);
    });
    connect(recorder, &ProfilerRecorder::error, this,
            [this](const QString &e, const std::optional<SamplerFix> &fix) {
        recordingPage->stop();
        rightPane->setCurrentWidget(welcomePage);
        showError(e, fix);
    });

    timelineDetails = new Timeline::TimelineDetailsWidget(traceArea);
    qmlManager = new QmlProfilerPlainViewManager(timelineDetails, traceArea);
    ctfManager = new CtfPlainViewManager(timelineDetails, traceArea);
    samplerManager = new SamplerViewManager(timelineDetails, traceArea);
    perfBackend = new PerfProfilerTraceBackend(timelineDetails, this);

    progressIndicator = new ProgressIndicator(ProgressIndicatorSize::Large);
    progressIndicator->hide();

    connect(sidebar, &MainSidebar::traceActivated, this, &WindowPrivate::doLoad);

    connect(qmlManager, &QmlProfilerPlainViewManager::error, this, &WindowPrivate::onError);
    connect(qmlManager, &QmlProfilerPlainViewManager::gotoSourceLocation, this,
            [this](const QString &file, int line, int column) {
                onGotoSourceLocation(file, line, column);
            });
    connect(qmlManager, &QmlProfilerPlainViewManager::viewSwitchRequested, this,
            [](QWidget *to, QWidget *from) {
                auto toDock = qobject_cast<QDockWidget *>(to->parentWidget());
                auto fromDock = qobject_cast<QDockWidget *>(from->parentWidget());
                // A tabbed dock that is not current is moved out of sight, not hidden.
                if (toDock && fromDock && !fromDock->visibleRegion().isEmpty())
                    toDock->raise();
            });

    connect(ctfManager, &CtfPlainViewManager::error, this, &WindowPrivate::onError);
    connect(ctfManager, &CtfPlainViewManager::gotoSourceLocation, this,
            [this](const QString &file, int line, int column) {
                onGotoSourceLocation(file, line, column);
            });

    connect(samplerManager, &SamplerViewManager::error, this, &WindowPrivate::onError);
    // Unlike an error, this leaves the trace loaded, and no exit-on-error.
    connect(samplerManager, &SamplerViewManager::warning, this, [](const QString &warning) {
        AsynchronousMessageBox::warning(Tr::tr("Incomplete Trace"), warning);
    });
    connect(samplerManager, &SamplerViewManager::gotoSourceLocation,
            this, &WindowPrivate::onGotoSourceLocation);

    connect(perfBackend, &PerfProfilerTraceBackend::error, this, &WindowPrivate::onError);
    connect(perfBackend, &PerfProfilerTraceBackend::warning, this, [](const QString &warning) {
        AsynchronousMessageBox::warning(Tr::tr("Incomplete Trace"), warning);
    });
    connect(perfBackend, &PerfProfilerTraceBackend::gotoSourceLocation,
            this, [this](const Utils::Link &link) {
        // The backend counts columns from 0, the RPC schema from 1.
        onGotoSourceLocation(link.targetFilePath.toUrlishString(), link.target.line,
                             link.target.column + 1);
    });

    // A combined bundle is turned into one native-mixed sampler trace off the GUI
    // thread; when it is ready, show it through the sampler views.
    combinedLoader = new CombinedTraceLoader(this);
    connect(combinedLoader, &CombinedTraceLoader::merged, this, [this](const FilePath &dir) {
        // The QML views were already populated in doLoad; fill the sampler views
        // with the merged native-mixed trace. The combined layout is already set.
        setActiveFormat(Format::Combined);
        samplerManager->load(dir);
    });
    connect(combinedLoader, &CombinedTraceLoader::failed, this, &WindowPrivate::onError);
}

void WindowPrivate::showOpenFileDialog()
{
    // "metadata" matches a Common Trace Format metadata file, which selects the
    // containing directory as the CTF2 trace (see loadTraceFile).
    const QString filter = Tr::tr("Traces (*.qtd *.qzt *.ptq *.json metadata)") + ";;"_L1
                           + Tr::tr("QML Trace Files (*.qtd *.qzt)") + ";;"_L1
                           + Tr::tr("Perf Trace Files (*.ptq)") + ";;"_L1
                           + Tr::tr("Chrome Trace Format Files (*.json)") + ";;"_L1
                           + Tr::tr("Common Trace Format Metadata Files (metadata)") + ";;"_L1
                           + Tr::tr("All Files (*)");
    // Asynchronous (non-blocking) so it works on platforms where the calling thread
    // must not block in a nested event loop, e.g. WebAssembly without asyncify.
    const FilePath lastTrace = settings().lastTraceFile();
    const FilePath start = lastTrace.isEmpty() ? FileUtils::homePath() : lastTrace;
    FileUtils::getOpenFilePathAsync(Tr::tr("Load Trace File"), start, filter)
        .then(q, [this](const FilePath &filePath) {
            if (!filePath.isEmpty())
                q->loadTraceFile(filePath);
        });
}

void WindowPrivate::showOpenCtfDirDialog()
{
    const FilePath lastTrace = settings().lastTraceFile();
    const FilePath start = lastTrace.isEmpty() ? FileUtils::homePath() : lastTrace.parentDir();
    const FilePath dir = FileUtils::getExistingDirectory(
        Tr::tr("Load Common Trace Format Directory"), start);

    if (!dir.isEmpty())
        q->loadTraceFile(dir);
}

void WindowPrivate::updateLoadMenu(QMenu *menu, const QList<QAction *> &fixedActions)
{
    for (QAction *action : menu->actions()) {
        if (!fixedActions.contains(action)) {
            menu->removeAction(action);
            action->deleteLater();
        }
    }
    const FilePaths recentFiles = settings().sanitizedRecentFiles();
    if (recentFiles.isEmpty())
        return;
    menu->addSeparator();
    for (const FilePath &filePath : recentFiles) {
        QAction *action = menu->addAction(Utils::quoteAmpersands(filePath.shortNativePath()));
        connect(action, &QAction::triggered, this, [this, filePath] {
            q->loadTraceFile(filePath);
        });
    }
    menu->addSeparator();
    QAction *clearAction = menu->addAction(Core::msgClearMenu());
    connect(clearAction, &QAction::triggered, this, [] {
        settings().recentFiles.setValue({});
    });
}

void WindowPrivate::showBackendConfig()
{
    welcomePage->setActiveBackend(recorder->createConfigWidget());
    welcomePage->setStartPausedAvailable(recorder->currentBackendCanPause());
}

void WindowPrivate::onError(const QString &error)
{
    showError(error, std::nullopt);
}

void WindowPrivate::showError(const QString &error, const std::optional<SamplerFix> &fix)
{
    lastLoadError = error;
    progressIndicator->hide();

    // A run the command line drove has nobody to read a dialog: exiting on error
    // was asked for, or a recording was, and either way stderr is the only place
    // the failure can be seen. Without that, a scripted --record-for looks like
    // it ran and produced nothing.
    if (settings().exitOnError() || timedRecordingRequested)
        std::cerr << lastLoadError.toStdString() << std::endl;

    if (settings().exitOnError()) {
        // Deferred, to give time for further error notifications -- and with no
        // message box put up first: an application-modal window starves this
        // timer on macOS, where the Cocoa dispatcher then runs a modal session
        // and the quit is never delivered, leaving the tool hung instead of
        // exiting. The message has gone to stderr, which is what was asked for.
        QTimer::singleShot(0, [] { QApplication::exit(1); });
        return;
    }

    // Non-modal: the static QMessageBox::critical() spins a nested event loop via exec(),
    // which aborts on Qt for WebAssembly (no asyncify). AsynchronousMessageBox does not block.
    if (!fix) {
        AsynchronousMessageBox::critical(Tr::tr("Error"), error);
        return;
    }

    // The backend offered a system setting the user can change to make recording
    // work, so put it one click away instead of leaving them the command to run.
    // Same non-blocking box AsynchronousMessageBox builds, assembled here because
    // a QMessageBox takes its size from the content it has when it is shown: the
    // extra text and button have to be in place before that, or they are laid out
    // into a box already sized for less.
    // Cancel rather than OK: with the fix on offer this asks a question, and the
    // other answer is to leave the setting alone. It stays the default -- Enter
    // should not be a way to walk into a password prompt.
    auto *messageBox = new QMessageBox(QMessageBox::Critical, Tr::tr("Error"), error,
                                       QMessageBox::Cancel, Utils::dialogParent());
    messageBox->setAttribute(Qt::WA_DeleteOnClose);
    messageBox->setModal(true);
    messageBox->setInformativeText(fix->detail);
    QPushButton *fixButton = messageBox->addButton(fix->buttonText, QMessageBox::ActionRole);
    messageBox->setDefaultButton(QMessageBox::Cancel);
    connect(fixButton, &QPushButton::clicked, this, [this, fix = *fix] { applyFix(fix); });
    messageBox->show();
}

void WindowPrivate::applyFix(const SamplerFix &fix)
{
    // pkexec prompts for the password in its own graphical dialog, the only
    // elevation that works from a GUI with no terminal attached; plain sudo would
    // read from a tty that is not there.
    const FilePath pkexec = Environment::systemEnvironment().searchInPath("pkexec");
    if (pkexec.isEmpty()) {
        AsynchronousMessageBox::warning(
            Tr::tr("Cannot Elevate Privileges"),
            Tr::tr("\"pkexec\" was not found, so the change cannot be applied from here. "
                   "Run this as root instead:\n\n    sudo %1")
                .arg(fix.command.toUserOutput()));
        return;
    }

    auto *process = new Process(this);
    CommandLine elevated(pkexec);
    elevated.addCommandLineAsArgs(fix.command);
    process->setCommand(elevated);
    connect(process, &Process::done, this, [this, process, fix] {
        process->deleteLater();
        // The setting is live now, so go straight back to the recording the user
        // asked for; starting it again is the only confirmation they need.
        if (process->result() == ProcessResult::FinishedWithSuccess) {
            recorder->start();
            return;
        }
        // Dismissing the prompt is a deliberate "no", not a fault worth an error
        // box. A wrong password exits 127 instead and does get reported, with
        // pkexec's own "Not authorized" on stderr saying so.
        if (process->exitCode() == pkexecDismissed)
            return;
        const QString details = process->cleanedStdErr().trimmed();
        AsynchronousMessageBox::critical(
            Tr::tr("Could Not Apply Change"),
            details.isEmpty() ? Tr::tr("Running \"%1\" failed.").arg(fix.command.toUserOutput())
                              : Tr::tr("Running \"%1\" failed:\n\n%2")
                                    .arg(fix.command.toUserOutput(), details));
    });
    process->start();
}

void WindowPrivate::onLoadFinished(const FilePath &trace, Format format)
{
    const milliseconds duration = traceDuration(format);
    sidebar->setTraceDuration(trace, duration);
    if (trace == sidebar->currentTrace()) {
        setTraceDuration(duration);
        progressIndicator->hide();
    }
    if (pendingRecentFiles.remove(trace) && lastLoadError.isEmpty())
        settings().addRecentFile(trace);
    // A combined trace is in once both halves are.
    if (--pendingLoadReports <= 0 && lastLoadError.isEmpty())
        ProfilerUsage::traceLoaded(format);
    RPC::notifyTraceFileLoadingFinished(trace, lastLoadError);
}

void WindowPrivate::onGotoSourceLocation(const QString &fileUrl, int lineNumber, int columnNumber,
                                         const QString &module, quint64 offset)
{
    RPC::notifyTraceEventSelected(fileUrl, lineNumber, columnNumber, module, offset);
}

milliseconds WindowPrivate::traceDuration(Format format) const
{
    switch (format) {
    case Format::Qml: return qmlManager->traceDuration();
    case Format::Ctf: return ctfManager->traceDuration();
    case Format::Sampler: return samplerManager->traceDuration();
    case Format::Combined:
        return qMax(qmlManager->traceDuration(), samplerManager->traceDuration());
    case Format::Perf: return perfBackend->traceDuration();
    }
    Q_UNREACHABLE_RETURN(milliseconds{0});
}

ViewGroup &WindowPrivate::groupFor(Format format)
{
    switch (format) {
    case Format::Qml: return qmlGroup;
    case Format::Ctf: return ctfGroup;
    case Format::Sampler: return samplerGroup;
    case Format::Perf: return perfGroup;
    case Format::Combined:  // Combined spans several groups; use groupsFor().
        break;
    }
    Q_UNREACHABLE_RETURN(qmlGroup);
}

// Combined shows the QML and sampler views together; every other format maps to
// a single group. All group-level operations iterate over this list.
QList<ViewGroup *> WindowPrivate::groupsFor(Format format)
{
    switch (format) {
    case Format::Qml: return {&qmlGroup};
    case Format::Ctf: return {&ctfGroup};
    case Format::Sampler: return {&samplerGroup};
    case Format::Combined: return {&qmlGroup, &samplerGroup};
    case Format::Perf: return {&perfGroup};
    }
    Q_UNREACHABLE_RETURN({});
}

// A format's views are created and docked the first time that format is shown,
// not up front for every backend. This keeps a trace's tab context menu limited
// to the views that actually apply to it, instead of listing every backend's
// "CPU Usage", "Statistics", etc. (many of them duplicated).
void WindowPrivate::ensureGroupBuilt(Format format)
{
    // Combined has no group of its own; build the groups it shows instead.
    if (format == Format::Combined) {
        ensureGroupBuilt(Format::Qml);
        ensureGroupBuilt(Format::Sampler);
        return;
    }

    // The details panel is shared by all backends, so it gets a single dock, put
    // up with the first views to be built.
    if (!detailsDock)
        detailsDock = traceArea->addDockForWidget(timelineDetails);

    ViewGroup &group = groupFor(format);
    if (group.built)
        return;
    group.built = true;

    const auto buildGroup = [this](const QWidgetList &views, ViewGroup &g) {
        for (QWidget *w : views) {
            QDockWidget *dock = traceArea->addDockForWidget(w);
            g.docks.append(dock);
            // A raised tab is the user moving on to another view. Views that are
            // stacked instead of tabbed are all in view all the time.
            connect(dock, &QDockWidget::visibilityChanged, this, [this, dock, w](bool visible) {
                if (visible && !layingOut && rightPane->currentWidget() == traceArea
                    && !traceArea->tabifiedDockWidgets(dock).isEmpty()) {
                    ProfilerUsage::viewShown(shownFormat, w);
                }
            });
        }
    };

    switch (format) {
    case Format::Qml:
        buildGroup(qmlManager->views(traceArea), qmlGroup);
        break;
    case Format::Ctf:
        buildGroup(ctfManager->views(traceArea), ctfGroup);
        break;
    case Format::Sampler:
        buildGroup(samplerManager->views(traceArea), samplerGroup);
        // Stack Call Stacks and the flame graph below CPU Usage instead of
        // tabbing them all together.
        samplerGroup.stackVertically = true;
        break;
    case Format::Combined:
        break; // Handled above by building the QML and sampler groups.
    case Format::Perf:
        buildGroup(perfBackend->views(traceArea), perfGroup);
        break;
    }
}

void WindowPrivate::resetLayout(Format format)
{
    layingOut = true;
    const auto doneLayingOut = qScopeGuard([this] { layingOut = false; });

    ensureGroupBuilt(format);

    // The groups shown for each format. Combined tabs the QML and sampler view
    // docks together; both feed the one details dock on the right.
    const QList<ViewGroup *> active = groupsFor(format);

    // Setting "managed_dockwidget" excludes a dock from FancyMainWindow's tab
    // context menu (see FancyMainWindow::addDockActionsToMenu). We hide the other
    // formats' docks and take them out of the menu so a trace only offers the
    // views that apply to it. The details dock applies to every format and so
    // always stays visible and in the menu.
    const auto setInMenu = [](const ViewGroup &group, bool inMenu) {
        const QVariant managed = inMenu ? QVariant() : QVariant("true");
        for (QDockWidget *dw : group.docks)
            dw->setProperty("managed_dockwidget", managed);
    };

    // Hide the docks of every group that is not active, and keep only the active
    // groups' docks in the tab context menu.
    for (ViewGroup *group : {&qmlGroup, &ctfGroup, &samplerGroup, &perfGroup}) {
        const bool isActive = active.contains(group);
        if (!isActive) {
            for (QDockWidget *dw : std::as_const(group->docks))
                dw->setVisible(false);
        }
        setInMenu(*group, isActive);
    }

    // A single group may stack its views vertically (the sampler stacks Call
    // Stacks below CPU Usage); when several groups are combined, tab everything.
    const bool stackVertically = active.size() == 1 && active.first()->stackVertically;

    QDockWidget *firstDockWidget = nullptr;
    for (ViewGroup *group : std::as_const(active)) {
        for (QDockWidget *dw : std::as_const(group->docks)) {
            dw->setVisible(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
            dw->setDockLocation(Qt::TopDockWidgetArea);
#endif
            dw->setFloating(false);
            if (!firstDockWidget)
                firstDockWidget = dw;
        }
    }
    QTC_ASSERT(firstDockWidget, return);

    // Split the details off the first view before tabbing the others onto it.
    // QMainWindow::splitDockWidget() only splits when the anchor is not yet tabbed;
    // doing this after tabifying would just add the details as another tab.
    detailsDock->setVisible(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    detailsDock->setDockLocation(Qt::RightDockWidgetArea);
#endif
    detailsDock->setFloating(false);
    traceArea->splitDockWidget(firstDockWidget, detailsDock, Qt::Horizontal);

    // Each splitDockWidget() call divides the first dock's space again, so only
    // the second view is split off; the others are tabbed onto it.
    QDockWidget *stackedDockWidget = nullptr;
    for (ViewGroup *group : std::as_const(active)) {
        for (QDockWidget *dw : std::as_const(group->docks)) {
            if (dw == firstDockWidget)
                continue;
            if (!stackVertically) {
                traceArea->tabifyDockWidget(firstDockWidget, dw);
            } else if (!stackedDockWidget) {
                traceArea->splitDockWidget(firstDockWidget, dw, Qt::Vertical);
                stackedDockWidget = dw;
            } else {
                traceArea->tabifyDockWidget(stackedDockWidget, dw);
            }
        }
    }
    firstDockWidget->raise();
    if (stackedDockWidget)
        stackedDockWidget->raise();
}

void WindowPrivate::setActiveFormat(Format format)
{
    // Re-lay out when the format changes, or when this format's views are shown
    // for the first time (they are built lazily, so the initial layout of a
    // format that happens to already be the active one still needs doing).
    const QList<ViewGroup *> groups = groupsFor(format);
    const bool firstShow = std::any_of(groups.cbegin(), groups.cend(),
                                       [](const ViewGroup *g) { return !g->built; });
    if (activeFormat == format && !firstShow)
        return;
    activeFormat = format;
    resetLayout(format);
}

void WindowPrivate::resetActiveLayout()
{
    // Nothing to lay out until the first trace has built its views.
    const QList<ViewGroup *> groups = groupsFor(activeFormat);
    const bool built = std::all_of(groups.cbegin(), groups.cend(),
                                   [](const ViewGroup *g) { return g->built; });
    if (built)
        resetLayout(activeFormat);
}

void WindowPrivate::closeCurrentTrace()
{
    // Removing the current trace selects a neighbour, which reloads it via
    // traceActivated(). Only when nothing remains do we clear and show the
    // welcome page.
    if (sidebar->removeCurrentTrace())
        return;

    combinedLoader->cancel();
    perfBackend->cancelBackgroundWork();
    qmlManager->clear();
    ctfManager->clear();
    samplerManager->clear();
    perfBackend->clear();
    progressIndicator->hide();
    // Whichever view last filled the shared panel, its trace is gone now.
    timelineDetails->reset();
    rightPane->setCurrentWidget(welcomePage);
    RPC::notifyTraceDiscarded();
}

void WindowPrivate::showTrace(const FilePath &filePath)
{
    sidebar->addTrace(filePath); // Registers + selects it without triggering a reload.
    doLoad(filePath);
}

void WindowPrivate::doLoad(const FilePath &filePath)
{
    settings().lastTraceFile.setValue(filePath);
    combinedLoader->cancel();
    const TraceFile trace = identifyTrace(filePath);
    pendingLoadReports = trace.format == Format::Combined ? 2 : 1;
    shownFormat = trace.format;
    ProfilerUsage::traceShown(trace.format);
    {
        // Showing the trace area shows its raised tabs, which is not the user
        // moving on to another view.
        layingOut = true;
        const auto doneLayingOut = qScopeGuard([this] { layingOut = false; });
        rightPane->setCurrentWidget(traceArea);
    }
    setTraceDuration(milliseconds{0});
    timelineDetails->reset(); // Don't carry the previous trace's details over.
    progressIndicator->show();
    lastLoadError.clear();
    RPC::notifyTraceFileLoadingStarted(filePath);

    setActiveFormat(trace.format);
    switch (trace.format) {
    case Format::Combined:
        // A combined bundle holds both a native sampler trace and a QML trace.
        // The combined layout is set above, so there is no flash of the QML-only
        // one; populate the QML views from the bundle's .qtd, and merge the two
        // into one native-mixed sampler trace for the sampler views
        // (asynchronously; see the merged() handler).
        awaitLoad(qmlManager, filePath, Format::Combined);
        awaitLoad(samplerManager, filePath, Format::Combined);
        qmlManager->loadTraceFile(trace.path / combinedQmlFileName);
        combinedLoader->load(trace.path);
        break;
    case Format::Sampler:
        awaitLoad(samplerManager, filePath, Format::Sampler);
        samplerManager->load(trace.path);
        break;
    case Format::Ctf:
        awaitLoad(ctfManager, filePath, Format::Ctf);
        if (trace.path.isDir())
            ctfManager->loadCtf2(trace.path);
        else
            ctfManager->loadJson(trace.path);
        break;
    case Format::Qml:
        awaitLoad(qmlManager, filePath, Format::Qml);
        qmlManager->loadTraceFile(trace.path);
        break;
    case Format::Perf:
        awaitLoad(perfBackend, filePath, Format::Perf);
        perfBackend->load(trace.path);
        break;
    }
    sidebar->setTraceFormat(filePath, activeFormat);
}

void WindowPrivate::setTraceDuration(milliseconds ms)
{
    const nanoseconds ns = duration_cast<nanoseconds>(ms);
    const QString durationString = Timeline::formatTime(ns);
    const QString text = Tr::tr("Trace duration: %1").arg(durationString);
    traceDurationLabel->setText(text);
}

void WindowPrivate::showWelcomePage()
{
    rightPane->setCurrentWidget(welcomePage);
}

void WindowPrivate::openHelpInBrowser()
{
    QDesktopServices::openUrl({"https://doc.qt.io/qtcreator/creator-qml-performance-monitor.html"});
}

Window::Window(QWidget *parent)
    : QMainWindow(parent)
    , d(new WindowPrivate(this))
{
    // Embedded in a host that supplies the trace: everything that would open, switch
    // or close one behind the host's back is left out, so the window shows that trace
    // and nothing else.
    const bool embedded = settings().embedded();

    QAction *recordAction = nullptr;
    if (!embedded && !ProfilerRecorder::isTraceViewerOnly()) {
        recordAction = new QAction(Icons::PLUS.icon(), Tr::tr("New Recording"), this);
        recordAction->setToolTip(Tr::tr("Set up and start a new recording."));
        recordAction->setShortcut(QKeySequence::New);
        connect(recordAction, &QAction::triggered, d, &WindowPrivate::showWelcomePage);
        connect(d->sidebar, &MainSidebar::newRecordingRequested, recordAction, &QAction::trigger);
    }

    QAction *loadTraceFileAction = nullptr;
    if (!embedded) {
        loadTraceFileAction = new QAction(Icons::FILE.icon(), Tr::tr("Load Trace File"), this);
        connect(loadTraceFileAction, &QAction::triggered, d, &WindowPrivate::showOpenFileDialog);
        connect(d->welcomePage, &WelcomePage::loadTraceRequested,
                loadTraceFileAction, &QAction::trigger);
    }

    // Loading a Common Trace Format *directory* needs a directory picker, which blocks in a
    // nested event loop (QFileDialog::getExistingDirectory) and which the browser cannot offer
    // anyway (it only hands us file content, not a browsable directory). Omit the action on
    // WebAssembly rather than crash on a dead-end feature.
    QAction *loadCtfDirAction = nullptr;
#ifndef Q_OS_WASM
    if (!embedded) {
        loadCtfDirAction = new QAction(Icons::OPENFILE.icon(),
                                       Tr::tr("Load Common Trace Format Directory"), this);
        loadCtfDirAction->setToolTip(Tr::tr("Load a Common Trace Format trace directory."));
        connect(loadCtfDirAction, &QAction::triggered, d, &WindowPrivate::showOpenCtfDirDialog);
    }
#endif

    QAction *loadTraceAction = nullptr;
    if (!embedded) {
        loadTraceAction = new QAction(Icons::OPENFILE.icon(), Tr::tr("Load Trace"), this);
        loadTraceAction->setShortcut(QKeySequence::Open);
        connect(loadTraceAction, &QAction::triggered, this, [=] {
            const TraceFile lastTraceFile = identifyTrace(settings().lastTraceFile());
            const bool isFile = !loadCtfDirAction
                                || lastTraceFile.format != Format::Ctf
                                || !lastTraceFile.path.isDir();
            QAction *currentAction = isFile ? loadTraceFileAction : loadCtfDirAction;
            currentAction->trigger();
        });
    }

    QAction *closeTraceAction = nullptr;
    if (!embedded) {
        closeTraceAction = new QAction(Icons::CLOSE_TOOLBAR.icon(), Tr::tr("Close Trace"), this);
#if defined(Q_OS_WASM) || defined(Q_OS_MACOS)
        // On WebAssembly the browser keeps Ctrl+W for closing its own tab, so that key
        // never reaches us. On macOS Cmd+W closes the window, which is not ours to take.
        closeTraceAction->setShortcut(QKeySequence::Delete);
#else
        closeTraceAction->setShortcut(QKeySequence::Close);
#endif
        closeTraceAction->setEnabled(d->sidebar->hasTrace());
        connect(closeTraceAction, &QAction::triggered, d, &WindowPrivate::closeCurrentTrace);
        connect(d->sidebar, &MainSidebar::hasTraceChanged, closeTraceAction, &QAction::setEnabled);
    }

    QAction *usageStatisticsAction = nullptr;
    if (!embedded && usageStatisticsAvailable()) {
        usageStatisticsAction = new QAction(Tr::tr("Usage Statistics"), this);
        usageStatisticsAction->setCheckable(true);
        usageStatisticsAction->setChecked(settings().usageStatistics());
        usageStatisticsAction->setToolTip(
            Tr::tr("Send pseudonymous usage statistics to The Qt Company"));
        connect(usageStatisticsAction, &QAction::toggled, this, &setUsageStatisticsEnabled);
        settings().usageStatistics.addOnChanged(usageStatisticsAction, [usageStatisticsAction] {
            usageStatisticsAction->setChecked(settings().usageStatistics());
        });
    }

    auto helpAction = new QAction("?", this);
    helpAction->setToolTip(Tr::tr("Open Help in Web Browser"));
    helpAction->setShortcut(QKeySequence::HelpContents);
    connect(helpAction, &QAction::triggered, this, &WindowPrivate::openHelpInBrowser);

    d->traceDurationLabel = new QLabel;
    d->traceDurationLabel->setContentsMargins(SpacingTokens::PaddingHM, 0,
                                              SpacingTokens::PaddingHM, 0);
    d->traceDurationLabel->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Preferred);

    // Emptied rather than hidden: the label is what pushes the help action to
    // the toolbar's right edge.
    connect(d->sidebar, &MainSidebar::hasTraceChanged, d->traceDurationLabel,
            [label = d->traceDurationLabel](bool hasTrace) {
        if (!hasTrace)
            label->clear();
    });

    auto toolBar = new QToolBar;
    toolBar->setObjectName("QmlProfileTraceViewer");
    if (loadCtfDirAction) {
        auto loadButton = new QToolButton;
        loadButton->setDefaultAction(loadTraceAction);
        auto loadMenu = new QMenu(loadButton);
        loadMenu->addAction(loadTraceFileAction);
        loadMenu->addAction(loadCtfDirAction);
        connect(loadMenu, &QMenu::aboutToShow, d,
                [d = d, loadMenu, fixedActions = loadMenu->actions()] {
            d->updateLoadMenu(loadMenu, fixedActions);
        });
        loadButton->setMenu(loadMenu);
        loadButton->setPopupMode(QToolButton::MenuButtonPopup);
        toolBar->addWidget(loadButton);
    } else if (loadTraceAction) {
        toolBar->addAction(loadTraceAction);
    }
    if (recordAction)
        toolBar->addAction(recordAction);
    if (closeTraceAction)
        toolBar->addAction(closeTraceAction);
    if (!embedded)
        toolBar->addSeparator();
    toolBar->addWidget(d->traceDurationLabel);
    if (usageStatisticsAction)
        toolBar->addAction(usageStatisticsAction);
    toolBar->addAction(helpAction);
    toolBar->setMovable(false);
    toolBar->setIconSize(QSize(16, 16));
    addToolBar(toolBar);

    // Views are built lazily when the first trace of each format is shown, so
    // there is nothing to lay out yet. The reset-layout action re-lays out
    // whichever format is active once a trace has been loaded.
    connect(d->traceArea, &FancyMainWindow::resetLayout, d, &WindowPrivate::resetActiveLayout);

    if (embedded) {
        // The host decides which trace is shown, so the list to switch between them
        // has nothing to offer. It stays alive as the window's record of the current
        // trace, its format and its duration; it is only never shown.
        d->sidebar->hide();
        // Nor is the welcome page, which offers to record a trace of the window's own:
        // until the host's trace is loaded, the trace area stays empty.
        d->rightPane->setCurrentWidget(d->traceArea);
        setCentralWidget(d->rightPane);
    } else {
        auto splitter = new Core::MiniSplitter(Qt::Horizontal);
        splitter->addWidget(d->sidebar);
        splitter->addWidget(d->rightPane);
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        splitter->setSizes({200, 800});
        setCentralWidget(splitter);
    }

    d->progressIndicator->attachToWidget(this);

    restoreGeometry(settings().windowGeometry());
}

void Window::loadTraceFile(const FilePath &filePath)
{
#ifndef Q_OS_WASM
    d->pendingRecentFiles.insert(filePath);
#endif
    d->showTrace(filePath);
}

bool Window::selectBackend(const QString &name)
{
    if (!d->recorder->selectBackend(name))
        return false;
    d->welcomePage->setCurrentBackend(d->recorder->currentBackend());
    return true;
}

void Window::startTimedRecording(std::chrono::milliseconds duration)
{
    d->timedRecordingRequested = true;
    d->recorder->startTimed(duration);
}

void Window::closeEvent(QCloseEvent *event)
{
    settings().windowGeometry.setValue(saveGeometry());
    d->recorder->writeSettings();
    d->recorder->stopAndWait();
    QMainWindow::closeEvent(event);
}

} // namespace QtProfiler
