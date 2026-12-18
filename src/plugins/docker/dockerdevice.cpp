// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "dockerdevice.h"

#include "dockerapi.h"
#include "dockerconstants.h"
#include "dockercontainerthread.h"
#include "dockerdevicewidget.h"
#include "dockertr.h"

#include <coreplugin/icore.h>

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevicewidget.h>
#include <projectexplorer/devicesupport/processlist.h>
#include <projectexplorer/environmentkitaspect.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/projectexplorericons.h>

#include <client/bridgedfileaccess.h>
#include <client/cmdbridgeclient.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/devicefileaccess.h>
#include <utils/environment.h>
#include <utils/fsengine/fsengine.h>
#include <utils/globaltasktree.h>
#include <utils/guiutils.h>
#include <utils/hostosinfo.h>
#include <utils/infolabel.h>
#include <utils/itemviews.h>
#include <utils/layoutbuilder.h>
#include <utils/pathlisteditor.h>
#include <utils/port.h>
#include <utils/processinfo.h>
#include <utils/processinterface.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/sortfiltermodel.h>
#include <utils/synchronizedvalue.h>
#include <utils/temporaryfile.h>
#include <utils/terminalhooks.h>
#include <utils/treemodel.h>
#include <utils/url.h>
#include <utils/widgets.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileSystemWatcher>
#include <QHeaderView>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardItem>
#include <QTcpServer>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QtTaskTree/QConditional>

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

using namespace Core;
using namespace Docker::Internal;
using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

Q_LOGGING_CATEGORY(dockerDeviceLog, "qtc.docker.device", QtWarningMsg);

namespace Docker {
namespace Internal {

const char DockerDeviceDataImageIdKey[] = "DockerDeviceDataImageId";
const char DockerDeviceDataRepoKey[] = "DockerDeviceDataRepo";
const char DockerDeviceDataTagKey[] = "DockerDeviceDataTag";
const char DockerDeviceUseOutsideUser[] = "DockerDeviceUseUidGid";
const char DockerDeviceMappedPaths[] = "DockerDeviceMappedPaths";
const char DockerDeviceKeepEntryPoint[] = "DockerDeviceKeepEntryPoint";
const char DockerDeviceEnableLldbFlags[] = "DockerDeviceEnableLldbFlags";
const char DockerDeviceExtraArgs[] = "DockerDeviceExtraCreateArguments";
const char DockerDeviceEnvironment[] = "DockerDeviceEnvironment";

static QString repoAndTagFor(const QString &repo, const QString &tag, const QString &imageId)
{
    if (repo == "<none>")
        return imageId;

    if (tag == "<none>")
        return repo;

    return repo + ':' + tag;
}

class DockerDeviceFileAccess final : public CmdBridge::FileAccess
{
public:
    explicit DockerDeviceFileAccess(DockerDevicePrivate *dev)
        : m_dev(dev)
    {}

    QString mapToDevicePath(const FilePath &filePath) const final;

    DockerDevicePrivate *m_dev = nullptr;
};

class DockerFallbackFileAccess final : public UnixDeviceFileAccess
{
    const FilePath m_rootPath;

public:
    explicit DockerFallbackFileAccess(const FilePath &rootPath)
        : m_rootPath(rootPath)
    {}

    Result<RunResult> runInShellImpl(const CommandLine &cmdLine, const QByteArray &stdInData) const final
    {
        Process proc;
        proc.setWriteData(stdInData);
        proc.setCommand(
            {m_rootPath.withNewPath(cmdLine.executable().path()), cmdLine.splitArguments()});
        proc.runBlocking();

        return RunResult {
            proc.resultData().m_exitCode,
            proc.readAllRawStandardOutput(),
            proc.readAllRawStandardError(),
        };
    }
};

class DockerDevicePrivate final : public QObject
{
public:
    explicit DockerDevicePrivate(DockerDevice *parent, ContainerToolSettings *settings)
        : q(parent)
        , m_containerSettings(settings)
    {
        QObject::connect(q, &DockerDevice::applied, this, [this] { stopCurrentContainer(); });
    }

    ~DockerDevicePrivate() { stopCurrentContainer(); }

    Result<QString> updateContainerAccess();
    Result<> ensureReachable(const FilePath &other);
    void shutdown();
    Result<FilePath> localSource(const FilePath &other) const;

    Result<QPair<OsType, OsArch>> osTypeAndArch() const;

    Result<CommandLine> withDockerExecCmd(
        const QString &markerTemplate,
        const CommandLine &cmd,
        const std::optional<Environment> &env = std::nullopt,
        const std::optional<FilePath> &workDir = std::nullopt,
        bool interactive = false,
        bool withPty = false,
        bool withMarker = true);

    bool prepareForBuild(const Target *target);
    Tasks validateMounts() const;
    PathMappings mountPairs(const QStringList &entries) const;

    void stopCurrentContainer();
    Result<Environment> fetchEnvironment() const;

    Result<FilePath> getCmdBridgePath() const;

    struct CreateCommandLineParams
    {
        bool x11Forwarding = false;
        QString x11Display;
        bool useLocalUidGid = false;
        bool mountCmdBridge = false;
        bool keepEntryPoint = false;
        bool enableLldbFlags = false;
        QString network;
        QList<int> publishedPorts;
        PathMappings mounts;
        QString extraArgs;
        QString repoTag;
    };

    CreateCommandLineParams appliedParams() const;
    CreateCommandLineParams volatileParams() const;

    QStringList createMountArgs(const CreateCommandLineParams &p) const;
    CommandLine createCommandLine(const CreateCommandLineParams &p);

    bool isImageAvailable() const;

    Result<DeviceFileAccessPtr> createBridgeFileAccess(
        SynchronizedValue<DeviceFileAccessPtr>::unique_lock &fileAccess)
    {
        Result<FilePath> cmdBridgePath = getCmdBridgePath();

        if (!cmdBridgePath)
            return ResultError(cmdBridgePath.error());

        auto fAccess = std::make_unique<DockerDeviceFileAccess>(this);

        if (auto result = updateContainerAccess(); !result)
            return ResultError(result.error());

        Result<> initResult = ResultOk;
        if (q->mountCmdBridge()
            && cmdBridgePath->isSameDevice(m_containerSettings->binaryPath())) {
            // The mount is picked from image metadata rather than a live uname,
            // so a binary that cannot exec (wrong arch, say) is more likely here
            // than after deployAndInit()'s own probing - which is exactly when a
            // marker matters most.
            fAccess->setPidMarker(Utils::pidMarkerTemplate());
            initResult = fAccess->init(
                q->rootPath().withNewPath("/tmp/_qtc_cmdbridge"), q->environment(), false);
        } else {
            // Prepare a fallback access so we can deploy the CmdBridge ...
            *fileAccess = std::make_unique<DockerFallbackFileAccess>(q->rootPath());
            // We have to unlock here so that recursive calls to getFileAccess() will not deadlock.
            fileAccess.unlock();

            // ... and then deploy the CmdBridge.
            fAccess->setPidMarker(Utils::pidMarkerTemplate());
            CmdBridge::FileAccess::DeployResult res
                = fAccess->deployAndInit(Core::ICore::libexecPath(), q->rootPath(), q->environment());
            initResult = res ? ResultOk : ResultError(res.error().message);

            // Dont forget to re-lock.
            fileAccess.lock();
        }

        if (!initResult)
            return ResultError(initResult.error());

        return fAccess;
    }

    // The ports for tool connections were chosen when the container was created.
    // Each is made reachable on the same number here, so that one URL serves the
    // application inside the container and the tool outside. Only the ports that
    // are tunneled are offered. Runs in the main thread, where the tunnels live.
    void startTunnels(const DeviceFileAccessPtr &bridge, const QList<int> &ports)
    {
        QTC_ASSERT(QThread::currentThread() == thread(), return);
        if (ports.isEmpty() || *m_fileAccess.readLocked() != bridge)
            return; // The container was stopped, or the bridge replaced, in the meantime.

        m_tunnels.clear();
        PortList tunneledPorts;
        for (const int port : ports) {
            Result<std::unique_ptr<CmdBridge::TcpPortForward>> tunnel
                = static_cast<CmdBridge::FileAccess *>(bridge.get())
                      ->forwardTcpPort("127.0.0.1", port, port);
            if (!tunnel) {
                qCWarning(dockerDeviceLog).noquote()
                    << "Cannot tunnel port" << port << ":" << tunnel.error();
                continue;
            }
            m_tunnels.push_back(std::move(*tunnel));
            tunneledPorts.addPort(Port(port));
        }
        q->setFreePorts(tunneledPorts);
    }

    bool shouldRetryBridge() const { return m_retryBridge && m_bridgeRetryTimer.hasExpired(); }

    // Returns the cached access, unless it is a fallback that is still worth retrying.
    DeviceFileAccessPtr cachedFileAccess() const
    {
        auto fileAccess = m_fileAccess.readLocked();
        if (*fileAccess && !shouldRetryBridge())
            return *fileAccess;
        return {};
    }

    DeviceFileAccessPtr createFileAccess()
    {
        if (DeviceFileAccessPtr fileAccess = cachedFileAccess())
            return fileAccess;

        DockerApi *api = DockerApi::instance(q->type());
        QTC_ASSERT(api, return nullptr);
        if (!api->imageExists(q->repoAndTag()))
            return nullptr;

        SynchronizedValue<DeviceFileAccessPtr>::unique_lock fileAccess = m_fileAccess.writeLocked();
        if (*fileAccess && !shouldRetryBridge())
            return *fileAccess;

        // Cleared for the duration of the attempt, so that the recursive getFileAccess()
        // calls made while deploying take the fallback instead of starting another attempt.
        m_retryBridge = false;

        Result<DeviceFileAccessPtr> fAccess = createBridgeFileAccess(fileAccess);

        const QList<int> tunnelPorts = [this] {
            const auto deviceThread = m_deviceThread.readLocked(); // Guards m_tunnelPorts.
            return m_tunnelPorts;
        }();
        if (fAccess) {
            *fileAccess = std::move(*fAccess);
            m_bridgeAttempts = 0;
            DeviceFileAccessPtr bridge = *fileAccess;
            fileAccess.unlock();
            // Off the main thread, forwardTcpPort() waits for the main thread, which
            // may be waiting for m_fileAccess.
            QMetaObject::invokeMethod(this, [this, bridge, tunnelPorts] {
                startTunnels(bridge, tunnelPorts);
            });
            return bridge;
        }

        // Without the bridge nothing carries the tunneled ports.
        if (!tunnelPorts.isEmpty())
            q->setFreePorts({});

        m_retryBridge = ++m_bridgeAttempts < MaxBridgeAttempts;
        m_bridgeRetryTimer = QDeadlineTimer(BridgeRetryDelay);

        qCWarning(dockerDeviceLog).noquote() << "Failed to start CmdBridge:" << fAccess.error()
                                             << ", falling back to slow direct access";

        *fileAccess = std::make_shared<DockerFallbackFileAccess>(q->rootPath());
        return *fileAccess;
    }

    void updateHandlesFileCache()
    {
        auto handlesFileDataCache = m_handlesFileCache.writeLocked();
        handlesFileDataCache->imageId = q->imageId();
        handlesFileDataCache->repoAndTag = q->repoAndTag();
        handlesFileDataCache->repoAndTagEncoded = q->repoAndTagEncoded();
    }

    DockerDevice *const q;
    ContainerToolSettings *m_containerSettings = nullptr;

    bool m_isShutdown = false;
    SynchronizedValue<DeviceFileAccessPtr> m_fileAccess;
    SynchronizedValue<std::unique_ptr<DockerContainerThread>> m_deviceThread;

    // Guarded by m_fileAccess. Bringing up the bridge can fail transiently, so a cached
    // fallback is replaced by another attempt instead of degrading the whole session.
    // Attempts are spaced out, or a burst of file operations would spend them all on the
    // same transient failure.
    static constexpr int MaxBridgeAttempts = 3;
    static constexpr std::chrono::seconds BridgeRetryDelay{5};
    bool m_retryBridge = false;
    QList<int> m_tunnelPorts; // Guarded by m_deviceThread.
    std::vector<std::unique_ptr<CmdBridge::TcpPortForward>> m_tunnels; // Main thread only.
    int m_bridgeAttempts = 0;
    QDeadlineTimer m_bridgeRetryTimer;

    struct HandlesFileData
    {
        QString repoAndTag;
        QString repoAndTagEncoded;
        QString imageId;
    };
    SynchronizedValue<HandlesFileData> m_handlesFileCache;
};

static WrappedProcessInterface *makeProcessInterface(
    IDevice::ConstPtr device, DockerDevicePrivate *devicePrivate)
{
    std::weak_ptr<const IDevice> weakDevice = device;

    const auto wrapCommandLine =
        [devicePrivate](const ProcessSetupData &setupData, const QString &markerTemplate,
                        const QString & /*exitCodeTemplate*/)
        -> Result<CommandLine> {
        QTC_ASSERT(
            devicePrivate,
            return ResultError(
                Tr::tr("Docker device is not initialized. Cannot create command line.")));

        const bool inTerminal = setupData.m_terminalMode != TerminalMode::Off
                                || setupData.m_ptyData.has_value();

        const bool interactive = setupData.m_processMode == ProcessMode::Writer
                                 || !setupData.m_writeData.isEmpty() || inTerminal;

        return devicePrivate->withDockerExecCmd(
            markerTemplate,
            setupData.m_commandLine,
            setupData.m_environment,
            setupData.rawWorkingDirectory(),
            interactive,
            inTerminal,
            !setupData.m_ptyData
                && !setupData.m_extraData.value(Utils::TARGET_REPORTS_PID).toBool());
    };

    const auto controlSignalFunction =
        [weakDevice, devicePrivate](ControlSignal controlSignal, qint64 remotePid) {
            QTC_ASSERT(devicePrivate, return);
            auto device = weakDevice.lock();
            if (!device)
                return;

            auto dfa = std::dynamic_pointer_cast<DockerDeviceFileAccess>(device->fileAccess());
            if (dfa) {
                dfa->signalProcess(remotePid, controlSignal);
            } else {
                const int signal = ProcessInterface::controlSignalToInt(controlSignal);
                Process p;
                p.setCommand(
                    {device->rootPath().withNewPath("kill"),
                     {QString("-%1").arg(signal), QString("%2").arg(remotePid)}});
                p.runBlocking();
            }
        };

    WrappedProcessInterface *processInterface
        = new WrappedProcessInterface(wrapCommandLine, controlSignalFunction);

    QObject::connect(device.get(), &QObject::destroyed, processInterface, [processInterface] {
        processInterface->emitDone(
            ProcessResultData{
                -1,
                ProcessExitStatus::CrashExit,
                ProcessError::UnknownError,
                Tr::tr("Device is shut down."),
            });
    });

    return processInterface;
}

QString driveLetterContainerPath(const FilePath &normalizedHostPath)
{
    const QString path = normalizedHostPath.path();
    if (!normalizedHostPath.startsWithDriveLetter())
        return path;
    return '/' + path.left(1) + path.mid(2); // strip the colon: C:/dev/src -> /C/dev/src
}

QString mountPathFor(OsType hostOs, const FilePath &hostPath)
{
    // path(), not nativePath(): the separators follow hostOs, not the host the
    // tests happen to run on.
    if (hostOs != OsTypeWindows)
        return hostPath.path();
    // The destination the mount is bound at, which a Linux container reads
    // case-sensitively, so it has to be the spelling containerPathFor() answers.
    return driveLetterContainerPath(hostPath.normalizedPathName());
}

QString invertedDriveLetterPath(OsType hostOs, const FilePath &devicePath)
{
    if (hostOs != OsTypeWindows)
        return {};
    if (devicePath.osType() == OsTypeWindows || devicePath.osType() == OsTypeOther)
        return {};

    static const QRegularExpression linuxPathRegex("^/([A-Za-z])/(.*)?$");
    const QRegularExpressionMatch match = linuxPathRegex.match(devicePath.path());
    if (!match.hasMatch())
        return {};
    return match.captured(1).toUpper() + ":/" + match.captured(2);
}

Result<FilePath> hostPathFor(
    const PathMappings &mounts, OsType hostOs, const FilePath &devicePath)
{
    // The inversion undoes the implicit C:/dev/src -> /c/dev/src mapping a
    // Windows host gets (see mapToDevicePath), which only applies as long as the
    // mount does not name a container path itself. A named one wins over it:
    // "/w" is then a mount point, not drive W. So the plain path goes first.
    QStringList candidates{devicePath.path()};
    const QString inverted = invertedDriveLetterPath(hostOs, devicePath);
    if (!inverted.isEmpty())
        candidates << inverted;

    for (const QString &candidate : candidates) {
        if (const FilePath hostPath = mappedHostPath(mounts, FilePath::fromString(candidate));
            !hostPath.isEmpty()) {
            return hostPath;
        }
    }

    return ResultError(
        Tr::tr("localSource: No mount point found for %1").arg(devicePath.toUserOutput()));
}

// The aspect's own operator()() expands macros, mounts.value() does not.
PathMappings DockerDevicePrivate::mountPairs(const QStringList &entries) const
{
    return parsePathMappings(entries, q->osType(), q->mounts.macroExpander());
}

Tasks DockerDevicePrivate::validateMounts() const
{
    Tasks result;

    for (const PathMapping &mount : mountPairs(q->mounts.value())) {
        if (const Result<> res = validateMount(mount); !res)
            result.append(Task(Task::Error, res.error(), {}, -1, {}));
    }
    return result;
}

Result<Environment> DockerDevicePrivate::fetchEnvironment() const
{
    Process envCaptureProcess;

    CommandLine cmdLine{m_containerSettings->binaryPath(), {"run", "--rm", "-i"}};
    cmdLine.addArgs(q->extraArgs(), CommandLine::Raw);
    cmdLine.addArg(q->repoAndTag());

    envCaptureProcess.setCommand(cmdLine);
    envCaptureProcess.setWriteData("printenv\n");
    envCaptureProcess.runBlocking();
    if (envCaptureProcess.result() != ProcessResult::FinishedWithSuccess) {
        return ResultError(envCaptureProcess.readAllStandardError());
    }
    const QStringList envLines = QString::fromUtf8(envCaptureProcess.readAllRawStandardOutput())
                                     .split('\n', Qt::SkipEmptyParts);

    const Result<QPair<OsType, OsArch>> osInfo = osTypeAndArch();
    if (!osInfo) {
        qCWarning(dockerDeviceLog).noquote()
            << "Failed to determine OS type and architecture for environment capture:"
            << osInfo.error() << "Falling back to Linux.";
    }

    const OsType osType = osInfo.value_or(qMakePair(OsTypeLinux, OsArchX86)).first;

    const QStringList filteredLines = filtered(envLines, [](const QString &line) {
        // We don't want to capture the following environment variables:
        static const QStringList filterKeys{"_=", "HOSTNAME=", "PWD=", "HOME="};
        return !anyOf(filterKeys, [&line](const QString &key) { return line.startsWith(key); });
    });

    return Environment(NameValueDictionary(filteredLines, osType));
}

QString DockerDeviceFileAccess::mapToDevicePath(const FilePath &filePath) const
{
    if (!filePath.isLocal())
        return filePath.path();
    return containerPathFor(
        m_dev->mountPairs(m_dev->q->mounts.value()), HostOsInfo::hostOs(), filePath.path());
}

QString containerPathFor(const PathMappings &mounts, OsType hostOs, const QString &hostPath)
{
    // make sure to convert windows style paths to unix style paths with the file system case:
    // C:/dev/src -> /C/dev/src
    const FilePath normalized = FilePath::fromString(hostPath).normalizedPathName();

    // A mount that names its container path decides where the file is, so it
    // takes precedence over the drive-letter conversion below.
    const FilePath mapped = mappedDevicePath(mounts, normalized);
    if (!mapped.isEmpty())
        return mapped.path();

    if (hostOs == OsTypeWindows)
        return driveLetterContainerPath(normalized);
    return normalized.path();
}

Result<CommandLine> DockerDevicePrivate::withDockerExecCmd(
    const QString &markerTemplate,
    const CommandLine &cmd,
    const std::optional<Environment> &env,
    const std::optional<FilePath> &workDir,
    bool interactive,
    bool withPty,
    bool withMarker)
{
    QString containerId;

    if (const Result<QString> result = updateContainerAccess(); !result)
        return make_unexpected(result.error());
    else
        containerId = *result;

    CommandLine dockerCmd{m_containerSettings->binaryPath(), {"exec"}};

    if (interactive)
        dockerCmd.addArg("-i");

    if (withPty)
        dockerCmd.addArg("-t");

    QString prologue;
    if (env) {
        const EnvironmentItems changes = q->environmentChanges(*env);
        if (env->isComplete()) {
            // "docker exec" skips the image's entry point, so pass everything.
            env->forEachEntry([&](const QString &key, const QString &value, bool enabled) {
                if (enabled) {
                    dockerCmd.addArg("-e");
                    dockerCmd.addArg(key + "=" + env->expandVariables(value));
                }
            });
        } else {
            for (const EnvironmentItem &item : changes) {
                if (item.operation == EnvironmentItem::SetEnabled)
                    dockerCmd.addArgs({"-e", item.name + "=" + item.value});
            }
        }
        prologue = IDevice::unsetScript(changes) + IDevice::listChangesScript(changes);
    }

    if (workDir && !workDir->isEmpty())
        dockerCmd.addArgs({"-w", q->rootPath().withNewMappedPath(*workDir).nativePath()});

    dockerCmd.addArg(containerId);

    dockerCmd.addArgs({"/bin/sh", "-c"});

    CommandLine exec("exec");
    exec.addCommandLineAsArgs(cmd, CommandLine::Raw);

    CommandLine script = exec;
    if (withMarker) {
        auto osAndArch = osTypeAndArch();
        if (!osAndArch)
            return make_unexpected(osAndArch.error());

        // Check the executable for existence.
        CommandLine testType({"type", {}});
        testType.addArg(cmd.executable().path(), osAndArch->first);
        testType.addArgs(">/dev/null", CommandLine::Raw);

        // Send PID only if existence was confirmed, so we can correctly notify
        // a failed start.
        CommandLine echo("echo");
        echo.addArgs(markerTemplate.arg("$$"), CommandLine::Raw);
        echo.addCommandLineWithAnd(exec);

        testType.addCommandLineWithAnd(echo);

        script = testType;
    }

    QString combined = prologue;
    ProcessArgs::addArg(&combined, script.executable().path());
    ProcessArgs::addArgs(&combined, script.arguments());
    dockerCmd.addArg(combined);

    return dockerCmd;
}

void DockerDevicePrivate::stopCurrentContainer()
{
    m_tunnels.clear();

    { // scope, so they are unlocked before setDeviceState
        auto fileAccess = m_fileAccess.writeLocked();
        fileAccess->reset();
        m_retryBridge = false;
        m_bridgeAttempts = 0;

        auto locked = m_deviceThread.writeLocked();
        locked->reset();
        m_tunnelPorts.clear();
    }

    q->setDeviceState(ProjectExplorer::IDevice::DeviceDisconnected);
}

bool DockerDevicePrivate::prepareForBuild(const Target *target)
{
    QTC_ASSERT(QThread::currentThread() == thread(), return false);

    return ensureReachable(target->project()->projectDirectory())
           && ensureReachable(target->activeBuildConfiguration()->buildDirectory());
}

static QString autoDetectedX11Display()
{
    const QString hostDisplay = hostX11Display();

    // A local display name refers to the host's X11 socket, which is mounted into the container,
    // so it applies verbatim. A host-qualified one would resolve inside the container instead.
    const bool isLocal = hostDisplay.startsWith(':') || hostDisplay.startsWith("unix:");
    if (HostOsInfo::isLinuxHost() && (hostDisplay.isEmpty() || isLocal))
        return hostDisplay.isEmpty() ? QString(":0") : hostDisplay;

    // Otherwise the container has to reach the X server over TCP. Keep the display number, but
    // replace the host part, which is a socket path in the case of XQuartz.
    const qsizetype colon = hostDisplay.lastIndexOf(':');
    return "host.docker.internal:" + (colon == -1 ? QString("0") : hostDisplay.mid(colon + 1));
}

static QString escapeMountPath(const FilePath &fp)
{
    return mountPathFor(HostOsInfo::hostOs(), fp).replace('\"', "\"\"");
}

static QStringList toMountArg(const PathMapping &mi)
{
    QString escapedPath;
    QString escapedContainerPath;

    escapedPath = escapeMountPath(mi.hostPath);
    escapedContainerPath = escapeMountPath(mi.devicePath);

    const QString mountArg = QString(R"(type=bind,"source=%1","destination=%2")")
                                 .arg(escapedPath)
                                 .arg(escapedContainerPath);

    return QStringList{"--mount", mountArg};
}

Result<> validateMount(const PathMapping &mi)
{
    if (!mi.hostPath.isLocal()) {
        return make_unexpected(
            Tr::tr("The path \"%1\" is not local.").arg(mi.hostPath.toUserOutput()));
    }

    if (mi.hostPath.isEmpty() && mi.devicePath.isEmpty())
        return make_unexpected(Tr::tr("Both paths are empty."));

    if (mi.hostPath.isEmpty()) {
        return make_unexpected(Tr::tr("The local path is empty, the container path is \"%1\".")
                                   .arg(mi.devicePath.toUserOutput()));
    }

    if (mi.devicePath.isEmpty()) {
        return make_unexpected(Tr::tr("The container path is empty, the local path is \"%1\".")
                                   .arg(mi.hostPath.toUserOutput()));
    }

    if (!mi.hostPath.isAbsolutePath() || !mi.devicePath.isAbsolutePath()) {
        return make_unexpected(Tr::tr("The path \"%1\" or \"%2\" is not absolute.")
                                   .arg(mi.hostPath.toUserOutput(), mi.devicePath.toUserOutput()));
    }

    if (mi.devicePath.isRootPath()) {
        return make_unexpected(
            Tr::tr("The path \"%1\" is the root directory.").arg(mi.devicePath.toUserOutput()));
    }

    if (!mi.hostPath.exists()) {
        return make_unexpected(
            Tr::tr("The path \"%1\" does not exist.").arg(mi.hostPath.toUserOutput()));
    }

    return {};
}

Result<FilePath> DockerDevicePrivate::getCmdBridgePath() const
{
    auto osAndArch = osTypeAndArch();
    if (!osAndArch)
        return make_unexpected(osAndArch.error());
    return CmdBridge::Client::getCmdBridgePath(
        osAndArch->first, osAndArch->second, Core::ICore::libexecPath());
};

DockerDevicePrivate::CreateCommandLineParams DockerDevicePrivate::appliedParams() const
{
    CreateCommandLineParams p;
    p.x11Forwarding = q->enableX11Forwarding();
    p.x11Display = q->x11Display();
    p.useLocalUidGid = q->useLocalUidGid();
    p.network = q->network();
    p.mounts = mountPairs(q->mounts.value());
    p.mountCmdBridge = q->mountCmdBridge();
    p.keepEntryPoint = q->keepEntryPoint();
    p.enableLldbFlags = q->enableLldbFlags();
    p.extraArgs = q->extraArgs();
    p.repoTag = q->repoAndTag();
    return p;
}

DockerDevicePrivate::CreateCommandLineParams DockerDevicePrivate::volatileParams() const
{
    CreateCommandLineParams p;
    p.x11Forwarding = q->enableX11Forwarding.volatileValue();
    p.x11Display = q->x11Display.volatileValue();
    p.useLocalUidGid = q->useLocalUidGid.volatileValue();
    p.network = q->network.volatileValue();
    p.mounts = mountPairs(q->mounts.volatileValue());
    p.mountCmdBridge = q->mountCmdBridge.volatileValue();
    p.keepEntryPoint = q->keepEntryPoint.volatileValue();
    p.enableLldbFlags = q->enableLldbFlags.volatileValue();
    p.extraArgs = q->extraArgs.volatileValue();
    const QString r = q->repo.volatileValue();
    const QString t = q->tag.volatileValue();
    if (r == "<none>")
        p.repoTag = q->imageId.volatileValue();
    else if (t == "<none>")
        p.repoTag = r;
    else
        p.repoTag = r + ':' + t;
    return p;
}

QStringList DockerDevicePrivate::createMountArgs(const CreateCommandLineParams &p) const
{
    QStringList cmds;
    PathMappings mounts = p.mounts;

    if (p.mountCmdBridge) {
        const Result<FilePath> cmdBridgePath = getCmdBridgePath();
        QTC_CHECK_RESULT(cmdBridgePath);

        if (cmdBridgePath && cmdBridgePath->isSameDevice(m_containerSettings->binaryPath()))
            mounts.append({*cmdBridgePath, FilePath("/tmp/_qtc_cmdbridge")});
    }

    for (const PathMapping &mi : mounts) {
        if (validateMount(mi))
            cmds += toMountArg(mi);
    }

    return cmds;
}

bool DockerDevicePrivate::isImageAvailable() const
{
    Process proc;
    proc.setCommand(
        {m_containerSettings->binaryPath(),
         {"image", "list", q->repoAndTag(), "--format", "{{.Repository}}:{{.Tag}}"}});
    proc.runBlocking();
    if (proc.result() != ProcessResult::FinishedWithSuccess)
        return false;

    if (proc.stdOut().trimmed() == q->repoAndTag())
        return true;

    return false;
}

// Only an --add-host for the name is a mapping of it, in either of the flag's
// two spellings. A mere mention, in an environment variable or a search domain,
// is not, and must not take the mapping away.
static bool mapsHostInternalName(const QString &extraArgs, OsType osType)
{
    const QStringList args = ProcessArgs::splitArgs(extraArgs, osType);
    for (int i = 0; i < args.size(); ++i) {
        if (args.at(i).startsWith("--add-host=host.docker.internal:"))
            return true;
        if (args.at(i) == "--add-host" && i + 1 < args.size()
            && args.at(i + 1).startsWith("host.docker.internal:"))
            return true;
    }
    return false;
}

CommandLine DockerDevicePrivate::createCommandLine(const CreateCommandLineParams &p)
{
    CommandLine dockerCreate{m_containerSettings->binaryPath(), {"create", "-i", "--rm"}};

    if (p.x11Forwarding) {
        const QString display = p.x11Display.isEmpty() ? autoDetectedX11Display() : p.x11Display;
        dockerCreate.addArgs({"-e", QString("DISPLAY=%1").arg(display),
                              "-e", "XAUTHORITY=/.Xauthority"});
    }

#ifdef Q_OS_UNIX
    // no getuid() and getgid() on Windows.
    if (p.useLocalUidGid) {
        dockerCreate.addArgs({"-u", QString("%1:%2").arg(getuid()).arg(getgid())});
        dockerCreate.addArgs({"-e", QString("HOME=/tmp/qtc_home/%1").arg(getuid())});
    }
#endif

    if (!p.network.isEmpty()) {
        dockerCreate.addArg("--network");
        dockerCreate.addArg(p.network);
    }

    // Docker Desktop provides this name by itself, a plain Linux engine does not.
    // Podman always does, and refuses the mapping when it cannot determine the address.
    if (m_containerSettings->typeId() == ProjectExplorer::Constants::DOCKER_DEVICE_TYPE
        && !mapsHostInternalName(p.extraArgs, m_containerSettings->binaryPath().osType())) {
        dockerCreate.addArg("--add-host=host.docker.internal:host-gateway");
    }

    dockerCreate.addArgs(createMountArgs(p));

    if constexpr (HostOsInfo::isLinuxHost()) {
        if (p.x11Forwarding) {
            const FilePath x11Socket = FilePath::fromString("/tmp/.X11-unix");
            if (x11Socket.exists()) {
                dockerCreate.addArgs(
                    {"--mount",
                     R"(type=bind,"source=/tmp/.X11-unix","destination=/tmp/.X11-unix",readonly)"});
            }

            const Environment sysEnv = Environment::systemEnvironment();
            const QString xauth = sysEnv.value("XAUTHORITY");
            const QString xauthPath = xauth.isEmpty() ? sysEnv.value("HOME") + "/.Xauthority"
                                                      : xauth;
            const FilePath hostXauth = FilePath::fromUserInput(xauthPath);
            if (hostXauth.exists()) {
                const QString mountArg =
                    QString(R"(type=bind,"source=%1","destination=/.Xauthority",readonly)")
                        .arg(escapeMountPath(hostXauth));
                dockerCreate.addArgs({"--mount", mountArg});
            }
        }
    }

    dockerCreate.addArgs(q->portMappings.createArguments());

    for (const int port : p.publishedPorts)
        dockerCreate.addArgs({"-p", QString("127.0.0.1:%1:%1/tcp").arg(port)});

    if (!p.keepEntryPoint)
        dockerCreate.addArgs({"--entrypoint", "/bin/sh"});

    if (p.enableLldbFlags)
        dockerCreate.addArgs({"--cap-add=SYS_PTRACE", "--security-opt", "seccomp=unconfined"});

    dockerCreate.addArgs(p.extraArgs, CommandLine::Raw);

    dockerCreate.addArg(p.repoTag);

    return dockerCreate;
}

Result<QString> DockerDevicePrivate::updateContainerAccess()
{
    if (m_isShutdown)
        return make_unexpected(Tr::tr("Device is shut down."));
    if (DockerApi::isDockerDaemonAvailable(q->type(), false).value_or(false) == false) {
        return make_unexpected(
            //: %1 = Docker / Podman
            Tr::tr("The %1 system is not reachable.").arg(m_containerSettings->displayType()));
    }
    if (!DockerApi::instance(q->type())->imageExists(q->repoAndTag()))
        return make_unexpected(
            Tr::tr("%1 image \"%2\" not found.")
                .arg(m_containerSettings->displayType(), q->repoAndTag()));

    auto lockedThread = m_deviceThread.writeLocked();
    if (*lockedThread)
        return (*lockedThread)->containerId();

    CreateCommandLineParams params = appliedParams();

    // The tools reach the container through 127.0.0.1. Either the ports are
    // published with the container, or each is tunneled through the command
    // bridge once that is running, which needs no help from the container.
    // The ports offered are those that are usable on the host.
    const QSet<int> usedPorts = q->portMappings.usedPorts();
    // With "host" networking on a Linux host, the container already shares this
    // machine's ports, and a tunnel would take the port from the application.
    const bool sharesHostPorts = params.network == "host" && HostOsInfo::isLinuxHost();
    const bool tunnel = q->tunnelPorts() && !sharesHostPorts && getCmdBridgePath();
    const bool isPublishable = tunnel
                               || (params.network != "host" && params.network != "none");
    QList<int> ports;
    PortList freePortRange;
    for (int port = 10002; isPublishable && port <= 10099 && ports.size() < 10; ++port) {
        QTcpServer probe;
        if (usedPorts.contains(port) || !probe.listen(QHostAddress::LocalHost, port))
            continue;
        ports.append(port);
        freePortRange.addRange(Port(port), Port(port));
    }
    if (tunnel) {
        m_tunnelPorts = ports;
    } else {
        params.publishedPorts = ports;
    }
    if (!isPublishable)
        freePortRange.addRange(Port(10002), Port(10099));
    else if (ports.isEmpty())
        qCWarning(dockerDeviceLog) << "No free host port for QML debugging found.";
    q->setFreePorts(freePortRange);

    DockerContainerThread::Init init;
    init.dockerBinaryPath = m_containerSettings->binaryPath();
    init.createContainerCmd = createCommandLine(params);

    auto result = DockerContainerThread::create(init);

    if (!result)
        return make_unexpected(result.error());

    lockedThread->reset(result->release());
    const QString containerId = (*lockedThread)->containerId();

    return containerId;
}

// Factory

class DockerImageItem final : public TreeItem
{
public:
    DockerImageItem() {}

    QVariant data(int column, int role) const final
    {
        switch (column) {
        case 0:
            if (role == Qt::DisplayRole)
                return repo;
            break;
        case 1:
            if (role == Qt::DisplayRole)
                return tag;
            break;
        case 2:
            if (role == Qt::DisplayRole)
                return imageId;
            break;
        case 3:
            if (role == Qt::DisplayRole)
                return size;
            break;
        }

        return QVariant();
    }

    QString repo;
    QString tag;
    QString imageId;
    QString size;
};

class DockerDeviceSetupWizard final : public QDialog
{
public:
    explicit DockerDeviceSetupWizard(ContainerToolSettings *settings)
        : QDialog(ICore::dialogParent())
        , m_settings(settings)
    {
        setWindowTitle(Tr::tr("%1 Image Selection").arg(settings->displayType()));
        resize(800, 600);

        m_model.setHeader({"Repository", "Tag", "Image", "Size"});

        m_view = new TreeView;
        QCheckBox *showUnnamedContainers = new QCheckBox(Tr::tr("Show unnamed images"));
        QLabel *statusLabel = new QLabel();
        statusLabel->setText(Tr::tr("Loading ..."));
        statusLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        statusLabel->setAlignment(Qt::AlignCenter);

        m_proxyModel = new SortFilterModel(this);

        m_proxyModel->setFilterRowFunction(
            [showUnnamedContainers, this](int source_row, const QModelIndex &parent) {
                if (showUnnamedContainers->isChecked())
                    return true;

                return m_model.index(source_row, 0, parent).data(Qt::DisplayRole) != "<none>";
            });

        connect(showUnnamedContainers, &QCheckBox::toggled, this, [this] {
            m_proxyModel->invalidate();
            updateSelection();
        });

        m_proxyModel->setSourceModel(&m_model);

        m_view->setModel(m_proxyModel);
        m_view->setEnabled(false);
        m_view->header()->setStretchLastSection(true);
        m_view->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_view->setSelectionMode(QAbstractItemView::SingleSelection);
        m_view->setSortingEnabled(true);
        m_view->sortByColumn(0, Qt::AscendingOrder);
        m_view->setEnabled(false);

        connect(m_view, &QAbstractItemView::doubleClicked, this, &QDialog::accept);

        m_log = new QTextBrowser;
        if (!dockerDeviceLog().isDebugEnabled())
            m_log->setVisible(false);

        const QString fail
            = settings->displayType() + QString{": "} + Tr::tr("The process failed to start.");
        auto errorLabel = new InfoLabel(fail, InfoLabelType::Error, this);
        errorLabel->setVisible(false);

        m_inUseLabel = new InfoLabel({}, InfoLabelType::Warning, this);
        m_inUseLabel->setWordWrap(true);
        m_inUseLabel->setVisible(false);

        m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);

        using namespace Layouting;

        // clang-format off
        Column {
            Stack {
                statusLabel,
                m_view,
            },
            m_inUseLabel,
            m_log,
            errorLabel,
            Row{showUnnamedContainers, m_buttons},
        }.attachTo(this);
        // clang-format on
        connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        m_buttons->button(QDialogButtonBox::Ok)->setEnabled(false);

        CommandLine cmd{settings->binaryPath(),
                        {"images", "--format", "{{.ID}}\\t{{.Repository}}\\t{{.Tag}}\\t{{.Size}}"}};
        m_log->append(Tr::tr("Running \"%1\"").arg(cmd.toUserOutput()) + "\n");

        m_process = new Process(this);
        m_process->setCommand(cmd);

        connect(m_process, &Process::readyReadStandardOutput, this, [this] {
            const QString out = m_process->readAllStandardOutput().trimmed();
            m_log->append(out);
            for (const QString &line : out.split('\n')) {
                const QStringList parts = line.trimmed().split('\t');
                if (parts.size() != 4) {
                    m_log->append(Tr::tr("Unexpected result: %1").arg(line) + '\n');
                    continue;
                }
                auto item = new DockerImageItem;
                item->imageId = parts.at(0);
                item->repo = parts.at(1);
                item->tag = parts.at(2);
                item->size = parts.at(3);
                m_model.rootItem()->appendChild(item);
            }
            m_log->append(Tr::tr("Done."));
        });

        connect(m_process, &Process::readyReadStandardError, this, [this] {
            const QString out = Tr::tr("Error: %1").arg(m_process->cleanedStdErr());
            m_log->append(Tr::tr("Error: %1").arg(out));
        });

        connect(m_process, &Process::done, errorLabel, [errorLabel, this, statusLabel] {
            delete statusLabel;
            if (m_process->result() == ProcessResult::FinishedWithSuccess)
                m_view->setEnabled(true);
            else
                errorLabel->setVisible(true);
        });

        connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged,
                this, &DockerDeviceSetupWizard::updateSelection);

        m_process->start();
    }

    DockerImageItem *selectedItem() const
    {
        const QModelIndexList selectedRows = m_view->selectionModel()->selectedRows();
        if (selectedRows.size() != 1)
            return nullptr;
        return m_model.itemForIndex(m_proxyModel->mapToSource(selectedRows.front()));
    }

    void updateSelection()
    {
        const DockerImageItem *item = selectedItem();
        m_buttons->button(QDialogButtonBox::Ok)->setEnabled(item);
        const QString user = deviceUsingImage(item);
        m_inUseLabel->setText(Tr::tr("Device \"%1\" already uses this image. Adding "
                                     "another device for it detects the same tools again.").arg(user));
        m_inUseLabel->setVisible(!user.isEmpty());
    }

    QString deviceUsingImage(const DockerImageItem *item) const
    {
        if (!item)
            return {};
        const QString repoAndTag = repoAndTagFor(item->repo, item->tag, item->imageId);
        QString name;
        DeviceManager::forEachDevice([&](const IDeviceConstPtr &dev) {
            if (!name.isEmpty() || dev->type() != m_settings->typeId())
                return;
            const auto device = std::dynamic_pointer_cast<const DockerDevice>(dev);
            if (device && device->repoAndTag() == repoAndTag)
                name = device->displayName();
        });
        return name;
    }

    using DockerDevicePtr = DockerDevice::Ptr; // trick lupdate, QTBUG-140636
    DockerDevicePtr createDevice() const
    {
        DockerImageItem *item = selectedItem();
        QTC_ASSERT(item, return {});

        DockerDevicePtr device = DockerDevice::create(m_settings);
        device->repo.setValue(item->repo);
        device->tag.setValue(item->tag);
        device->imageId.setValue(item->imageId);
        device->setDefaultDisplayName(
            Tr::tr("%1 Image \"%2\" (%3)")
                .arg(m_settings->displayType(), device->repoAndTag(), device->imageId.value()));

        if (const auto env = device->d->fetchEnvironment(); !env)
            qCWarning(dockerDeviceLog) << "Failed to fetch environment:" << env.error();
        else
            device->environment.setRemoteEnvironment(*env);

        return device;
    }

public:
    ContainerToolSettings *m_settings = nullptr;
    TreeModel<DockerImageItem> m_model;
    TreeView *m_view = nullptr;
    SortFilterModel *m_proxyModel = nullptr;
    QTextBrowser *m_log = nullptr;
    InfoLabel *m_inUseLabel = nullptr;
    QDialogButtonBox *m_buttons;

    Process *m_process = nullptr;
};

// Factory

DockerDeviceFactory::DockerDeviceFactory(ContainerToolSettings *settings)
    : IDeviceFactory(settings->typeId())
    , m_settings(settings)
{
    setDisplayName(Tr::tr("%1 Device").arg(settings->displayType()));
    setCombinedIcon(":/docker/images/dockerdevicesmall.png",
                    ":/docker/images/dockerdevice.png");
    setCreator([this] {
        DockerDeviceSetupWizard wizard(m_settings);
        if (wizard.exec() != QDialog::Accepted)
            return IDevice::Ptr();
        DockerDevice::Ptr device = wizard.createDevice();
        m_existingDevices.writeLocked()->push_back(device);
        return std::static_pointer_cast<IDevice>(device);
    });
    setConstructionFunction([this] {
        auto device = DockerDevice::create(m_settings);
        m_existingDevices.writeLocked()->push_back(device);
        return device;
    });
    setExecutionTypeId(ProjectExplorer::Constants::STDPROCESS_EXECUTION_TYPE_ID);
}

void DockerDeviceFactory::shutdownExistingDevices()
{
    m_existingDevices.read([](const std::vector<std::weak_ptr<DockerDevice>> &devices) {
        for (const std::weak_ptr<DockerDevice> &weakDevice : devices) {
            if (std::shared_ptr<DockerDevice> device = weakDevice.lock())
                device->shutdown();
        }
    });
}

Result<QPair<OsType, OsArch>> DockerDevicePrivate::osTypeAndArch() const
{
    Process proc;
    proc.setCommand(
        {m_containerSettings->binaryPath(),
         {"image", "inspect", q->repoAndTag(), "--format", "{{.Os}}\t{{.Architecture}}"}});
    proc.runBlocking();
    if (proc.result() != ProcessResult::FinishedWithSuccess)
        return make_unexpected(Tr::tr("Failed to inspect image: %1").arg(proc.verboseExitMessage()));

    const QString out = proc.cleanedStdOut().trimmed();
    const QStringList parts = out.split('\t');
    if (parts.size() != 2)
        return make_unexpected(Tr::tr("Could not parse image inspect output: %1").arg(out));

    auto os = osTypeFromString(parts.at(0));
    auto arch = osArchFromString(parts.at(1));
    if (!os)
        return make_unexpected(os.error());
    if (!arch)
        return make_unexpected(arch.error());

    return qMakePair(*os, *arch);
}

void DockerDevicePrivate::shutdown()
{
    m_isShutdown = true;
    stopCurrentContainer();
}

Result<FilePath> DockerDevicePrivate::localSource(const FilePath &other) const
{
    return hostPathFor(mountPairs(q->mounts.value()), HostOsInfo::hostOs(), other);
}

Result<> DockerDevicePrivate::ensureReachable(const FilePath &other)
{
    if (other.isSameDevice(q->rootPath()))
        return ResultOk;

    if (!other.isLocal()) {
        return ResultError(
            Tr::tr("Cannot reach \"%1\" from \"%2\".").arg(other.toUserOutput()).arg(q->displayName()));
    }

    if (isMappedHostPath(mountPairs(q->mounts.value()), other))
        return ResultOk;

    return ResultError(
        Tr::tr("The path \"%1\" is not mounted in the Docker device \"%2\".")
            .arg(other.toUserOutput())
            .arg(q->displayName()));
}

class PortMapping : public AspectContainer
{
public:
    PortMapping();

    StringAspect ip{this};
    IntegerAspect hostPort{this};
    IntegerAspect containerPort{this};
    SelectionAspect protocol{this};
};

PortMapping::PortMapping()
{
    ip.setSettingsKey("HostIp");
    ip.setDefaultValue("0.0.0.0");
    ip.setToolTip(Tr::tr("Host IP address."));
    ip.setLabelText(Tr::tr("Host IP:"));
    ip.setDisplayStyle(StringAspect::LineEditDisplay);

    hostPort.setSettingsKey("HostPort");
    hostPort.setToolTip(Tr::tr("Host port number."));
    hostPort.setRange(1, 65535);
    hostPort.setDefaultValue(8080);
    hostPort.setLabelText(Tr::tr("Host port:"));

    containerPort.setSettingsKey("ContainerPort");
    containerPort.setToolTip(Tr::tr("Container port number."));
    containerPort.setRange(1, 65535);
    containerPort.setDefaultValue(8080);
    containerPort.setLabelText(Tr::tr("Container port:"));

    protocol.setSettingsKey("Protocol");
    protocol.setToolTip(Tr::tr("Protocol to use."));
    protocol.addOption("tcp", "TCP");
    protocol.addOption("udp", "UDP");
    protocol.setDefaultValue("tcp");
    protocol.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);
    protocol.setLabelText(Tr::tr("Protocol:"));

    setLayouter([this] {
        using namespace Layouting;
        return Row{ip, hostPort, containerPort, protocol};
    });
}

PortMappings::PortMappings(AspectContainer *container)
    : AspectList(container)
{
    setCreateItemFunction([this]() {
        auto mapping = std::make_unique<PortMapping>();
        connect(mapping.get(), &PortMapping::changed, this, &AspectContainer::changed);
        return mapping;
    });
    setLabelText(Tr::tr("Port mappings:"));
}

QStringList PortMappings::createArguments() const
{
    QStringList cmds;

    forEachItem([&cmds](const std::shared_ptr<PortMapping> &portMapping) {
        if (portMapping->ip().isEmpty()) {
            cmds
                += {"-p",
                    QString("%1:%2/%3")
                        .arg(portMapping->hostPort())
                        .arg(portMapping->containerPort())
                        .arg(portMapping->protocol.stringValue())};
            return;
        }
        cmds
            += {"-p",
                QString("%1:%2:%3/%4")
                    .arg(portMapping->ip())
                    .arg(portMapping->hostPort())
                    .arg(portMapping->containerPort())
                    .arg(portMapping->protocol.stringValue())};
    });

    return cmds;
}

QSet<int> PortMappings::usedPorts() const
{
    QSet<int> ports;
    forEachItem([&ports](const std::shared_ptr<PortMapping> &portMapping) {
        ports.insert(portMapping->hostPort());
        ports.insert(portMapping->containerPort());
    });
    return ports;
}

} // namespace Internal

// Used for "docker run"
QString DockerDevice::repoAndTag() const
{
    return Internal::repoAndTagFor(repo(), tag(), imageId());
}

QString DockerDevice::repoAndTagEncoded() const
{
    return repoAndTag().replace(':', '.');
}

FilePath DockerDevice::rootPath() const
{
    return FilePath::fromParts(d->m_containerSettings->scheme(), repoAndTagEncoded(), u"/");
}

CommandLine DockerDevice::createCommandLine() const
{
    return d->createCommandLine(d->appliedParams());
}

CommandLine DockerDevice::createCommandLineForDisplay() const
{
    return d->createCommandLine(d->volatileParams());
}

IDeviceWidget *DockerDevice::createWidget()
{
    return new DockerDeviceWidget(shared_from_this());
}

Tasks DockerDevice::validate() const
{
    return d->validateMounts();
}

DockerDevice::DockerDevice(ContainerToolSettings *settings)
    : d(new DockerDevicePrivate(this, settings))
{
    imageId.setSettingsKey(DockerDeviceDataImageIdKey);
    imageId.setLabelText(Tr::tr("Image ID:"));
    imageId.setReadOnly(true);

    repo.setSettingsKey(DockerDeviceDataRepoKey);
    repo.setLabelText(Tr::tr("Repository:"));
    repo.setReadOnly(true);

    tag.setSettingsKey(DockerDeviceDataTagKey);
    tag.setLabelText(Tr::tr("Tag:"));
    tag.setReadOnly(true);

    this->addOnChanged(this, [this]() { d->updateHandlesFileCache(); });

    environment.setSettingsKey(DockerDeviceEnvironment);
    environment.setLabelText(Tr::tr("Container environment:"));
    connect(&environment, &DockerDeviceEnvironmentAspect::fetchRequested, this, [this] {
        const Result<Environment> result = d->fetchEnvironment();
        if (!result) {
            QMessageBox::warning(ICore::dialogParent(), Tr::tr("Error"), result.error());
            return;
        }
        environment.setRemoteEnvironment(*result);
    });

    useLocalUidGid.setSettingsKey(DockerDeviceUseOutsideUser);
    useLocalUidGid.setLabelText(Tr::tr("Run as outside user:"));
    useLocalUidGid.setDefaultValue(true);
    useLocalUidGid.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);

    keepEntryPoint.setSettingsKey(DockerDeviceKeepEntryPoint);
    keepEntryPoint.setLabelText(Tr::tr("Do not modify entry point:"));
    keepEntryPoint.setDefaultValue(false);
    keepEntryPoint.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);

    enableLldbFlags.setSettingsKey(DockerDeviceEnableLldbFlags);
    enableLldbFlags.setLabelText(Tr::tr("Enable ptrace-based debugging:"));
    enableLldbFlags.setToolTip(Tr::tr("Needed for gdb and lldb to attach to processes."));
    enableLldbFlags.setDefaultValue(true);
    enableLldbFlags.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);

    mounts.setSettingsKey(DockerDeviceMappedPaths);
    mounts.setLabelText(Tr::tr("Paths to mount:"));
    mounts.setDefaultValue({"%{Config:DefaultProjectDirectory:NativeFilePath}"});
    mounts.setToolTip(
        Tr::tr("Host directories to mount into the container, one per line. A plain path is "
               "mounted at the same place inside the container. To mount it elsewhere, append "
               "the path in the container, as in \"%1\".")
            .arg(HostOsInfo::isWindowsHost() ? QString("C:\\src:/work")
                                             : QString("/home/user/src:/work")));
    mounts.setPlaceHolderText(Tr::tr("Host directories to mount into the container."));
    mounts.addOnChanged(DeviceManager::instance(), [this] {
        DeviceManager::instance()->deviceUpdated(id());
        d->stopCurrentContainer();
    });

    extraArgs.setSettingsKey(DockerDeviceExtraArgs);
    extraArgs.setLabelText(Tr::tr("Extra arguments:"));
    extraArgs.setToolTip(Tr::tr("Extra arguments to pass to docker create."));
    extraArgs.setDisplayStyle(StringAspect::LineEditDisplay);

    network.setSettingsKey("Network");
    network.setLabelText(Tr::tr("Network:"));
    network.setDefaultValue("bridge");
    network.setComboBoxEditable(false);
    network.setFillCallback([settings](const StringSelectionAspect::ResultCallback &cb) {
        DockerApi *api = DockerApi::instance(settings->typeId());
        if (!api)
            return;
        auto networks = api->networks();

        if (networks) {
            auto items = transform(*networks, [](const Network &network) {
                QStandardItem *item = new QStandardItem(network.name);
                item->setData(network.name);
                item->setToolTip(network.toString());
                return item;
            });
            cb(items);
        } else {
            QStandardItem *errorItem = new QStandardItem(
                networks.error().mid(0, networks.error().indexOf('\n')));
            errorItem->setToolTip(networks.error());
            cb({errorItem});
        }
    });

    DockerApi *api = DockerApi::instance(settings->typeId());
    if (api) {
        connect(api, &DockerApi::dockerDaemonAvailableChanged,
                &network, &StringSelectionAspect::refill);

        connect(api, &DockerApi::networksChanged,
                &network, &StringSelectionAspect::refill);
    }

    allowEmptyCommand.setValue(true);

    portMappings.setSettingsKey("Ports");

    mountCmdBridge.setSettingsKey("MountCmdBridge");
    mountCmdBridge.setLabelText(Tr::tr("Mount Command Bridge:"));
    mountCmdBridge.setDefaultValue(true);
    mountCmdBridge.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);
    mountCmdBridge.setToolTip(
        Tr::tr("The Command Bridge facilitates communication between Qt Creator and the running "
               "Container. It is mounted into the Container by default. If your Docker server does "
               "not have access to the folder where Qt Creator is installed this can fail. In that "
               "case you can disable this option for a slower workaround."));

    tunnelPorts.setSettingsKey("TunnelPorts");
    tunnelPorts.setLabelText(Tr::tr("Tunnel debugging ports:"));
    tunnelPorts.setDefaultValue(false);
    tunnelPorts.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);
    tunnelPorts.setToolTip(
        Tr::tr("Reach the ports used for QML debugging and profiling through the Command Bridge "
               "instead of publishing them with the Container. This works without a free host "
               "port mapping, with a remote Docker server and with any network mode, but is "
               "somewhat slower. Requires the Command Bridge. Without a Command Bridge "
               "for the image, ports are published; if it is there but cannot be started, no "
               "ports are available for debugging. "
               "Not used with the \"host\" network on a Linux host, where the Container "
               "shares the ports of this machine."));

    enableX11Forwarding.setSettingsKey("EnableX11Forwarding");
    enableX11Forwarding.setLabelText(Tr::tr("Enable X11 forwarding:"));
    enableX11Forwarding.setDefaultValue(true);
    enableX11Forwarding.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);
    enableX11Forwarding.setToolTip(
        Tr::tr("Mounts the X11 socket and Xauthority file into the container so that "
               "graphical applications can display on the host. Disable to reduce "
               "noise on the command line when X11 is not needed."));

    x11Display.setSettingsKey("X11Display");
    x11Display.setLabelText(Tr::tr("X11 display:"));
    x11Display.setDisplayStyle(StringAspect::LineEditDisplay);
    x11Display.setEnabler(&enableX11Forwarding);
    x11Display.setPlaceHolderText(Internal::autoDetectedX11Display());
    x11Display.setToolTip(
        Tr::tr("The DISPLAY value to set inside the container. Leave empty to derive it "
               "from the host's DISPLAY environment variable."));

    setDisplayType(settings->displayType());
    setOsType(OsTypeLinux);
    setupId(IDevice::ManuallyAdded);
    setType(settings->typeId());
    setMachineType(IDevice::Hardware);
    offerKitCreation();

    setFileAccessFactory([this]() -> DeviceFileAccessPtr {
        if (DeviceFileAccessPtr fileAccess = d->cachedFileAccess())
            return fileAccess;

        if (DeviceFileAccessPtr fileAccess = d->createFileAccess()) {
            setDeviceState(ProjectExplorer::IDevice::DeviceReadyToUse);
            FSEngine::invalidateFileInfoCache();
            return fileAccess;
        }
        return nullptr;
    });

    setOpenTerminal([this](const Environment &env, const FilePath &workingDir, const Continuation<> &cont) {
        Result<QString> result = d->updateContainerAccess();

        if (!result) {
            cont(ResultError(result.error()));
            return;
        }

        Result<FilePath> shell = Terminal::defaultShellForDevice(rootPath());
        if (!shell) {
            cont(ResultError(shell.error()));
            return;
        }

        Process proc;
        proc.setTerminalMode(TerminalMode::Detached);
        proc.setEnvironment(env);
        proc.setWorkingDirectory(workingDir);
        proc.setCommand(CommandLine{*shell});
        proc.start();

        cont(ResultOk);
    });

    addDeviceAction(
        {Tr::tr("Open Shell in Container"), [](const IDevice::Ptr &device) {
             Result<Environment> env = device->systemEnvironmentWithError();
             if (!env) {
                 QMessageBox::warning(ICore::dialogParent(), Tr::tr("Error"), env.error());
                 return;
             }
             device->openTerminal(
                *env,
                FilePath(),
                Continuation<>(dialogParent(), [](const Result<> &result) {
                     if (!result)
                         QMessageBox::warning(dialogParent(), Tr::tr("Error"), result.error());
                })
             );
         }});
}

DockerDevice::~DockerDevice()
{
    delete d;
}

void DockerDevice::shutdown()
{
    d->shutdown();
}

Result<> DockerDevice::updateContainerAccess() const
{
    Result<QString> result = d->updateContainerAccess();
    return result ? ResultOk : ResultError(result.error());
}

void DockerDevice::fromMap(const Store &map)
{
    ProjectExplorer::IDevice::fromMap(map);

    if (!environment.isRemoteEnvironmentSet()) {
        // Old devices may not have the environment stored yet
        if (const Result<Environment> env = d->fetchEnvironment(); !env)
            qCWarning(dockerDeviceLog) << "Failed to fetch environment:" << env.error();
        else {
            qCDebug(dockerDeviceLog) << "Setting environment for device:" << env->toStringList();
            environment.setRemoteEnvironment(*env);
        }
    }

    // This is the only place where we can correctly set the default name.
    // Only here do we know the image id and the repo reliably, no matter
    // where or how we were created.
    if (displayName() == defaultDisplayName()) {
        setDefaultDisplayName(
            Tr::tr("%1 Image \"%2\" (%3)")
                .arg(d->m_containerSettings->displayType(), repoAndTag(), imageId.value()));
    }

    d->updateHandlesFileCache();
}

void DockerDevice::toMap(Store &map) const
{
    IDevice::toMap(map);
}

ProcessInterface *DockerDevice::createProcessInterface() const
{
    return makeProcessInterface(shared_from_this(), d);
}

DeviceTester *DockerDevice::createDeviceTester()
{
    return nullptr;
}

Result<> DockerDevice::handlesFile(const FilePath &filePath) const
{
    const bool isOurScheme = filePath.scheme() == d->m_containerSettings->scheme();

    auto handlesFileDataCache = d->m_handlesFileCache.readLocked();

    if (isOurScheme && filePath.host() == handlesFileDataCache->imageId)
        return ResultOk;

    if (isOurScheme && filePath.host() == handlesFileDataCache->repoAndTagEncoded)
        return ResultOk;

    if (isOurScheme && filePath.host() == handlesFileDataCache->repoAndTag)
        return ResultOk;

    return IDevice::handlesFile(filePath);
}

Result<> DockerDevice::ensureReachable(const FilePath &other) const
{
    if (other.isEmpty())
        return ResultError(Tr::tr("Path is empty."));

    if (other.isSameDevice(rootPath()))
        return ResultOk;

    if (!other.isLocal())
        return ResultError(Tr::tr("Cannot reach remote path \"%1\".").arg(other.toUserOutput()));

    if (other.isDir())
        return d->ensureReachable(other);
    return d->ensureReachable(other.parentDir());
}

Result<FilePath> DockerDevice::localSource(const FilePath &other) const
{
    return d->localSource(other);
}

FilePath DockerDevice::configuredDevicePath(const FilePath &localPath) const
{
    if (!localPath.isLocal())
        return {};
    return rootPath().withNewPath(
        containerPathFor(d->mountPairs(mounts.value()), HostOsInfo::hostOs(), localPath.path()));
}

Result<Environment> DockerDevice::systemEnvironmentWithError() const
{
    if (environment.isRemoteEnvironmentSet())
        return environment();

    return make_unexpected(Tr::tr("Environment could not be captured."));
}

Result<Environment> DockerDevice::systemEnvironmentIfKnown() const
{
    return systemEnvironmentWithError();
}

// The device's own changes are passed explicitly, not inherited.
Result<Environment> DockerDevice::inheritedEnvironmentIfKnown() const
{
    if (const std::optional<Environment> env = environment.remoteEnvironment())
        return *env;
    return make_unexpected(Tr::tr("Environment could not be captured."));
}

QtTaskTree::ExecutableItem DockerDevice::connectRecipe(const ToolDetectionLogger &logger)
{
    return QtTaskTree::QSyncTask([this, weakSelf = weak_from_this(), logger] {
        if (!weakSelf.lock())
            return false;
        const Result<> containerAccess = updateContainerAccess();
        if (!containerAccess && logger) {
            logger.logTopLevel(Tr::tr("Failed to start container."));
            logger.logItem(containerAccess.error());
        }
        return bool(containerAccess);
    });
}

bool DockerDevice::prepareForBuild(const Target *target)
{
    return d->prepareForBuild(target);
}

bool DockerDevice::supportsQtTargetDeviceType(const QSet<Id> &targetDeviceTypes) const
{
    return targetDeviceTypes.contains(ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE)
           || IDevice::supportsQtTargetDeviceType(targetDeviceTypes);
}

Result<> DockerDevice::supportsBuildingProject(const FilePath &projectDir) const
{
    return handlesFile(projectDir).or_else([this, projectDir](const QString &) {
        return ensureReachable(projectDir);
    });
}

QString DockerDevice::deviceStateToString() const
{
    switch (deviceState()) {
    case IDevice::DeviceDisconnected: {
        DockerApi *api = DockerApi::instance(type());
        if (api && api->dockerDaemonAvailable(false).value_or(false) == false) {
            //: %1 = Docker / Podman
            return Tr::tr("The %1 system is not reachable.")
                .arg(d->m_containerSettings->displayType());
        }
        return Tr::tr("Ready (waiting for access to container...)");
    }
    default:
        return IDevice::deviceStateToString();
    }
}

QPixmap DockerDevice::deviceStateIcon() const
{
    switch (deviceState()) {
    case IDevice::DeviceDisconnected: {
        DockerApi *api = DockerApi::instance(type());
        if (api && api->dockerDaemonAvailable(false).value_or(false) == false)
            return ProjectExplorer::Icons::DEVICE_DISCONNECTED_INDICATOR.pixmap();
        return ProjectExplorer::Icons::DEVICE_CONNECTED_INDICATOR.pixmap();
    }
    default:
        return IDevice::deviceStateIcon();
    }
}

QUrl DockerDevice::toolControlChannel(const ControlChannelHint &) const
{
    QUrl url;
    url.setScheme(Utils::urlTcpScheme());
    url.setHost("127.0.0.1");
    return url;
}

QString DockerDevice::qmlDebugServerBindHost() const
{
    return "0.0.0.0";
}

ExecutableItem DockerDevice::signalOperationRecipeImpl(
    const SignalOperationData &data, const Storage<Result<>> &resultStorage) const
{
    Storage<qint64> pid;

    const auto onFindProcessSetup = [this, data](Async<Result<qint64>> &task) {
        task.setConcurrentCallData(
            [](QPromise<Result<qint64>> &promise, const FilePath &filePath, const FilePath &rootPath) {
                const Result<QList<ProcessInfo>> list = ProcessInfo::processInfoList(rootPath);
                if (!list) {
                    promise.addResult(ResultError(list.error()));
                    return;
                }

                for (const ProcessInfo &processInfo : *list) {
                    if (processInfo.commandLine == filePath.path()) {
                        promise.addResult(processInfo.processId);
                        return;
                    }
                }
                promise.addResult(ResultError(Tr::tr("Process not found.")));
            },
            data.filePath, rootPath());
    };

    const auto onFindProcessDone = [pid, resultStorage](const Async<Result<qint64>> &task) {
        const Result<qint64> result = task.result();
        if (!result) {
            *resultStorage = ResultError(result.error());
            return DoneResult::Error;
        }
        *pid = *result;
        return DoneResult::Success;
    };

    const auto onProcessSetup = [rootPath = rootPath(), pid, data](Process &process) {
        int signal = data.mode == SignalOperationMode::InterruptByPid ? 2 : 9;

        process.setCommand(
            {rootPath.withNewPath("kill"), {QString("-%1").arg(signal), QString::number(*pid)}});
    };

    const auto onProcessDone = [resultStorage](const Process &process, DoneWith result) {
        if (result == DoneWith::Error)
            *resultStorage = ResultError(process.exitMessage());
        else if (result == DoneWith::Cancel)
            *resultStorage = ResultError(Tr::tr("Signal operation canceled."));
    };

    // clang-format off
    return Group {
        pid,
        If ([data] { return data.mode == SignalOperationMode::KillByPath; }) >> Then {
            AsyncTask<Result<qint64>>(onFindProcessSetup, onFindProcessDone),
        } >> Else {
            QSyncTask([data, pid] { *pid = data.pid;})
        },
        ProcessTask(onProcessSetup, onProcessDone),
    };
    // clang-format on
}

} // namespace Docker
