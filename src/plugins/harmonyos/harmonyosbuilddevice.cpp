// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyosbuilddevice.h"

#include "harmonyosconfigurations.h"
#include "harmonyosconstants.h"
#include "harmonyossdk.h"
#include "harmonyossettings.h"
#include "harmonyostr.h"

#include <cmakeprojectmanager/cmakeconfigitem.h>
#include <cmakeprojectmanager/cmakekitaspect.h>

#include <coreplugin/icore.h>

#include <debugger/debuggeritem.h>
#include <debugger/debuggeritemmanager.h>
#include <debugger/debuggerkitaspect.h>

#include <projectexplorer/devicesupport/desktopdevice.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/sshparameters.h>
#include <projectexplorer/kit.h>
#include <projectexplorer/kitmanager.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/sysrootkitaspect.h>
#include <projectexplorer/toolchain.h>
#include <projectexplorer/toolchainkitaspect.h>
#include <projectexplorer/toolchainmanager.h>

#include <qtsupport/qtkitaspect.h>
#include <qtsupport/qtversionmanager.h>

#include <remote/sshdevicewizard.h>

#include <utils/algorithm.h>
#include <utils/environment.h>
#include <utils/globaltasktree.h>
#include <utils/hostosinfo.h>
#include <utils/qtcprocess.h>
#include <utils/temporarydirectory.h>

#include <QDialog>
#include <QDir>
#include <QLoggingCategory>
#include <QTimer>

using namespace ProjectExplorer;
using namespace Utils;
using namespace std::chrono_literals;

namespace HarmonyOs::Internal {

HarmonyOsBuildDevice::HarmonyOsBuildDevice()
{
    setType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
    setDisplayType(Tr::tr("HarmonyOS Build Device"));
    setDefaultDisplayName(Tr::tr("HarmonyOS Build Device"));

    // The toolchains there are ordinary Linux ones, and everything that looks for
    // them expects a Linux device.
    setOsType(OsTypeLinux);

    SshParameters sshParams = sshParameters();
    sshParams.setPort(Constants::HARMONYOS_SSH_PORT);
    setDefaultSshParameters(sshParams);
}

// A binary reaching the device unsigned is refused by its code signing, and one
// signed twice is refused as well, so an already signed binary is left alone.
Result<QByteArray> HarmonyOsBuildDevice::prepareExecutableForUpload(const QByteArray &binary) const
{
    const FilePath signTool = Sdk::binarySignTool(settings().sdkLocation());
    if (signTool.isEmpty()) {
        // Uploading it unsigned would leave a bridge that cannot run, which the
        // caller cannot tell from one that works.
        return ResultError(Tr::tr("No HarmonyOS SDK is configured to sign the bridge with. "
                                  "Set it up in Preferences > SDKs > HarmonyOS."));
    }

    TemporaryDirectory directory("qtc-harmonyos-sign");
    if (!directory.isValid())
        return ResultError(directory.errorString());
    const FilePath unsignedFile = directory.filePath("unsigned");
    const FilePath signedFile = directory.filePath("signed");
    if (const Result<qint64> written = unsignedFile.writeFileContents(binary); !written)
        return ResultError(written.error());

    struct SignToolRun
    {
        bool succeeded = false;
        QString output;
    };
    const auto runSignTool = [signTool](const QStringList &arguments) {
        Process process;
        process.setCommand({signTool, arguments});
        process.runBlocking(30s);
        return SignToolRun{process.result() == ProcessResult::FinishedWithSuccess,
                           process.allOutput()};
    };

    // The marker decides, not the exit status: the tool may well report a missing
    // signature as a failure. But a run that neither found the marker nor
    // succeeded says nothing, and reading that as "already signed" would upload
    // the unsigned binary this function exists to prevent.
    const SignToolRun state = runSignTool({"display-sign", "-inFile", unsignedFile.nativePath()});
    if (!state.output.contains("code signature is not found")) {
        if (!state.succeeded) {
            return ResultError(Tr::tr("Could not determine whether the bridge is signed: %1")
                                   .arg(state.output.trimmed()));
        }
        return binary;
    }

    const SignToolRun signing = runSignTool({"sign", "-selfSign", "1",
                                             "-inFile", unsignedFile.nativePath(),
                                             "-outFile", signedFile.nativePath()});
    if (!signedFile.exists())
        return ResultError(Tr::tr("Failed to sign the bridge: %1").arg(signing.output.trimmed()));
    return signedFile.fileContents();
}

static Q_LOGGING_CATEGORY(buildDeviceLog, "qtc.harmonyos.builddevice", QtWarningMsg)

// What the platform installs from an application's native package is the only thing it may
// execute, and nothing searches there. Appended rather than prepended: it is where a tool
// is found when nothing else provides it, not a way to override what does.
//
// The libraries beside it are on the path for the same reason. The CMake and the ninja of
// the toolchain carry no runpath at all, so without this they load the C++ library the
// system happens to have, which is older than the one they were built against.
static void addNativePackageToEnvironment()
{
    const FilePath bin = FilePath::fromString(Constants::HARMONYOS_NATIVE_PACKAGE_BIN);
    if (Environment::systemEnvironment().pathListValue("PATH").contains(bin))
        return;
    const FilePath lib = bin.parentDir().pathAppended("lib");
    Environment::modifySystemEnvironment(
        {{"PATH", bin.path(), EnvironmentItem::Append},
         {"LD_LIBRARY_PATH", lib.path(), EnvironmentItem::Append}});
}

// What the user's own shell puts on the path, such as the folders HarmonyBrew installs into,
// is not set for other applications. Ask the shell for it instead of knowing the folders.
// Appended for the same reason as the native package above.
static const char shellPathMarker[] = "QTC_SHELL_PATH:";

static QStringList pathEntriesFromShellOutput(const QString &output)
{
    for (const QString &line : output.split('\n')) {
        if (line.startsWith(shellPathMarker))
            return line.mid(qstrlen(shellPathMarker)).trimmed().split(':', Qt::SkipEmptyParts);
    }
    return {};
}

static void addUserShellPathToEnvironment()
{
    const FilePath shell = FilePath::fromString("/usr/bin/zsh");
    if (!shell.isExecutableFile())
        return;

    // The history trap of the system's zshrc writes to the same output, hence the marker.
    // The shell is interactive because that is the file the user's setup goes into.
    Environment shellEnvironment = Environment::systemEnvironment();
    shellEnvironment.set("ZDOTDIR", "/storage/Users/currentUser");

    auto process = new Process(Core::ICore::instance());
    process->setEnvironment(shellEnvironment);
    process->setCommand({shell, {"-ic", QString("printf '\\n%1%s\\n' \"$PATH\"")
                                             .arg(shellPathMarker)}});
    QObject::connect(process, &Process::done, process, [process] {
        if (process->result() != ProcessResult::FinishedWithSuccess) {
            qCWarning(buildDeviceLog).noquote()
                << "Could not read the path of the user's shell:" << process->exitMessage();
        } else if (const QStringList entries = pathEntriesFromShellOutput(process->stdOut());
                   entries.isEmpty()) {
            qCWarning(buildDeviceLog).noquote()
                << "The shell did not report its path:" << process->exitMessage();
        } else {
            EnvironmentItems additions;
            FilePaths known = Environment::systemEnvironment().pathListValue("PATH");
            for (const QString &entry : entries) {
                if (!QDir::isAbsolutePath(entry))
                    continue;
                const FilePath folder = FilePath::fromString(entry);
                if (known.contains(folder))
                    continue;
                known.append(folder);
                additions.append({"PATH", folder.path(), EnvironmentItem::Append});
            }
            if (!additions.isEmpty())
                Environment::modifySystemEnvironment(additions);
        }
        process->deleteLater();
    });
    QTimer::singleShot(10s, process, &Process::stop);
    process->start();
}

// The string is what settings from before the toolchain moved into Qt Creator's own
// package hold, when this device was an SSH server on loopback.
static const char thisDeviceId[] = "HarmonyOs.BuildDevice.Loopback";

// Everything a build needs travels in Qt Creator's own native package, which is also the
// only place the platform lets it execute anything from. So building here happens in this
// process, and the device to build on is this one: what it answers about files, processes
// and its environment is what any local device answers.
class HarmonyOsThisDevice final : public DesktopDevice
{
public:
    using Ptr = std::shared_ptr<HarmonyOsThisDevice>;

    static Ptr create() { return Ptr(new HarmonyOsThisDevice); }

    FilePath rootPath() const final { return filePath("/"); }

    // DesktopDevice detects its tools here, and no kit can be created while the settings
    // are still being read. Public because the device this plugin makes itself is not made
    // by IDeviceFactory, which would call it.
    void initDeviceToolAspects() final { IDevice::initDeviceToolAspects(); }

private:
    HarmonyOsThisDevice()
    {
        setupId(IDevice::AutoDetected, thisDeviceId);
        setType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
        setDisplayType(Tr::tr("HarmonyOS Build Device"));
        setDefaultDisplayName(Tr::tr("HarmonyOS Build Device (This Device)"));
        setOsType(OsTypeLinux);
        // Made again on every start, which leaves the settings free to hold a device
        // someone configured themselves, and that is what the factory constructs.
        setPersistent(false);
        DeviceManager::setDeviceState(id(), IDevice::DeviceReadyToUse, false);
    }
};

// Nothing is probed for: a device to build on exists for as long as Qt Creator runs here.
static void detectThisBuildDevice()
{
    for (int i = 0, n = DeviceManager::deviceCount(); i < n; ++i) {
        const IDevice::Ptr known = DeviceManager::deviceAt(i);
        if (known && known->type() == Constants::HARMONYOS_BUILD_DEVICE_TYPE)
            return;
    }
    const HarmonyOsThisDevice::Ptr device = HarmonyOsThisDevice::create();
    device->initDeviceToolAspects();
    DeviceManager::addDevice(device);
}

// The compiler on the device's PATH sits in a native package laid out like the OpenHarmony
// SDK it was taken from, one directory below the root the sysroot and the toolchain file
// are found under.
static FilePath sdkRootFromToolchain(const Toolchain *toolchain)
{
    const FilePath compiler = toolchain->compilerCommand();
    FilePaths candidates;
    for (const FilePath &path : {compiler, compiler.symLinkTarget()}) {
        if (!path.isEmpty())
            candidates.append(path.parentDir().parentDir());
    }
    // "/data/app/bin" is where the platform links what the installed native packages
    // provide. An entry there may be executed but neither read nor followed, so a compiler
    // detected under that name tells nothing about where its sysroot is. The package Qt
    // Creator carries it in does.
    candidates.append(Sdk::deviceToolchainPath());
    for (const FilePath &sdkRoot : candidates) {
        if (!Sdk::sysrootPath(sdkRoot).isEmpty())
            return sdkRoot;
    }
    return {};
}

// The compiler travels in Qt Creator's own package, so it is detected afresh on every
// start and carries an id of its own each time. A kit restored from settings that an
// unclean exit never wrote names one that no longer exists, and nothing puts a toolchain
// back into a kit that already is there.
static bool bindToolchain(Kit *kit)
{
    const IDevice::ConstPtr device = BuildDeviceKitAspect::device(kit);
    if (!device)
        return false;
    const Toolchains toolchains = ToolchainManager::toolchains([&device](const Toolchain *tc) {
        return tc->isSameDevice(device->rootPath());
    });
    const QList<ToolchainBundle> bundles = Utils::filtered(
        ToolchainBundle::collectBundles(toolchains, ToolchainBundle::HandleMissing::NotApplicable),
        &ToolchainBundle::isCompletelyValid);
    if (bundles.isEmpty())
        return false;
    // The bundles are handed out in hash order, so "the first valid one" can be a different
    // compiler from one start to the next. What this device builds with is the one in the
    // package, as far as the name it was detected under still says so.
    const FilePath packageBin = FilePath::fromString(Constants::HARMONYOS_NATIVE_PACKAGE_BIN);
    const ToolchainBundle bundle = Utils::findOr(bundles, bundles.first(),
                                                 [&packageBin](const ToolchainBundle &candidate) {
        return Utils::anyOf(candidate.toolchains(), [&packageBin](const Toolchain *tc) {
            const FilePath compiler = tc->compilerCommand();
            return compiler.parentDir() == packageBin
                   || compiler.symLinkTarget().parentDir() == packageBin;
        });
    });
    ToolchainKitAspect::setBundle(kit, bundle);
    return true;
}

// A kit restored from settings that names a Qt that is gone has its Qt aspect cleared rather
// than set up again, for the same reason the toolchain aspect has.
static void bindQtVersion(Kit *kit)
{
    const IDevice::ConstPtr device = BuildDeviceKitAspect::device(kit);
    if (!device)
        return;
    const FilePath deviceRoot = device->rootPath();
    QtSupport::QtVersion *version = QtSupport::QtVersionManager::version(
        [&deviceRoot](const QtSupport::QtVersion *candidate) {
            return candidate->isValid() && candidate->qtFilePath().isSameDevice(deviceRoot);
        });
    if (version)
        QtSupport::QtKitAspect::setQtVersion(kit, version);
}

// The lldb travels in Qt Creator's own package as the compiler does, so it too is a
// fresh item on every install, and a restored kit names one that is gone.
static bool bindDebugger(Kit *kit, const FilePath &sdkRoot)
{
    const FilePath lldb = Sdk::lldbCommand(sdkRoot);
    if (!lldb.isExecutableFile())
        return false;

    const Debugger::DebuggerItem known = Debugger::DebuggerItemManager::findByCommand(lldb);
    if (known && known.engineType() == Debugger::LldbEngineType) {
        Debugger::DebuggerKitAspect::setDebugger(kit, known.id());
        return true;
    }

    Debugger::DebuggerItem debugger;
    debugger.setCommand(lldb);
    debugger.setEngineType(Debugger::LldbEngineType);
    debugger.setUnexpandedDisplayName(Tr::tr("HarmonyOS LLDB"));
    debugger.setDetectionSource(DetectionSource::FromSystem);
    debugger.reinitializeFromFile();
    Debugger::DebuggerKitAspect::setDebugger(
        kit, Debugger::DebuggerItemManager::registerDebugger(debugger));
    return true;
}

// The headers of EGL and the other platform libraries sit in that SDK's sysroot, which
// CMake looks at only once the kit names it. The Qt on the device is a native build, so
// unlike a cross-built one its qt.toolchain.cmake says nothing about OpenHarmony: without
// the SDK's own toolchain file chain-loaded behind it CMake produces a plain Linux
// executable rather than the application module the platform loads, and no deployment
// settings for the run configuration to read the application from.
static void completeKit(Kit *kit)
{
    if (!ToolchainKitAspect::cxxToolchain(kit) && bindToolchain(kit))
        KitManager::completeKit(kit);
    if (!QtSupport::QtKitAspect::qtVersion(kit))
        bindQtVersion(kit);
    const Toolchain *toolchain = ToolchainKitAspect::cxxToolchain(kit);
    if (!toolchain)
        return;
    const FilePath sdkRoot = sdkRootFromToolchain(toolchain);
    if (sdkRoot.isEmpty())
        return;

    if (SysRootKitAspect::sysRoot(kit).isEmpty())
        SysRootKitAspect::setSysRoot(kit, Sdk::sysrootPath(sdkRoot));

    if (!Debugger::DebuggerKitAspect::debugger(kit))
        bindDebugger(kit, sdkRoot);

    using namespace CMakeProjectManager;
    const FilePath toolchainFile = Sdk::cmakeToolchainFile(sdkRoot);
    if (toolchainFile.isEmpty())
        return;
    const CMakeConfig before = CMakeConfigurationKitAspect::configuration(kit);
    CMakeConfig config = before;
    if (config.valueOf("QT_CHAINLOAD_TOOLCHAIN_FILE").isEmpty()) {
        config.insert(CMakeConfigItem("QT_CHAINLOAD_TOOLCHAIN_FILE", CMakeConfigItem::FILEPATH,
                                      toolchainFile.path().toUtf8()));
        // That toolchain file picks no architecture of its own and stops without one.
        config.insert(CMakeConfigItem("OHOS_ARCH", CMakeConfigItem::STRING,
                                      ohosAbiName(toolchain->targetAbi()).toUtf8()));
    }
    // Qt's own tools are in its tree, which the device does not execute, so the build is
    // pointed at the copies of qtchost in the package that map them.
    if (config.valueOf("CMAKE_PROJECT_TOP_LEVEL_INCLUDES").isEmpty()) {
        const FilePath provider = Core::ICore::resourcePath("harmonyos/qtcprovider.cmake");
        config.insert(CMakeConfigItem("CMAKE_PROJECT_TOP_LEVEL_INCLUDES",
                                      CMakeConfigItem::FILEPATH, provider.path().toUtf8()));
    }
    // For the same reason the Qt is its own host Qt, whatever host its files name.
    if (config.valueOf("QT_HOST_PATH").isEmpty()) {
        config.insert(CMakeConfigItem("QT_HOST_PATH", CMakeConfigItem::PATH,
                                      "%{Qt:QT_INSTALL_PREFIX}"));
    }
    // A project has room for one dependency provider, and the one for the maintenance tool,
    // which the device does not have, would replace that.
    if (config.valueOf("QT_CREATOR_ENABLE_MAINTENANCE_TOOL_PROVIDER").isEmpty()) {
        config.insert(CMakeConfigItem("QT_CREATOR_ENABLE_MAINTENANCE_TOOL_PROVIDER",
                                      CMakeConfigItem::BOOL, "OFF"));
    }
    if (config.valueOf("CMAKE_SHARED_LINKER_FLAGS_DEBUG").isEmpty())
        linkWaitLibrary(config, Sdk::waitLibraryUnlessFailed(sdkRoot), WaitLibraryLink::LibrariesOnly);
    // The toolchain file picks the compiler itself, under the package's path. The toolchain
    // of the kit is the same file under the name the platform links it as, and a kit naming
    // that differs from what lands in the cache forever, so every build would ask whether
    // to apply the difference.
    config.insert(CMakeConfigItem("CMAKE_C_COMPILER", CMakeConfigItem::FILEPATH,
                                  sdkRoot.pathAppended("bin/clang").path().toUtf8()));
    config.insert(CMakeConfigItem("CMAKE_CXX_COMPILER", CMakeConfigItem::FILEPATH,
                                  sdkRoot.pathAppended("bin/clang++").path().toUtf8()));
    if (config != before)
        CMakeConfigurationKitAspect::setConfiguration(kit, config);
}

static bool isThisDeviceKit(const Kit *kit)
{
    return BuildDeviceKitAspect::deviceId(kit) == Utils::Id(thisDeviceId);
}

static void detectToolsOnThisDevice()
{
    const IDevice::Ptr device = DeviceManager::find(Utils::Id(thisDeviceId));
    if (!device)
        return;

    const ToolDetectionLogger logger([](const QString &message) {
        qCDebug(buildDeviceLog) << "detecting:" << message;
    });

    // Kits that the generic kit setup created do not go through KitManager::registerKit(),
    // so no signal announced them.
    const QList<Kit *> kits = Utils::filtered(KitManager::kits(), &isThisDeviceKit);
    if (!kits.isEmpty()) {
        for (Kit *kit : kits)
            completeKit(kit);
        // The device is made anew on every start, and its kits take tools like CMake from it.
        GlobalTaskTree::start(device->autoDetectDeviceToolsRecipe(logger));
        return;
    }

    device->runAutoDetect(logger, [](QtTaskTree::DoneWith result) {
        qCDebug(buildDeviceLog) << "detection done," << KitManager::kits().size() << "kits";
        if (result == QtTaskTree::DoneWith::Cancel)
            return;
        const IDevice::Ptr device = DeviceManager::find(Utils::Id(thisDeviceId));
        if (!device || Utils::anyOf(KitManager::kits(), &isThisDeviceKit))
            return;
        // On a first start the generic kit setup made a kit of the same compiler before this
        // device existed, building on the desktop device and running nowhere.
        for (Kit *kit : KitManager::kits()) {
            const Toolchain *toolchain = ToolchainKitAspect::cxxToolchain(kit);
            const Id deviceType = BuildDeviceTypeKitAspect::deviceTypeId(kit);
            if (deviceType == ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE && toolchain
                && toolchain->targetAbi().osFlavor() == Abi::OpenHarmonyLinuxFlavor) {
                KitManager::deregisterKit(kit);
            }
        }
        // The generic kit setup builds on the desktop device and runs on whatever device
        // type the ABI suggests, while what is built here also runs here.
        Kit *kit = KitManager::registerKit([&device](Kit *k) {
            k->setUnexpandedDisplayName(device->displayName());
            BuildDeviceTypeKitAspect::setDeviceTypeId(k, device->type());
            BuildDeviceKitAspect::setDevice(k, device);
            RunDeviceTypeKitAspect::setDeviceTypeId(k, device->type());
            RunDeviceKitAspect::setDevice(k, device);
        });
        if (kit)
            KitManager::setDefaultKit(kit);
    });
}

HarmonyOsBuildDeviceFactory::HarmonyOsBuildDeviceFactory()
    : IDeviceFactory(Constants::HARMONYOS_BUILD_DEVICE_TYPE)
{
    setDisplayName(Tr::tr("HarmonyOS Build Device"));
    setQuickCreationAllowed(true);
    setConstructionFunction([] { return HarmonyOsBuildDevice::create(); });
    setCreator([]() -> IDevice::Ptr {
        const HarmonyOsBuildDevice::Ptr device = HarmonyOsBuildDevice::create();
        Remote::SshDeviceWizard wizard(Tr::tr("New HarmonyOS Build Device Configuration Setup"),
                                       IDevice::Ptr(device));
        if (wizard.exec() != QDialog::Accepted)
            return {};
        return device;
    });
}

void setupHarmonyOsBuildDevice()
{
    static HarmonyOsBuildDeviceFactory theHarmonyOsBuildDeviceFactory;
    if (!HostOsInfo::isHarmonyHost())
        return;

    addNativePackageToEnvironment();
    addUserShellPathToEnvironment();
    // Adding a device before the saved ones are restored loses it: the restore replaces
    // the list. By the time this plugin is initialized they may or may not be there yet.
    const auto whenRestored = [] {
        if (!DeviceManager::isLoaded() || !KitManager::isLoaded())
            return;
        detectThisBuildDevice();
        detectToolsOnThisDevice();
    };
    QObject::connect(KitManager::instance(), &KitManager::kitAdded,
                     KitManager::instance(), [](Kit *kit) {
        if (isThisDeviceKit(kit))
            completeKit(kit);
    });
    // A Qt is installed into the settings only after the kit exists.
    QObject::connect(QtSupport::QtVersionManager::instance(),
                     &QtSupport::QtVersionManager::qtVersionsChanged,
                     KitManager::instance(), [] {
        if (!KitManager::isLoaded())
            return;
        for (Kit *kit : Utils::filtered(KitManager::kits(), &isThisDeviceKit))
            completeKit(kit);
    });
    QObject::connect(DeviceManager::instance(), &DeviceManager::devicesLoaded,
                     DeviceManager::instance(), whenRestored, Qt::SingleShotConnection);
    QObject::connect(KitManager::instance(), &KitManager::kitsLoaded,
                     KitManager::instance(), whenRestored, Qt::SingleShotConnection);
    whenRestored();
}

} // namespace HarmonyOs::Internal
