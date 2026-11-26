// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "wsldevice.h"

#include "bridgeddeviceaccess.h"
#include "remotelinux_constants.h"
#include "wslapi.h"
#include "wslconstants.h"
#include "wsldevicewidget.h"
#include "wsltr.h"

#include <coreplugin/icore.h>

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevicefactory.h>
#include <projectexplorer/devicesupport/sshparameters.h>
#include <projectexplorer/projectexplorerconstants.h>

#include <client/bridgedfileaccess.h>
#include <client/cmdbridgeclient.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/commandline.h>
#include <utils/devicefileaccess.h>
#include <utils/environment.h>
#include <utils/fsengine/fsengine.h>
#include <utils/futuresynchronizer.h>
#include <utils/globaltasktree.h>
#include <utils/hostosinfo.h>
#include <utils/infolabel.h>
#include <utils/layoutbuilder.h>
#include <utils/osspecificaspects.h>
#include <utils/qtcassert.h>
#include <utils/shutdownguard.h>
#include <utils/synchronizedvalue.h>
#include <utils/url.h>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLoggingCategory>
#include <QPushButton>
#include <QThread>

#include <optional>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace Core;
using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Remote::Internal;
using namespace Utils;

namespace Wsl {
namespace Internal {

static Q_LOGGING_CATEGORY(wslDeviceLog, "qtc.wsl.device", QtWarningMsg);

const char WslDeviceWindowsDeviceKey[] = "WslDeviceWindowsDevice";
const char WslDeviceLauncherKey[] = "WslDeviceLauncher";
const char WslDeviceDistributionKey[] = "WslDeviceDistribution";
const char WslDeviceUserNameKey[] = "WslDeviceUserName";
const char WslDeviceMountRootKey[] = "WslDeviceMountRoot";
const char WslDeviceAppendWindowsPathKey[] = "WslDeviceAppendWindowsPath";

const char WslKnownDistributionsKey[] = "Wsl/KnownDistributions";

class WslDeviceFileAccess final : public CmdBridge::FileAccess
{
public:
    WslDeviceFileAccess(WslDevicePrivate *dev, const std::function<void()> &errorExitHandler)
        : CmdBridge::FileAccess(errorExitHandler)
        , m_dev(dev)
    {}

    QString mapToDevicePath(const FilePath &filePath) const final;

    WslDevicePrivate *m_dev = nullptr;
};

class WslFallbackFileAccess final : public BridgeFallbackFileAccess
{
public:
    WslFallbackFileAccess(WslDevicePrivate *dev, const FilePath &rootPath)
        : BridgeFallbackFileAccess(rootPath)
        , m_dev(dev)
    {}

    // Not the "env" UnixDeviceFileAccess would run, so that leaving the
    // Windows PATH out means the same with the bridge and without it.
    Result<Environment> deviceEnvironment() const final;

private:
    WslDevicePrivate *const m_dev;
};

class WslDevicePrivate final : public QObject
{
public:
    explicit WslDevicePrivate(WslDevice *parent)
        : q(parent)
    {
        QObject::connect(q, &WslDevice::applied, this, [this] { m_access.drop(); });

        DeviceManager *manager = DeviceManager::instance();
        const auto refreshFor = [this](Id id) {
            if (id == windowsDeviceId())
                refreshLauncher();
        };
        connect(manager, &DeviceManager::deviceAdded, this, refreshFor);
        connect(manager, &DeviceManager::deviceUpdated, this, refreshFor);
        connect(manager, &DeviceManager::deviceRemoved, this, refreshFor);
        // The Windows device may be restored after this one.
        connect(manager, &DeviceManager::devicesLoaded, this, [this] { refreshLauncher(); });
    }

    Result<CommandLine> withWslCmd(
        const QString &markerTemplate,
        const CommandLine &cmd,
        const std::optional<Environment> &env,
        const std::optional<FilePath> &workDir,
        bool withMarker) const;

    CommandLine launcherCommandLine(const QString &distribution, const QString &userName) const;

    Result<OsArch> osArch() const;
    Result<FilePath> cmdBridgePathInDistribution() const;
    Result<Environment> fetchEnvironment() const;

    QString distribution() const;
    QString mountRoot() const;

    FilePath launcherPath() const;
    Id windowsDeviceId() const { return m_launcher.readLocked()->windowsDeviceId; }
    bool onWindowsDevice() const { return windowsDeviceId().isValid(); }
    void refreshLauncher();

    WslDevice *const q;

private:
    void detectMountRootAsync() const;

    void dropStaleTranslations() const;

    struct MountRootDetection
    {
        QString root;
        int attemptsLeft = 3;
        bool detecting = false;

        void reset() { *this = {}; }
    };

    bool takeMountRootAnswer(MountRootDetection *detection, const Result<QString> &root) const;

    BridgedDeviceAccess::Hooks accessHooks();

    // The aspects expand macros without a lock, and DeviceManager::find()
    // takes none, so worker threads read this copy.
    struct Launcher
    {
        FilePath path;
        Id windowsDeviceId;
        std::weak_ptr<const IDevice> windowsDevice;
    };
    SynchronizedValue<Launcher> m_launcher;
    mutable SynchronizedValue<std::optional<OsArch>> m_osArch;
    mutable SynchronizedValue<MountRootDetection> m_detectedMountRoot;

public:
    // Last: it waits for the bring-ups, which use the members above.
    BridgedDeviceAccess m_access{&wslDeviceLog, accessHooks()};
};

QString WslDeviceFileAccess::mapToDevicePath(const FilePath &filePath) const
{
    return mappedHostPathToWslPath(
        m_dev->mountRoot(), m_dev->distribution(), m_dev->launcherPath(), filePath);
}

Result<Environment> WslFallbackFileAccess::deviceEnvironment() const
{
    return m_dev->fetchEnvironment();
}

static QString defaultWslDisplayName(
    const IDeviceConstPtr &windowsDevice, const QString &distribution)
{
    if (!windowsDevice)
        return Tr::tr("WSL (%1)").arg(distribution);
    return Tr::tr("WSL (%1 on %2)").arg(distribution, windowsDevice->displayName());
}

FilePath WslDevicePrivate::launcherPath() const
{
    const Launcher launcher = m_launcher.get();
    if (!launcher.windowsDeviceId.isValid())
        return launcher.path;

    const IDeviceConstPtr windowsDevice = launcher.windowsDevice.lock();
    if (!windowsDevice || launcher.path.isEmpty())
        return {};
    // Not rootPath(), which can wait for the environment of the device.
    return FilePath::fromParts(
        u"ssh", windowsDevice->sshParameters().userAtHostAndPort(), launcher.path.path());
}

void WslDevicePrivate::refreshLauncher()
{
    const Id windowsDeviceId = Id::fromString(q->windowsDevice());
    const IDeviceConstPtr windowsDevice = windowsDeviceId.isValid()
                                              ? DeviceManager::find(windowsDeviceId)
                                              : IDeviceConstPtr();
    *m_launcher.writeLocked() = {q->launcher(), windowsDeviceId, windowsDevice};

    if (!q->distribution().isEmpty() && q->displayName() == q->defaultDisplayName())
        q->setDefaultDisplayName(defaultWslDisplayName(windowsDevice, q->distribution()));
}

BridgedDeviceAccess::Hooks WslDevicePrivate::accessHooks()
{
    BridgedDeviceAccess::Hooks hooks;
    hooks.rootPath = [this] { return q->rootPath(); };
    hooks.bridgeEnvironment = [this] { return fetchEnvironment(); };
    hooks.bridgeInPlace = [this]() -> std::optional<Result<FilePath>> {
        // The bridge that comes with Qt Creator is on this host. Another
        // Windows machine does not see it.
        if (onWindowsDevice())
            return std::nullopt;
        return cmdBridgePathInDistribution();
    };
    hooks.createBridge = [this](const std::function<void()> &errorExitHandler) {
        return std::make_unique<WslDeviceFileAccess>(this, errorExitHandler);
    };
    hooks.createFallback = [this] {
        return std::make_shared<WslFallbackFileAccess>(this, q->rootPath());
    };
    hooks.resetCaches = [this] {
        m_osArch.writeLocked()->reset();
        m_detectedMountRoot.writeLocked()->reset();
    };
    hooks.dropped = [this] {
        q->invalidateSystemEnvironment();
        q->setDeviceState(IDevice::DeviceDisconnected);
    };
    return hooks;
}

QString WslDevicePrivate::distribution() const
{
    return q->distribution();
}

bool WslDevicePrivate::takeMountRootAnswer(
    MountRootDetection *detection, const Result<QString> &root) const
{
    const QString had = detection->root;
    detection->detecting = false;
    if (root) {
        detection->root = *root;
    } else {
        --detection->attemptsLeft;
        qCWarning(wslDeviceLog).noquote()
            << "Could not read the automount root of" << q->distribution() << ":" << root.error();
    }

    return detection->root != had && !detection->root.isEmpty()
           && detection->root != QString(defaultMountRoot);
}

QString WslDevicePrivate::mountRoot() const
{
    if (const QString configured = q->mountRoot(); !configured.isEmpty())
        return normalizeMountRoot(configured);

    auto detected = m_detectedMountRoot.writeLocked();
    if (!detected->root.isEmpty())
        return detected->root;

    if (detected->attemptsLeft <= 0)
        return defaultMountRoot;

    // Starting a distribution is a virtual machine boot, and on the main
    // thread waiting for one is that many seconds of frozen window.
    if (QThread::isMainThread()) {
        if (!detected->detecting) {
            detected->detecting = true;
            detected.unlock();
            detectMountRootAsync();
        }
        return defaultMountRoot;
    }

    // A timeout costs an attempt each, so a handful of file operations at
    // once would spend them all on the first cold start.
    if (detected->detecting)
        return defaultMountRoot;

    // Not with the lock held: the main thread takes the same one on the way
    // to every path translation, and would sit out the whole boot on it.
    detected->detecting = true;
    detected.unlock();
    const Result<QString> root = detectMountRoot(launcherPath(), q->distribution());

    auto answered = m_detectedMountRoot.writeLocked();
    const bool changed = takeMountRootAnswer(&*answered, root);
    const QString answer = answered->root.isEmpty() ? QString(defaultMountRoot) : answered->root;
    answered.unlock();

    if (changed) {
        QMetaObject::invokeMethod(q, [this] { dropStaleTranslations(); }, Qt::QueuedConnection);
    }

    return answer;
}

void WslDevicePrivate::detectMountRootAsync() const
{
    QFuture<Result<QString>> future = Utils::asyncRun(&detectMountRoot, launcherPath(),
                                                           q->distribution());
    future.then(q, [this](const Result<QString> &root) {
        auto detected = m_detectedMountRoot.writeLocked();
        const bool changed = takeMountRootAnswer(&*detected, root);
        detected.unlock();

        if (changed)
            dropStaleTranslations();
    });
    Utils::futureSynchronizer()->addFuture(future);
}

void WslDevicePrivate::dropStaleTranslations() const
{
    m_access.dropStale();
    FSEngine::invalidateFileInfoCache();
}

CommandLine WslDevicePrivate::launcherCommandLine(
    const QString &distribution, const QString &userName) const
{
    CommandLine cmd{launcherPath(), {"--distribution", distribution}};
    if (!userName.isEmpty())
        cmd.addArgs({"--user", userName});
    return cmd;
}

Result<CommandLine> WslDevicePrivate::withWslCmd(
    const QString &markerTemplate,
    const CommandLine &cmd,
    const std::optional<Environment> &env,
    const std::optional<FilePath> &workDir,
    bool withMarker) const
{
    const FilePath wslExe = launcherPath();
    if (wslExe.isEmpty()) {
        if (onWindowsDevice())
            return ResultError(Tr::tr("The Windows device of the distribution was not found."));
        return ResultError(Tr::tr("No wsl.exe was found."));
    }

    if (q->distribution().isEmpty())
        return ResultError(Tr::tr("The device names no WSL distribution."));

    const QString workingDirectory
        = workDir && !workDir->isEmpty() ? q->rootPath().withNewMappedPath(*workDir).path()
                                         : QString();

    return wslCommandLine(
        wslExe,
        q->distribution(),
        q->userName(),
        workingDirectory,
        cmd,
        env,
        withMarker ? markerTemplate : QString());
}

Result<OsArch> WslDevicePrivate::osArch() const
{
    if (const std::optional<OsArch> cached = *m_osArch.readLocked())
        return *cached;

    const Result<OsArch> arch = detectArchitecture(launcherPath(), q->distribution());
    if (arch)
        *m_osArch.writeLocked() = *arch;
    return arch;
}

Result<Environment> WslDevicePrivate::fetchEnvironment() const
{
    const Result<Environment> env = detectEnvironment(launcherPath(), q->distribution(),
                                                       q->userName());
    if (!env) {
        return ResultError(Tr::tr("Could not read the environment of \"%1\": %2")
                               .arg(q->distribution(), env.error()));
    }
    if (q->appendWindowsPath())
        return *env;
    return withoutWindowsPath(*env, mountRoot());
}

// WSL automounts the host's fixed drives and nothing else. Asking the
// distribution would start it, so the host is asked instead.
static bool isAutomountedDrive(QChar driveLetter)
{
#ifdef Q_OS_WIN
    const QString root = QString(driveLetter) + ":\\";
    return GetDriveTypeW(root.toStdWString().c_str()) == DRIVE_FIXED;
#else
    Q_UNUSED(driveLetter)
    return true;
#endif
}

// The drive types of another Windows machine are unknown here. All its
// drives count as automounted.
static QString reachableWslPath(
    const QString &mountRoot,
    const QString &distribution,
    const FilePath &launcher,
    const FilePath &hostPath)
{
    const QString path = hostPath.path();
    if (launcher.isLocal() && path.size() >= 2 && path.at(0).isLetter() && path.at(1) == ':'
        && !isAutomountedDrive(path.at(0))) {
        return {};
    }

    return hostPathToWslPath(mountRoot, distribution, launcher, hostPath);
}

Result<FilePath> WslDevicePrivate::cmdBridgePathInDistribution() const
{
    const Result<OsArch> arch = osArch();
    if (!arch)
        return ResultError(arch.error());

    const Result<FilePath> hostBridge
        = CmdBridge::Client::getCmdBridgePath(OsTypeLinux, *arch, ICore::libexecPath());
    if (!hostBridge)
        return ResultError(hostBridge.error());

    const QString inDistribution
        = reachableWslPath(mountRoot(), q->distribution(), launcherPath(), *hostBridge);
    if (inDistribution.isEmpty()) {
        return ResultError(Tr::tr("The distribution \"%1\" cannot reach \"%2\".")
                               .arg(q->distribution(), hostBridge->toUserOutput()));
    }

    return q->rootPath().withNewPath(inDistribution);
}

} // namespace Internal

using namespace Internal;

WslDevice::WslDevice()
    : d(new WslDevicePrivate(this))
{
    windowsDevice.setSettingsKey(WslDeviceWindowsDeviceKey);
    windowsDevice.addOnChanged(this, [this] { d->refreshLauncher(); });

    launcher.setSettingsKey(WslDeviceLauncherKey);
    launcher.setLabelText(Tr::tr("WSL executable:"));
    launcher.setReadOnly(true);
    launcher.setDefaultPathValue(wslExecutable());
    launcher.setToolTip(
        Tr::tr("The wsl.exe that runs the commands for the distribution, on this computer or "
               "on a Windows device."));
    launcher.addOnChanged(this, [this] { d->refreshLauncher(); });
    d->refreshLauncher();

    distribution.setSettingsKey(WslDeviceDistributionKey);
    distribution.setLabelText(Tr::tr("Distribution:"));
    distribution.setReadOnly(true);

    userName.setSettingsKey(WslDeviceUserNameKey);
    userName.setLabelText(Tr::tr("User name:"));
    userName.setDisplayStyle(StringAspect::LineEditDisplay);
    userName.setToolTip(
        Tr::tr("The user to run commands as. Leave empty to use the default user of the "
               "distribution."));

    mountRoot.setSettingsKey(WslDeviceMountRootKey);
    mountRoot.setLabelText(Tr::tr("Automount root:"));
    mountRoot.setDisplayStyle(StringAspect::LineEditDisplay);
    mountRoot.setPlaceHolderText("/mnt");
    mountRoot.setToolTip(
        Tr::tr("Where the distribution mounts the Windows drives, as the \"root\" entry in the "
               "\"automount\" section of /etc/wsl.conf sets it. Leave empty to read it from "
               "the distribution."));

    appendWindowsPath.setSettingsKey(WslDeviceAppendWindowsPathKey);
    appendWindowsPath.setLabelText(Tr::tr("Keep the Windows PATH:"));
    appendWindowsPath.setDefaultValue(false);
    appendWindowsPath.setLabelPlacement(BoolAspect::LabelPlacement::InExtraLabel);
    appendWindowsPath.setToolTip(
        Tr::tr("WSL appends the host's PATH to the one inside the distribution, so that it can "
               "run Windows programs. Keeping it also makes Qt Creator find the host's own "
               "compilers and Qt installations through the automount root and offer them as "
               "the distribution's."));

    // Without one the debugger gets no QML channel and gives up before it
    // starts.
    freePortsAspect.setDefaultValue("10000-10100");

    allowEmptyCommand.setValue(true);

    setDisplayType(Tr::tr("WSL"));
    setOsType(OsTypeLinux);
    setupId(IDevice::ManuallyAdded);
    setType(Constants::WSL_DEVICE_TYPE);
    setMachineType(IDevice::Hardware);
    offerKitCreation();

    setFileAccessFactory([this]() -> DeviceFileAccessPtr {
        if (DeviceFileAccessPtr fileAccess = d->m_access.cachedFileAccess())
            return fileAccess;

        if (DeviceFileAccessPtr fileAccess = d->m_access.fileAccess()) {
            setDeviceState(IDevice::DeviceReadyToUse);
            FSEngine::invalidateFileInfoCache();
            return fileAccess;
        }
        return nullptr;
    });

    setOpenTerminal(openTerminalWithDefaultShell([this] { return rootPath(); }));
}

WslDevice::~WslDevice()
{
    delete d;
}

void WslDevice::shutdown()
{
    d->m_access.drop();
}

CommandLine WslDevice::createCommandLineForDisplay() const
{
    return d->launcherCommandLine(distribution.volatileValue(), userName.volatileValue());
}

IDeviceWidget *WslDevice::createWidget()
{
    return new WslDeviceWidget(shared_from_this());
}

ProcessInterface *WslDevice::createProcessInterface() const
{
    return createBridgedProcessInterface(
        shared_from_this(),
        [this](
            const QString &markerTemplate,
            const CommandLine &cmd,
            const std::optional<Environment> &env,
            const std::optional<FilePath> &workDir,
            bool withMarker) {
            return d->withWslCmd(markerTemplate, cmd, env, workDir, withMarker);
        });
}

FilePath WslDevice::resolvedLauncher() const
{
    return d->launcherPath();
}

// The root of a distribution on another machine also names that machine, by
// the id of its Windows device. Otherwise it would clash with a distribution
// of the same name here. The id stays when the address of the device changes.
FilePath WslDevice::rootPath() const
{
    const Id windowsDeviceId = d->windowsDeviceId();
    const QString host = windowsDeviceId.isValid()
                             ? distribution() + '@' + windowsDeviceId.toString()
                             : distribution();
    return FilePath::fromParts(Constants::WSL_DEVICE_SCHEME, host, u"/");
}

bool WslDevice::supportsQtTargetDeviceType(const QSet<Id> &targetDeviceTypes) const
{
    return targetDeviceTypes.contains(ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE)
           || IDevice::supportsQtTargetDeviceType(targetDeviceTypes);
}

Result<> WslDevice::supportsBuildingProject(const FilePath &projectDir) const
{
    return handlesFile(projectDir).or_else([this, projectDir](const QString &) {
        return ensureReachable(projectDir);
    });
}

Result<> WslDevice::handlesFile(const FilePath &filePath) const
{
    // Without regard for case, as the share that carries the same name is
    // matched: see pathInDistributionShare().
    if (filePath.scheme() == Constants::WSL_DEVICE_SCHEME
        && filePath.host().compare(rootPath().host(), Qt::CaseInsensitive) == 0) {
        return ResultOk;
    }
    return IDevice::handlesFile(filePath);
}

Result<> WslDevice::ensureReachable(const FilePath &other) const
{
    if (other.isEmpty())
        return ResultError(Tr::tr("Path is empty."));

    if (other.isSameDevice(rootPath()))
        return ResultOk;

    if (!reachableWslPath(d->mountRoot(), distribution(), d->launcherPath(), other).isEmpty())
        return ResultOk;

    return ResultError(Tr::tr("The path \"%1\" is not reachable from the WSL distribution \"%2\".")
                           .arg(other.toUserOutput(), distribution()));
}

Result<FilePath> WslDevice::localSource(const FilePath &other) const
{
    if (!other.isSameDevice(rootPath())) {
        return ResultError(
            Tr::tr("\"%1\" is not a path in \"%2\".").arg(other.toUserOutput(), displayName()));
    }

    if (d->onWindowsDevice()) {
        return ResultError(Tr::tr("The WSL distribution \"%1\" is on another machine.")
                               .arg(distribution()));
    }

    return FilePath::fromUserInput(
        wslPathToHostPath(d->mountRoot(), distribution(), other.path()));
}

FilePath WslDevice::configuredDevicePath(const FilePath &localPath) const
{
    const QString inDistribution
        = reachableWslPath(d->mountRoot(), distribution(), d->launcherPath(), localPath);
    if (inDistribution.isEmpty())
        return {};
    return rootPath().withNewPath(inDistribution);
}

QUrl WslDevice::toolControlChannel(const ControlChannelHint &) const
{
    // WSL forwards the ports of a distribution to localhost of its Windows
    // machine. Another machine cannot reach them there.
    if (d->onWindowsDevice())
        return {};

    QUrl url;
    url.setScheme(Utils::urlTcpScheme());
    url.setHost("localhost");
    return url;
}

QString WslDevice::deviceStateToString() const
{
    if (deviceState() == IDevice::DeviceDisconnected)
        return Tr::tr("Ready (waiting for access to the distribution...)");
    return IDevice::deviceStateToString();
}

void WslDevice::fromMap(const Store &map)
{
    IDevice::fromMap(map);
    d->refreshLauncher();
}

ExecutableItem WslDevice::signalOperationRecipeImpl(
    const SignalOperationData &data, const Storage<Result<>> &resultStorage) const
{
    return bridgedSignalOperationRecipe(rootPath(), data, resultStorage);
}

namespace Internal {

static bool namedAfterARootDirectory(const QString &distribution)
{
    static const QStringList rootDirectories{
        "bin",
        "boot",
        "dev",
        "etc",
        "home",
        "lib",
        "media",
        "mnt",
        "opt",
        "proc",
        "root",
        "run",
        "sbin",
        "srv",
        "sys",
        "tmp",
        "usr",
        "var"};
    return rootDirectories.contains(distribution, Qt::CaseInsensitive);
}

void configureWslDevice(
    const WslDevice::Ptr &device,
    const IDeviceConstPtr &windowsDevice,
    const FilePath &launcher,
    const QString &distribution)
{
    device->distribution.setValue(distribution);
    device->windowsDevice.setValue(windowsDevice ? windowsDevice->id().toString() : QString());
    device->launcher.setValue(windowsDevice ? FilePath::fromString(launcher.path()) : launcher);
    device->setDefaultDisplayName(defaultWslDisplayName(windowsDevice, distribution));

    if (namedAfterARootDirectory(distribution)) {
        qCWarning(wslDeviceLog).noquote()
            << "The WSL distribution" << distribution
            << "is named after a directory at the root of its own file system. Paths under"
            << '/' + distribution << "are taken for its network share instead.";
    }
}

// Docker Desktop runs its engine in distributions of its own.
static bool isInternalDistribution(const QString &distribution)
{
    static const QStringList internal{"docker-desktop", "docker-desktop-data"};
    return internal.contains(distribution, Qt::CaseInsensitive);
}

static bool hasDeviceFor(const IDeviceConstPtr &windowsDevice, const QString &distribution)
{
    const QString windowsDeviceId = windowsDevice ? windowsDevice->id().toString() : QString();
    bool found = false;
    DeviceManager::forEachDevice([&](const IDeviceConstPtr &dev) {
        if (found || dev->type() != Id(Constants::WSL_DEVICE_TYPE))
            return;
        const auto device = std::dynamic_pointer_cast<const WslDevice>(dev);
        if (device && device->windowsDevice() == windowsDeviceId
            && device->distribution() == distribution) {
            found = true;
        }
    });
    return found;
}

static QStringList addableDistributions(
    const IDeviceConstPtr &windowsDevice, const QStringList &installed)
{
    return Utils::filtered(installed, [&windowsDevice](const QString &distribution) {
        return !isInternalDistribution(distribution) && !hasDeviceFor(windowsDevice, distribution);
    });
}

static Result<FilePath> wslExecutableOn(const IDeviceConstPtr &windowsDevice)
{
    const Result<Environment> env = windowsDevice->systemEnvironmentWithError();
    if (!env)
        return ResultError(env.error());

    QString systemRoot = env->value_or("SystemRoot", "C:/Windows");
    systemRoot.replace('\\', '/');
    return windowsDevice->rootPath().withNewPath(systemRoot + "/System32/wsl.exe");
}

struct HostDistributions
{
    FilePath launcher;
    Result<QStringList> installed;
};

static HostDistributions listDistributions(const IDeviceConstPtr &windowsDevice)
{
    if (!windowsDevice) {
        const FilePath wsl = wslExecutable();
        return {wsl, installedDistributions(wsl)};
    }

    const Result<FilePath> wsl = wslExecutableOn(windowsDevice);
    if (!wsl)
        return {{}, ResultError(wsl.error())};
    return {*wsl, installedDistributions(*wsl)};
}

struct WslTarget
{
    IDeviceConstPtr windowsDevice;
    FilePath launcher;
    QString distribution;
};

static std::optional<WslTarget> chooseDistribution()
{
    // A null entry stands for this computer.
    QList<IDeviceConstPtr> hosts;
    if (HostOsInfo::isWindowsHost())
        hosts.append(IDeviceConstPtr());
    DeviceManager::forEachDevice([&hosts](const IDeviceConstPtr &device) {
        if (device->type() == Id(Remote::Constants::GenericWindowsOsType))
            hosts.append(device);
    });

    // Declared before the dialog, so that they outlive the continuations
    // that run in its context.
    IDeviceConstPtr listedWindowsDevice;
    FilePath listedLauncher;
    int listing = 0;

    QDialog dialog(ICore::dialogParent());
    dialog.setWindowTitle(Tr::tr("WSL Distribution Selection"));

    auto hostCombo = new QComboBox;
    for (const IDeviceConstPtr &host : std::as_const(hosts))
        hostCombo->addItem(host ? host->displayName() : Tr::tr("This computer"));
    hostCombo->setEnabled(hosts.size() > 1);

    auto combo = new QComboBox;
    combo->setEnabled(false);

    auto info = new InfoLabel;
    info->setElideMode(Qt::ElideNone);

    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const auto listHost = [&, combo, info, buttons](int index) {
        const int thisListing = ++listing;
        listedWindowsDevice.reset();
        listedLauncher.clear();
        combo->clear();
        combo->setEnabled(false);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
        info->setType(InfoLabelType::Information);
        info->setText(Tr::tr("Asking WSL about the installed distributions..."));
        info->show();

        const IDeviceConstPtr windowsDevice = hosts.at(index);
        const auto list = [&, thisListing, windowsDevice, combo, info, buttons] {
            // A wedged WSL service would otherwise freeze the settings page for
            // as long as it takes to time out.
            QFuture<HostDistributions> future
                = Utils::asyncRun(&listDistributions, windowsDevice);
            future.then(&dialog, [&, thisListing, windowsDevice, combo, info, buttons](
                                     const HostDistributions &host) {
                // The user picked another host in the meantime.
                if (thisListing != listing)
                    return;

                if (!host.installed) {
                    // "wsl.exe --list" fails outright on a host that has no
                    // distribution installed.
                    info->setType(InfoLabelType::Error);
                    info->setText(
                        Tr::tr("Could not list the WSL distributions. If none is installed, "
                               "install one first.")
                        + "\n\n" + host.installed.error());
                    return;
                }

                const QStringList addable = addableDistributions(windowsDevice, *host.installed);
                if (addable.isEmpty()) {
                    info->setType(InfoLabelType::Warning);
                    info->setText(
                        host.installed->isEmpty()
                            ? Tr::tr("No WSL distribution is installed.")
                            : Tr::tr("Every WSL distribution has a device already."));
                    return;
                }

                listedWindowsDevice = windowsDevice;
                listedLauncher = host.launcher;
                combo->addItems(addable);
                combo->setEnabled(true);
                info->hide();
                buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
            });
            Utils::futureSynchronizer()->addFuture(future);
        };

        if (!windowsDevice) {
            list();
            return;
        }

        // wslExecutableOn() needs the device environment, and that needs a
        // connection.
        windowsDevice->tryToConnect({&dialog, [&, thisListing, list, info](const Result<> &res) {
            if (thisListing != listing)
                return;
            if (!res) {
                info->setType(InfoLabelType::Error);
                info->setText(res.error());
                return;
            }
            list();
        }});
    };

    using namespace Layouting;
    // clang-format off
    Column {
        Form {
            Tr::tr("Host:"), hostCombo, br,
            Tr::tr("Distribution:"), combo, br,
        },
        info,
        st,
        buttons,
    }.attachTo(&dialog);
    // clang-format on

    if (hosts.isEmpty()) {
        info->setType(InfoLabelType::Warning);
        info->setText(
            Tr::tr("WSL runs on Windows. Add a Windows device for the machine that has the "
                   "distribution first."));
    } else {
        QObject::connect(hostCombo, &QComboBox::currentIndexChanged, &dialog, listHost);
        listHost(0);
    }

    if (dialog.exec() != QDialog::Accepted)
        return {};

    return WslTarget{listedWindowsDevice, listedLauncher, combo->currentText()};
}

class WslDeviceFactory final : public IDeviceFactory
{
public:
    WslDeviceFactory()
        : IDeviceFactory(Constants::WSL_DEVICE_TYPE)
    {
        setDisplayName(Tr::tr("WSL Device"));
        setCreator([this]() -> IDevice::Ptr {
            const std::optional<WslTarget> target = chooseDistribution();
            if (!target)
                return {};
            const WslDevice::Ptr device = WslDevice::create();
            configureWslDevice(
                device, target->windowsDevice, target->launcher, target->distribution);
            m_existingDevices.writeLocked()->push_back(device);
            return device;
        });
        setConstructionFunction([this] {
            const WslDevice::Ptr device = WslDevice::create();
            m_existingDevices.writeLocked()->push_back(device);
            return device;
        });
        setExecutionTypeId(ProjectExplorer::Constants::STDPROCESS_EXECUTION_TYPE_ID);
    }

    ~WslDeviceFactory() final
    {
        m_existingDevices.read([](const std::vector<std::weak_ptr<WslDevice>> &devices) {
            for (const std::weak_ptr<WslDevice> &weakDevice : devices) {
                if (const WslDevice::Ptr device = weakDevice.lock())
                    device->shutdown();
            }
        });
    }

private:
    SynchronizedValue<std::vector<std::weak_ptr<WslDevice>>> m_existingDevices;
};

void setupWslDevice()
{
    static GuardedObject<WslDeviceFactory> theWslDeviceFactory;
}

QStringList detectWslDistributions()
{
    const FilePath wsl = wslExecutable();
    if (wsl.isEmpty())
        return {};

    const Result<QStringList> distributions = installedDistributions(wsl);
    if (!distributions) {
        qCDebug(wslDeviceLog).noquote() << "Not detecting WSL devices:" << distributions.error();
        return {};
    }
    return *distributions;
}

void addMissingWslDevices(const QStringList &distributions)
{
    const FilePath wsl = wslExecutable();
    IDeviceFactory *factory = IDeviceFactory::find(Constants::WSL_DEVICE_TYPE);
    QTC_ASSERT(factory, return);

    QStringList known = ICore::settings()->value(WslKnownDistributionsKey).toStringList();
    const int knownBefore = known.size();

    for (const QString &distribution : distributions) {
        if (isInternalDistribution(distribution))
            continue;

        // A distribution that was offered a device once is not offered one
        // again: the user is free to remove it, and a device that comes back
        // at every start is not removable at all.
        const bool offeredBefore = known.contains(distribution);
        if (!offeredBefore)
            known.append(distribution);
        if (offeredBefore || hasDeviceFor({}, distribution))
            continue;

        // Through the factory: IDeviceFactory::construct() is what gives a
        // device the tool aspects that the tool detection fills in.
        const auto device = std::dynamic_pointer_cast<WslDevice>(factory->construct());
        QTC_ASSERT(device, continue);
        configureWslDevice(device, {}, wsl, distribution);
        // Manually added: the Remove button is enabled for an auto-detected
        // device only while it is disconnected. The id is still the
        // distribution's, so that a device and its kits survive a restart.
        device->setupId(
            IDevice::ManuallyAdded, Id::fromString(QString("wsl.%1").arg(distribution)));
        DeviceManager::addDevice(device);
    }

    if (known.size() != knownBefore)
        ICore::settings()->setValue(WslKnownDistributionsKey, known);
}

} // namespace Internal
} // namespace Wsl
