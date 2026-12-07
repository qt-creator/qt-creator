// Copyright (C) 2022 The Qt Company Ltd.
// Copyright (C) 2016 BogDan Vatra <bog_dan_ro@yahoo.com>
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "androiddevice.h"

#include "androidconfigurations.h"
#include "androidconstants.h"
#include "androidtr.h"
#include "androidutils.h"
#include "avdcreatordialog.h"
#include "avdmanageroutputparser.h"
#ifdef ANDROID_EMULATOR_VIEW
#include "emulatorconnection.h"
#include "emulatorview.h"
#endif

#include <coreplugin/icore.h>

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevicefactory.h>
#include <projectexplorer/devicesupport/idevicewidget.h>
#include <projectexplorer/environmentkitaspect.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/projectmanager.h>

#include <gocmdbridge/client/bridgedfileaccess.h>

#include <QtTaskTree/QConditional>
#include <QtTaskTree/QSingleTaskTreeRunner>

#include <utils/async.h>
#include <utils/devicefileaccess.h>
#include <utils/fileutils.h>
#include <utils/guard.h>
#include <utils/guiutils.h>
#include <utils/hostosinfo.h>
#include <utils/globaltasktree.h>
#include <utils/processinterface.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/shutdownguard.h>
#include <utils/stringutils.h>
#include <utils/synchronizedvalue.h>
#include <utils/url.h>

#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLoggingCategory>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>

#ifdef WITH_TESTS
#   include <QTest>
#endif // WITH_TESTS

using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

using namespace std::chrono_literals;

namespace {
static Q_LOGGING_CATEGORY(androidDeviceLog, "qtc.android.androiddevice", QtWarningMsg)
}

namespace Android::Internal {

static constexpr char ipRegexStr[] = "(\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3})";
static const QRegularExpression ipRegex = QRegularExpression(ipRegexStr);
static constexpr char wifiDevicePort[] = "5555";
static constexpr char defaultFreePorts[] = "5555-5585";

enum TagModification { CommentOut, Uncomment };
static class AndroidDeviceManagerInstance *s_instance = nullptr;

struct SdkToolResult
{
    bool success = false;
    QString stdOut;
    QString stdErr;
    QString exitMessage;
};

static SdkToolResult runAdbCommand(const QStringList &args)
{
    Process process;
    const CommandLine command{AndroidConfig::adbToolPath(), args};
    qCDebug(androidDeviceLog) << "Running command (sync):" << command.toUserOutput();
    process.setCommand(command);
    process.runBlocking(30s);
    const bool success = process.result() == ProcessResult::FinishedWithSuccess;
    const SdkToolResult result = {success,
                                  process.cleanedStdOut().trimmed(),
                                  process.cleanedStdErr().trimmed(),
                                  success ? QString() : process.exitMessage()};
    qCDebug(androidDeviceLog) << "Command finshed (sync):" << command.toUserOutput()
                              << "Success:" << success
                              << "Output:" << process.allRawOutput();
    return result;
}

struct AccessData
{
    // thread-safe data for use of AndroidFileAccess and the ProcessInterface
    SynchronizedValue<QString> serialNumber;
    SynchronizedValue<FilePath> adbToolPath;
};

class AndroidFileAccess : public UnixDeviceFileAccess
{
public:
    AndroidFileAccess(const std::shared_ptr<AccessData> &data);

protected:
    Utils::Result<RunResult> runInShellImpl(
        const CommandLine &cmdLine, const QByteArray &inputData) const final;

private:
    std::shared_ptr<AccessData> m_data;
};

AndroidFileAccess::AndroidFileAccess(const std::shared_ptr<AccessData> &data)
    : m_data(data)
{}

Utils::Result<RunResult> AndroidFileAccess::runInShellImpl(
    const CommandLine &cmdLine, const QByteArray &inputData) const
{
    CommandLine cmd(*m_data->adbToolPath.readLocked());
    cmd.addArgs({"-s", *m_data->serialNumber.readLocked(), "shell"});
    cmd.addCommandLineAsSingleArg(cmdLine);
    Process proc;
    proc.setWriteData(inputData);
    proc.setCommand(cmd);
    proc.runBlocking();

    const RunResult result{
        proc.resultData().m_exitCode,
        proc.readAllRawStandardOutput(),
        proc.readAllRawStandardError(),
    };
    if (androidDeviceLog().isDebugEnabled()) {
        qCDebug(androidDeviceLog) << "Ran command for device file access:";
        qCDebug(androidDeviceLog) << qPrintable(cmd.toUserOutput());
        qCDebug(androidDeviceLog) << "exitcode:" << result.exitCode;
        qCDebug(androidDeviceLog) << "out:" << result.stdOut;
        qCDebug(androidDeviceLog) << "err:" << result.stdErr;
    }
    return result;
}

class AndroidDevicePrivate final
{
public:
    std::unique_ptr<QSettings> m_avdSettings;
    QSingleTaskTreeRunner m_taskTreeRunner;
    std::shared_ptr<CmdBridge::FileAccess> m_fileAccess;
    std::shared_ptr<AndroidFileAccess> m_fallbackFileAccess;

    std::shared_ptr<AccessData> m_accessData;
};

class AndroidDeviceManagerInstance : public QObject
{
public:
    AndroidDeviceManagerInstance();
    ~AndroidDeviceManagerInstance() override
    {
        QTC_ASSERT(s_instance == this, return);
        s_instance = nullptr;
    }

    void setupDevicesWatcher();
    void eraseAvd(const IDevice::Ptr &device);

    Group m_avdListRecipe{};
    QSingleTaskTreeRunner m_avdListRunner;
    QSingleTaskTreeRunner m_avdDeviceWatcherRunner;
    std::unique_ptr<Process> m_removeAvdProcess;
    QFileSystemWatcher m_avdFileSystemWatcher;
    Guard m_avdPathGuard;
};

static void updateDeviceFileAccess(const Id &deviceId)
{
    if (IDevice::Ptr dev = DeviceManager::find(deviceId)) {
        auto androidDevice = qobject_cast<AndroidDevice *>(dev.get());
        if (QTC_GUARD(androidDevice))
            androidDevice->updateDeviceFileAccess();
    }
}

static QString displayNameFromInfo(const AndroidDeviceInfo &info)
{
    return info.type == IDevice::Hardware ? AndroidConfig::getProductModel(info.serialNumber)
                                          : info.avdName;
}

static IDevice::DeviceState getDeviceState(const QString &serial, IDevice::MachineType type)
{
    const QStringList args = adbSelector(serial) << "shell" << "echo 1";
    const SdkToolResult result = runAdbCommand(args);
    if (result.success)
        return IDevice::DeviceReadyToUse;
    else if (type == IDevice::Emulator || result.stdErr.contains("unauthorized"))
        return IDevice::DeviceConnected;
    return IDevice::DeviceDisconnected;
}

// The properties can only be read from a device that accepted the debugging
// authorization, so keep the old values if reading them fails.
// Returns whether a property changed. The caller is responsible for announcing it.
static bool updateHardwareDeviceProperties(const IDevice::Ptr &device, const QString &serial)
{
    bool changed = false;
    const int sdk = AndroidConfig::getSDKVersion(serial);
    if (sdk > 0 && device->extraData(Constants::AndroidSdk).toInt() != sdk) {
        device->setExtraData(Constants::AndroidSdk, sdk);
        changed = true;
    }
    const QStringList abis = AndroidConfig::getAbis(serial);
    if (!abis.isEmpty() && device->extraData(Constants::AndroidCpuAbi).toStringList() != abis) {
        device->setExtraData(Constants::AndroidCpuAbi, abis);
        changed = true;
    }
    return changed;
}

static void updateDeviceState(const IDevice::Ptr &device)
{
    const AndroidDevice *dev = static_cast<const AndroidDevice *>(device.get());
    const QString serial = dev->serialNumber();
    const Id id = dev->id();
    if (!serial.isEmpty()) {
        const IDevice::DeviceState state = getDeviceState(serial, dev->machineType());
        const bool propertiesChanged = dev->machineType() == IDevice::Hardware
                                       && state == IDevice::DeviceReadyToUse
                                       && updateHardwareDeviceProperties(device, serial);
        // setDeviceState() only announces if the state changes.
        if (propertiesChanged && dev->deviceState() == state)
            DeviceManager::announceDeviceUpdate(id);
        else
            DeviceManager::setDeviceState(id, state);
    } else if (dev->machineType() == IDevice::Emulator) {
        DeviceManager::setDeviceState(id, IDevice::DeviceConnected);
    }
}

static void setEmulatorArguments()
{
    const QString helpUrl =
        "https://developer.android.com/studio/run/emulator-commandline#startup-options";

    QInputDialog dialog(Core::ICore::dialogParent());
    dialog.setWindowTitle(Tr::tr("Emulator Command-line Startup Options"));
    dialog.setLabelText(Tr::tr("Emulator command-line startup options "
                               "(<a href=\"%1\">Help Web Page</a>):")
                            .arg(helpUrl));
    dialog.setTextValue(AndroidConfig::emulatorArgs());

    if (auto label = dialog.findChild<QLabel *>()) {
        label->setOpenExternalLinks(true);
        label->setMinimumWidth(500);
    }

    if (dialog.exec() == QDialog::Accepted)
        AndroidConfig::setEmulatorArgs(dialog.textValue());
}

// "adb emu avd name" stalls while the emulator is still booting; the
// answer's first line — the avd name — is parked in nameStorage.
static ExecutableItem emulatorNameRecipe(const QString &serialNumber,
                                         const Storage<QString> &nameStorage)
{
    const auto onSetup = [serialNumber](Process &process) {
        process.setCommand(
            {AndroidConfig::adbToolPath(), adbSelector(serialNumber) << "emu" << "avd" << "name"});
    };
    const auto onDone = [nameStorage](const Process &process) {
        *nameStorage = process.cleanedStdOut().section('\n', 0, 0).trimmed();
    };
    return ProcessTask(onSetup, onDone);
}

static FilePath androidUserHome()
{
    const QString userHome = Utils::qtcEnvironmentVariable("ANDROID_USER_HOME");
    if (!userHome.isEmpty())
        return FilePath::fromUserInput(userHome);
    const QString sdkHome = Utils::qtcEnvironmentVariable("ANDROID_SDK_HOME");
    const FilePath base = sdkHome.isEmpty() ? Utils::FileUtils::homePath()
                                            : FilePath::fromUserInput(sdkHome);
    return base / ".android";
}

static FilePath avdFilePath()
{
    const QString avdHome = Utils::qtcEnvironmentVariable("ANDROID_AVD_HOME");
    if (!avdHome.isEmpty())
        return FilePath::fromUserInput(avdHome);
    return androidUserHome() / "avd";
}

static IDevice::Ptr createDeviceFromInfo(const CreateAvdInfo &info)
{
    if (info.apiLevel < 0) {
        qCWarning(androidDeviceLog) << "System image of the created AVD is nullptr";
        return IDevice::Ptr();
    }
    AndroidDevice *dev = new AndroidDevice;
    const Id deviceId = AndroidDevice::idFromAvdInfo(info);
    dev->setupId(IDevice::AutoDetected, deviceId);
    dev->setMachineType(IDevice::Emulator);
    dev->setDisplayName(info.name);
    dev->setDeviceState(IDevice::DeviceConnected);
    dev->setAvdPath(avdFilePath() / (info.name + ".avd"));
    dev->setExtraData(Constants::AndroidAvdName, info.name);
    dev->setExtraData(Constants::AndroidCpuAbi, {info.abi});
    dev->setExtraData(Constants::AndroidSdk, info.apiLevel);
    return IDevice::Ptr(dev);
}

class AndroidDeviceWidget : public IDeviceWidget
{
public:
    AndroidDeviceWidget(const IDevice::Ptr &device);

    void updateDeviceFromUi() final {}
    static QString dialogTitle();
    static bool messageDialog(const QString &msg, QMessageBox::Icon icon);
    static bool criticalDialog(const QString &error);
    static bool infoDialog(const QString &msg);
    static bool questionDialog(const QString &question);
};

static void setupWifiForDevice(const IDevice::Ptr &device)
{
    if (device->deviceState() != IDevice::DeviceReadyToUse) {
        AndroidDeviceWidget::infoDialog(
            Tr::tr("The device has to be connected with ADB debugging "
                   "enabled to use this feature."));
        return;
    }

    const auto androidDev = static_cast<const AndroidDevice *>(device.get());
    const QStringList adbSelector = Internal::adbSelector(androidDev->serialNumber());
    // prepare port
    QStringList args = adbSelector;
    args.append({"tcpip", wifiDevicePort});
    if (!runAdbCommand(args).success) {
        AndroidDeviceWidget::criticalDialog(
            Tr::tr("Opening connection port %1 failed.").arg(wifiDevicePort));
        return;
    }

    QTimer::singleShot(2000, Core::ICore::dialogParent(), [adbSelector] {
        // Get device IP address
        QStringList args = adbSelector;
        args.append({"shell", "ip", "route"});
        const SdkToolResult ipRes = runAdbCommand(args);
        if (!ipRes.success) {
            AndroidDeviceWidget::criticalDialog(
                Tr::tr("Retrieving the device IP address failed."));
            return;
        }

        // Expected output from "ip route" is:
        // 192.168.1.0/24 dev wlan0 proto kernel scope link src 192.168.1.190
        // where the ip of interest is at the end of the line
        const QStringList ipParts = ipRes.stdOut.split(" ");
        QString ip;
        if (!ipParts.isEmpty()) {
            ip = ipParts.last();
        }
        if (!ipRegex.match(ipParts.last()).hasMatch()) {
            AndroidDeviceWidget::criticalDialog(
                Tr::tr("The retrieved IP address is invalid."));
            return;
        }

        // Connect to device
        args = adbSelector;
        args.append({"connect", QString("%1:%2").arg(ip).arg(wifiDevicePort)});
        if (!runAdbCommand(args).success) {
            AndroidDeviceWidget::criticalDialog(
                Tr::tr("Connecting to the device IP \"%1\" failed.").arg(ip));
            return;
        }
    });
}

AndroidDeviceWidget::AndroidDeviceWidget(const IDevice::Ptr &device)
    : IDeviceWidget(device)
{
    const auto dev = std::static_pointer_cast<AndroidDevice>(device);
    const auto formLayout = new QFormLayout(this);
    formLayout->setFormAlignment(Qt::AlignLeft);
    formLayout->setContentsMargins(0, 0, 0, 0);
    setLayout(formLayout);
    formLayout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    formLayout->addRow(Tr::tr("Device name:"), new QLabel(dev->displayName()));
    formLayout->addRow(Tr::tr("Device type:"), new QLabel(dev->deviceTypeName()));

    const auto serialNumberLabel = new QLabel;
    formLayout->addRow(Tr::tr("Serial number:"), serialNumberLabel);

    const auto abisLabel = new QLabel;
    formLayout->addRow(Tr::tr("CPU architecture:"), abisLabel);

    const auto osLabel = new QLabel;
    formLayout->addRow(Tr::tr("OS version:"), osLabel);

    QLabel *authorizedLabel = nullptr;
    if (dev->machineType() == IDevice::Hardware) {
        authorizedLabel = new QLabel;
        formLayout->addRow(Tr::tr("Authorized:"), authorizedLabel);
    }

    if (dev->machineType() == IDevice::Emulator) {
        const QString targetName = dev->androidTargetName();
        formLayout->addRow(Tr::tr("Android target flavor:"), new QLabel(targetName));
        formLayout->addRow(Tr::tr("SD card size:"), new QLabel(dev->sdcardSize()));
        formLayout->addRow(Tr::tr("Skin type:"), new QLabel(dev->skinName()));
        const QString openGlStatus = dev->openGLStatus();
        formLayout->addRow(Tr::tr("OpenGL status:"), new QLabel(openGlStatus));
    }

    // An emulator gets its serial once it is up, and a hardware device reports
    // its properties only once it is authorized, so refresh the labels then.
    const auto updateLabels = [=] {
        const QString serialNumber = dev->serialNumber();
        serialNumberLabel->setText(serialNumber.isEmpty() ? Tr::tr("Unknown") : serialNumber);
        abisLabel->setText(dev->supportedAbis().join(", "));
        osLabel->setText(QString("%1 (SDK %2)").arg(dev->androidVersion()).arg(dev->sdkLevel()));
        if (authorizedLabel) {
            authorizedLabel->setText(dev->deviceState() == IDevice::DeviceReadyToUse
                                         ? Tr::tr("Yes")
                                         : Tr::tr("No"));
        }
    };
    updateLabels();
    connect(DeviceManager::instance(), &DeviceManager::deviceUpdated, this,
            [updateLabels, dev](Id updatedId) {
                if (updatedId == dev->id())
                    updateLabels();
            });

    installMarkSettingsDirtyTriggerRecursively(this);
}

QString AndroidDeviceWidget::dialogTitle()
{
    return Tr::tr("Android Device Manager");
}

bool AndroidDeviceWidget::messageDialog(const QString &msg, QMessageBox::Icon icon)
{
    qCDebug(androidDeviceLog) << msg;
    QMessageBox box(Core::ICore::dialogParent());
    box.QDialog::setWindowTitle(dialogTitle());
    box.setText(msg);
    box.setIcon(icon);
    box.setWindowFlag(Qt::WindowTitleHint);
    return box.exec();
}

bool AndroidDeviceWidget::criticalDialog(const QString &error)
{
    return messageDialog(error, QMessageBox::Critical);
}

bool AndroidDeviceWidget::infoDialog(const QString &message)
{
    return messageDialog(message, QMessageBox::Information);
}

bool AndroidDeviceWidget::questionDialog(const QString &question)
{
    QMessageBox box(Core::ICore::dialogParent());
    box.QDialog::setWindowTitle(dialogTitle());
    box.setText(question);
    box.setIcon(QMessageBox::Question);
    QPushButton *YesButton = box.addButton(QMessageBox::Yes);
    box.addButton(QMessageBox::No);
    box.setWindowFlag(Qt::WindowTitleHint);
    box.exec();

    if (box.clickedButton() == YesButton)
        return true;
    return false;
}

AndroidDevice::AndroidDevice()
    : d(new AndroidDevicePrivate)
{
    setupId(IDevice::AutoDetected, Constants::ANDROID_DEVICE_ID);
    setType(Constants::ANDROID_DEVICE_TYPE);
    setDefaultDisplayName(Tr::tr("Run on Android"));
    setDisplayType(Tr::tr("Android"));
    setMachineType(IDevice::Hardware);
    setOsType(OsType::OsTypeOtherUnix);
    // Also set in fromMap() for restored devices; needed here so that
    // auto-detected devices (which never go through fromMap()) can be debugged.
    setFreePorts(PortList::fromString(defaultFreePorts));

    addDeviceAction({Tr::tr("Refresh"), [](const IDevice::Ptr &device) {
        updateDeviceState(device);
    }});

    d->m_accessData = std::make_shared<AccessData>();
    *d->m_accessData->adbToolPath.writeLocked() = AndroidConfig::adbToolPath();
    QObject::connect(
        AndroidConfigurations::instance(), &AndroidConfigurations::sdkLocationChanged, this, [this] {
            *d->m_accessData->adbToolPath.writeLocked() = AndroidConfig::adbToolPath();
        });
}

AndroidDevice::~AndroidDevice()
{
    delete d;
}

void AndroidDevice::addActionsIfNotFound()
{
    static const QString startAvdAction = Tr::tr("Start AVD");
    static const QString eraseAvdAction = Tr::tr("Erase AVD");
    static const QString avdArgumentsAction = Tr::tr("AVD Arguments");
    static const QString setupWifi = Tr::tr("Set up Wi-Fi");

    bool hasStartAction = false;
    bool hasEraseAction = false;
    bool hasAvdArgumentsAction = false;
    bool hasSetupWifi = false;

    for (const DeviceAction &item : deviceActions()) {
        if (item.display == startAvdAction)
            hasStartAction = true;
        else if (item.display == eraseAvdAction)
            hasEraseAction = true;
        else if (item.display == avdArgumentsAction)
            hasAvdArgumentsAction = true;
        else if (item.display == setupWifi)
            hasSetupWifi = true;
    }

    if (machineType() == Emulator) {
        if (!hasStartAction) {
            addDeviceAction({startAvdAction, [](const IDevice::Ptr &device) {
                static_cast<AndroidDevice *>(device.get())->startAvd();
            }});
        }

        if (!hasEraseAction) {
            addDeviceAction({eraseAvdAction, [](const IDevice::Ptr &device) {
                s_instance->eraseAvd(device);
            }});
        }

        if (!hasAvdArgumentsAction) {
            addDeviceAction({avdArgumentsAction, [](const IDevice::Ptr &) {
                setEmulatorArguments();
            }});
        }
    } else if (machineType() == Hardware && !ipRegex.match(id().toString()).hasMatch()) {
        if (!hasSetupWifi) {
            addDeviceAction({setupWifi, [](const IDevice::Ptr &device) {
                setupWifiForDevice(device);
            }});
        }
    }
}

void AndroidDevice::fromMap(const Store &map)
{
    IDevice::fromMap(map);
    initAvdSettings();
    // Add Actions for Emulator and hardware if not added already.
    // This is needed because actions for Emulators and physical devices are not the same.
    addActionsIfNotFound();
    setFreePorts(PortList::fromString(defaultFreePorts));
    *d->m_accessData->serialNumber.writeLocked()
        = extraData(Constants::AndroidSerialNumber).toString();
}

IDevice::Ptr AndroidDevice::create()
{
    return IDevice::Ptr(new AndroidDevice);
}

AndroidDeviceInfo AndroidDevice::androidDeviceInfoFromDevice(const IDevice::ConstPtr &dev)
{
    QTC_ASSERT(dev, return {});
    AndroidDeviceInfo info;
    info.state = dev->deviceState();
    info.avdName = dev->extraData(Constants::AndroidAvdName).toString();
    info.serialNumber = dev->extraData(Constants::AndroidSerialNumber).toString();
    info.cpuAbi = dev->extraData(Constants::AndroidCpuAbi).toStringList();
    info.avdPath = FilePath::fromSettings(dev->extraData(Constants::AndroidAvdPath));
    info.sdk = dev->extraData(Constants::AndroidSdk).toInt();
    info.type = dev->machineType();
    return info;
}

static Id androidDeviceId(const QString &suffix)
{
    return Id(Constants::ANDROID_DEVICE_ID).withSuffix(':').withSuffix(suffix);
}

Id AndroidDevice::idFromDeviceInfo(const AndroidDeviceInfo &info)
{
    return androidDeviceId(info.type == IDevice::Hardware ? info.serialNumber : info.avdName);
}

Id AndroidDevice::idFromAvdInfo(const CreateAvdInfo &info)
{
    return androidDeviceId(info.name);
}

QStringList AndroidDevice::supportedAbis() const
{
    return extraData(Constants::AndroidCpuAbi).toStringList();
}

bool AndroidDevice::canSupportAbis(const QStringList &abis) const
{
    // If the list is empty, no valid decision can be made, this means something is wrong
    // somewhere, but let's not stop deployment.
    QTC_ASSERT(!abis.isEmpty(), return true);

    const QStringList ourAbis = supportedAbis();
    QTC_ASSERT(!ourAbis.isEmpty(), return false);

    for (const QString &abi : abis)
        if (ourAbis.contains(abi))
            return true; // it's enough if only one abi match is found

    // A physical device's list of runnable ABIs includes 32-bit ABIs in
    // ro.product.cpu.abilist. An AVD's config.ini lists only the primary.
    if (machineType() == IDevice::Hardware)
        return false;

    // If no exact match is found, let's take ABI backward compatibility into account
    // https://developer.android.com/ndk/guides/abis#android-platform-abi-support
    // arm64 usually can run {arm, armv7}, x86 can support {arm, armv7}, and 64-bit devices
    // can support their 32-bit variants.
    using namespace ProjectExplorer::Constants;
    const bool isTheirsArm = abis.contains(ANDROID_ABI_ARMEABI)
                                || abis.contains(ANDROID_ABI_ARMEABI_V7A);
    // The primary ABI at the first index
    const bool oursSupportsArm = ourAbis.first() == ANDROID_ABI_ARM64_V8A
                                || ourAbis.first() == ANDROID_ABI_X86;
    // arm64 and x86 can run armv7 and arm
    if (isTheirsArm && oursSupportsArm)
        return true;
    // x64 can run x86
    if (ourAbis.first() == ANDROID_ABI_X86_64 && abis.contains(ANDROID_ABI_X86))
        return true;

    return false;
}

bool AndroidDevice::canHandleDeployments() const
{
    // If hardware and disconned, it wouldn't be possilbe to start it, unlike an emulator
    if (machineType() == Hardware && deviceState() == DeviceDisconnected)
        return false;
    return true;
}

QString AndroidDevice::serialNumber() const
{
    // Device events write the serial before announcing a state, so the
    // cache is current; do not fall back to querying adb here.
    return extraData(Constants::AndroidSerialNumber).toString();
}

QString AndroidDevice::avdName() const
{
    return extraData(Constants::AndroidAvdName).toString();
}

AndroidDevice::ConstPtr AndroidDevice::asReady(const IDeviceConstPtr &device)
{
    if (!device || device->type() != Constants::ANDROID_DEVICE_TYPE
        || device->deviceState() != IDevice::DeviceReadyToUse) {
        return {};
    }
    return std::dynamic_pointer_cast<const AndroidDevice>(device);
}

QString AndroidDevice::displayNameWithSerial() const
{
    const QString serial = serialNumber();
    return serial.isEmpty() ? displayName() : QString("%1 (%2)").arg(displayName(), serial);
}

int AndroidDevice::sdkLevel() const
{
    return extraData(Constants::AndroidSdk).toInt();
}

FilePath AndroidDevice::avdPath() const
{
    return FilePath::fromSettings(extraData(Constants::AndroidAvdPath));
}

void AndroidDevice::setAvdPath(const FilePath &path)
{
    setExtraData(Constants::AndroidAvdPath, path.toSettings());
    initAvdSettings();
}

QString AndroidDevice::androidVersion() const
{
    return androidNameForApiLevel(sdkLevel());
}

QString AndroidDevice::deviceTypeName() const
{
    if (machineType() == Emulator)
        return Tr::tr("Emulator for \"%1\"").arg(avdSettings()->value("hw.device.name").toString());
    return Tr::tr("Physical device");
}

QString AndroidDevice::skinName() const
{
    const QString skin = avdSettings()->value("skin.name").toString();
    return skin.isEmpty() ? Tr::tr("None", "No skin") : skin;
}

QString AndroidDevice::androidTargetName() const
{
    const QString target = avdSettings()->value("tag.display").toString();
    return target.isEmpty() ? Tr::tr("Unknown") : target;
}

QString AndroidDevice::sdcardSize() const
{
    const QString size = avdSettings()->value("sdcard.size").toString();
    return size.isEmpty() ? Tr::tr("Unknown") : size;
}

QString AndroidDevice::openGLStatus() const
{
    const QString openGL = avdSettings()->value("hw.gpu.enabled").toString();
    return openGL.isEmpty() ? Tr::tr("Unknown") : openGL;
}

static ExecutableItem startAvdAsyncRecipe(const QString &avdName,
                                          AvdWindow window = AvdWindow::Own);

void AndroidDevice::startAvd()
{
    const Storage<QString> serialNumberStorage;

    const Group recipe {
        serialNumberStorage,
        startAvdRecipe(avdName(), serialNumberStorage)
    };

    d->m_taskTreeRunner.start(recipe);
}

void AndroidDevice::startAvdAsync()
{
    d->m_taskTreeRunner.start(Group{startAvdAsyncRecipe(avdName())});
}

IDevice::DeviceInfo AndroidDevice::deviceInformation() const
{
    return IDevice::DeviceInfo();
}

IDeviceWidget *AndroidDevice::createWidget()
{
    return new AndroidDeviceWidget(shared_from_this());
}

ExecutableItem AndroidDevice::signalOperationRecipeImpl(
    const SignalOperationData &data, const Storage<Result<>> &resultStorage) const
{
    struct InternalStorage {
        FilePath adbPath = AndroidConfig::adbToolPath();
        QString runAs = {};
    };

    const Storage<InternalStorage> storage;

    const auto onSetup = [data, resultStorage] {
        if (data.mode == SignalOperationMode::KillByPath) {
            *resultStorage = ResultError(
                "The android signal operation does not support killing by filepath.");
            return SetupResult::StopWithError;
        }
        return SetupResult::Continue;
    };

    const auto onCatSetup = [storage, data](Process &process) {
        process.setCommand({storage->adbPath, {"shell", "cat", QString("/proc/%1/cmdline").arg(data.pid)}});
    };
    const auto onCatDone = [storage, resultStorage, data](const Process &process, DoneWith result) {
        if (result == DoneWith::Success) {
            storage->runAs = process.stdOut();
            if (!storage->runAs.isEmpty())
                return true;
            *resultStorage = ResultError("Cannot find User for process: " + QString::number(data.pid));
        } else if (result == DoneWith::Error) {
            QString result = " adb process exit code: " + QString::number(process.exitCode());
            const QString adbError = process.errorString();
            if (!adbError.isEmpty())
                result += " adb process error: " + adbError;
            *resultStorage = ResultError(result);
        } else {
            *resultStorage = ResultError("adb process timed out");
        }
        return false;
    };

    const auto onKillSetup = [storage, data](Process &process) {
        const int signal = data.mode == SignalOperationMode::KillByPid ? 9 : 2;
        process.setCommand({storage->adbPath, {"shell", "run-as", storage->runAs, "kill",
                                               QString("-%1").arg(signal), QString::number(data.pid)}});
    };
    const auto onKillDone = [storage, resultStorage, data](const Process &process, DoneWith result) {
        if (result == DoneWith::Error) {
            *resultStorage = ResultError("Cannot kill process: " + QString::number(data.pid)
                                         + process.stdErr());
        } else if (result == DoneWith::Cancel) {
            *resultStorage = ResultError("adb process timed out");
        }
    };

    return Group {
        storage,
        onGroupSetup(onSetup),
        ProcessTask(onCatSetup, onCatDone).withTimeout(5s),
        ProcessTask(onKillSetup, onKillDone).withTimeout(5s)
    };
}

ExecutableItem AndroidDevice::portsGatheringRecipe(const Storage<PortsOutputData> &output) const
{
    const Storage<QString> serialNumberStorage;
    const Storage<PortsInputData> input;

    const auto hasSerialNumber = [this, serialNumberStorage] {
        *serialNumberStorage = extraData(Constants::AndroidSerialNumber).toString();
        return !serialNumberStorage->isEmpty();
    };

    const auto onSerialNumberSetup = [this, input, serialNumberStorage] {
        const CommandLine cmd{AndroidConfig::adbToolPath(),
                              {adbSelector(*serialNumberStorage), "shell" , "netstat", "-a", "-n" }};
        *input = {freePorts(), cmd};
    };

    return Group {
        serialNumberStorage,
        input,
        If (!QSyncTask(hasSerialNumber)) >> Then {
            serialNumberRecipe(avdName(), serialNumberStorage),
        },
        QSyncTask(onSerialNumberSetup),
        portsFromProcessRecipe(input, output)
    };
}

QUrl AndroidDevice::toolControlChannel(const ControlChannelHint &) const
{
    QUrl url;
    url.setScheme(urlTcpScheme());
    QString deviceSerialNumber = serialNumber();
    const int colonPos = deviceSerialNumber.indexOf(QLatin1Char(':'));
    if (colonPos > 0) {
        // When wireless debugging is used then the device serial number will include a port number
        // The port number must be removed to form a valid hostname
        deviceSerialNumber.truncate(colonPos);
    }
    url.setHost(deviceSerialNumber);
    return url;
}

void AndroidDevice::updateSerialNumber(const QString &serial)
{
    setExtraData(Constants::AndroidSerialNumber, serial);
    *d->m_accessData->serialNumber.writeLocked() = serial;
}

ProcessInterface *AndroidDevice::createProcessInterface() const
{
    // Just "more or less" so that the generic things in UnixDeviceFileAccess work
    const FilePath adbToolPath = *d->m_accessData->adbToolPath.readLocked();
    const QString serialNumber = *d->m_accessData->serialNumber.readLocked();
    const auto wrapCommandLine =
        [adbToolPath, serialNumber](const ProcessSetupData &setupData, const QString &pidMarker,
                                    const QString & /*exitCodeTemplate*/)
        -> Result<CommandLine> {
        CommandLine cmd(adbToolPath);
        cmd.addArgs({"-s", serialNumber, "shell"});
        CommandLine inner("echo", {pidMarker.arg("1234")}); // dummy PID
        if (!setupData.rawWorkingDirectory().isEmpty())
            inner.addCommandLineWithAnd({"cd", {setupData.rawWorkingDirectory().path()}});
        inner.addCommandLineWithAnd(setupData.m_commandLine);
        cmd.addCommandLineAsSingleArg(inner);
        return cmd;
    };

    const auto controlSignal = [](ControlSignal, qint64) {
        // we don't have a separate process on the device, nothing to do here
    };

    auto *processInterface = new WrappedProcessInterface(wrapCommandLine, controlSignal);

    return processInterface;
}

QSettings *AndroidDevice::avdSettings() const
{
    return d->m_avdSettings.get();
}

void AndroidDevice::initAvdSettings()
{
    const FilePath configPath = avdPath().resolvePath(QStringLiteral("config.ini"));
    d->m_avdSettings.reset(new QSettings(configPath.toFSPathString(), QSettings::IniFormat));
}

void AndroidDevice::updateDeviceFileAccess()
{
    DeviceState state = deviceState();
    if (state == IDevice::DeviceReadyToUse) {
        if (!d->m_fallbackFileAccess && !d->m_fileAccess) {
            d->m_fileAccess = std::make_shared<CmdBridge::FileAccess>();
            CmdBridge::FileAccess::DeployResult initResult
                = d->m_fileAccess->deployAndInit(Core::ICore::libexecPath(), rootPath(), {});
            if (initResult) {
                setFileAccess(d->m_fileAccess);
            } else {
                d->m_fileAccess.reset();
                d->m_fallbackFileAccess = std::make_shared<AndroidFileAccess>(d->m_accessData);
                setFileAccess(d->m_fallbackFileAccess);
            }
        }
    } else {
        setFileAccess(nullptr);
        d->m_fallbackFileAccess.reset();
        d->m_fileAccess.reset();
    }
}

static QHash<QString, Id> s_trackedAvdSerialIds;

static void routeEmulatorEvent(const QString &serial, const Id &avdId,
                               IDevice::DeviceState state)
{
    // Update the serial before the state change is announced.
    if (IDevice::Ptr dev = DeviceManager::find(avdId)) {
        AndroidDevice *androidDev = static_cast<AndroidDevice *>(dev.get());
        if (QTC_GUARD(androidDev))
            androidDev->updateSerialNumber(serial);
        if (dev->deviceState() != state)
            qCDebug(androidDeviceLog, "Device id \"%s\" changed its state.",
                    avdId.toString().toUtf8().data());
    }
    DeviceManager::setDeviceState(avdId, state);
    updateDeviceFileAccess(avdId);
}

static void startAvdDetached(QPromise<void> &promise, const CommandLine &avdCommand)
{
    qCDebug(androidDeviceLog).noquote() << "Running command (startAvdDetached):" << avdCommand.toUserOutput();
    if (!Process::startDetached(avdCommand, {}, DetachedChannelMode::Discard))
        promise.future().cancel();
}

static CommandLine avdCommand(const QString &avdName, bool is32BitUserSpace, AvdWindow window)
{
    CommandLine cmd(AndroidConfig::emulatorToolPath());
    if (is32BitUserSpace)
        cmd.addArg("-force-32bit");
    cmd.addArgs(AndroidConfig::emulatorArgs(), CommandLine::Raw);
    if (window == AvdWindow::EmulatorView)
        cmd.addArg("-no-window");
    cmd.addArgs({"-avd", avdName});
    return cmd;
}

static ExecutableItem startAvdAsyncRecipe(const QString &avdName, AvdWindow window)
{
    const Storage<bool> is32Storage;

    const auto onSetup = [] {
        const FilePath emulatorPath = AndroidConfig::emulatorToolPath();
        if (emulatorPath.exists())
            return SetupResult::Continue;

        QMessageBox::critical(Core::ICore::dialogParent(), Tr::tr("Emulator Tool Is Missing"),
                              Tr::tr("Install the missing emulator tool (%1) to the "
                                     "installed Android SDK.").arg(emulatorPath.displayName()));
        return SetupResult::StopWithError;
    };

    const auto onGetConfSetup = [](Process &process) {
        if (!HostOsInfo::isLinuxHost() || QSysInfo::WordSize != 32)
            return SetupResult::StopWithSuccess; // is64

        process.setCommand({"getconf", {"LONG_BIT"}});
        return SetupResult::Continue;
    };
    const auto onGetConfDone = [is32Storage](const Process &process, DoneWith result) {
        if (result == DoneWith::Success)
            *is32Storage = process.allOutput().trimmed() == "32";
        else
            *is32Storage = true;
        return true;
    };

    const auto onAvdSetup = [avdName, is32Storage, window](Async<void> &async) {
        async.setConcurrentCallData(startAvdDetached, avdCommand(avdName, *is32Storage, window));
#ifdef ANDROID_EMULATOR_VIEW
        setLaunchedWithoutWindow(avdName, window == AvdWindow::EmulatorView);
        if (window == AvdWindow::EmulatorView)
            showAndroidEmulator(avdName);
#endif
    };
    const auto onAvdDone = [avdName] {
        QMessageBox::critical(Core::ICore::dialogParent(), Tr::tr("AVD Start Error"),
                              Tr::tr("Failed to start AVD emulator for \"%1\" device.").arg(avdName));
    };

    return Group {
        is32Storage,
        onGroupSetup(onSetup),
        ProcessTask(onGetConfSetup, onGetConfDone),
        AsyncTask<void>(onAvdSetup, onAvdDone, CallDoneFlag::OnError)
    };
}

static ExecutableItem isAvdBootedRecipe(const Storage<QString> &serialNumberStorage)
{
    const auto onSetup = [serialNumberStorage](Process &process) {
        const CommandLine cmd{AndroidConfig::adbToolPath(),
                              {adbSelector(*serialNumberStorage),
                               "shell", "getprop", "init.svc.bootanim"}};
        qCDebug(androidDeviceLog).noquote() << "Running command (isAvdBooted):" << cmd.toUserOutput();
        process.setCommand(cmd);
    };
    const auto onDone = [](const Process &process, DoneWith result) {
        return result == DoneWith::Success && process.allOutput().trimmed() == "stopped";
    };
    return ProcessTask(onSetup, onDone);
}

static ExecutableItem waitForAvdRecipe(const QString &avdName, const Storage<QString> &serialNumberStorage)
{
    const Storage<QStringList> outputStorage;
    const Storage<bool> stopStorage;

    const auto onIsConnectedDone = [stopStorage, outputStorage, serialNumberStorage] {
        const QString serialNumber = *serialNumberStorage;
        for (const QString &line : std::as_const(*outputStorage)) {
            // skip the daemon logs
            if (!line.startsWith("* daemon") && line.left(line.indexOf('\t')).trimmed() == serialNumber)
                return DoneResult::Error;
        }
        serialNumberStorage->clear();
        *stopStorage = true;
        return DoneResult::Success;
    };

    const auto onWaitForBootedDone = [stopStorage] { return !*stopStorage; };

    return Group {
        Forever {
            stopOnSuccess,
            serialNumberRecipe(avdName, serialNumberStorage),
            timeoutTask(100ms)
        }.withTimeout(30s),
        Forever {
            stopStorage,
            stopOnSuccess,
            isAvdBootedRecipe(serialNumberStorage),
            timeoutTask(100ms),
            Group {
                outputStorage,
                AndroidConfig::devicesCommandOutputRecipe(outputStorage),
                onGroupDone(onIsConnectedDone, CallDoneFlag::OnSuccess)
            },
            onGroupDone(onWaitForBootedDone)
        }.withTimeout(120s)
    };
}

/*!
    Returns whether a run on the AVD \a avdName shows its emulator in Qt
    Creator: when the Android settings ask for that, and when Qt Creator
    started the emulator without a window of its own, which it then has
    nowhere else.
*/
bool showsEmulatorInCreator(const QString &avdName)
{
#ifdef ANDROID_EMULATOR_VIEW
    return AndroidConfig::showEmulatorsInCreator() || wasLaunchedWithoutWindow(avdName);
#else
    Q_UNUSED(avdName)
    return false;
#endif
}

/*!
    Starts the emulator for \a avdName unless it is running, and waits until it
    has booted. With \a window set to \c AvdWindow::EmulatorView, the emulator
    shows its screen in the emulator view instead of in a window of its own,
    if the Android settings ask for that.
*/
ExecutableItem startAvdRecipe(const QString &avdName, const Storage<QString> &serialNumberStorage,
                              AvdWindow window)
{
    if (!AndroidConfig::showEmulatorsInCreator())
        window = AvdWindow::Own;
    const auto onDone = [avdName, serialNumberStorage] {
        if (serialNumberStorage->isEmpty())
            return;
        const Id avdId = androidDeviceId(avdName);
        if (!DeviceManager::find(avdId))
            return;
        s_trackedAvdSerialIds.insert(*serialNumberStorage, avdId);
        routeEmulatorEvent(*serialNumberStorage, avdId, IDevice::DeviceReadyToUse);
    };
    return Group {
        If (serialNumberRecipe(avdName, serialNumberStorage)
            || startAvdAsyncRecipe(avdName, window)) >> Then {
            waitForAvdRecipe(avdName, serialNumberStorage)
        } >> Else {
            errorItem
        },
        onGroupDone(onDone, CallDoneFlag::OnSuccess)
    };
}

static void handleDevicesListChange(const QString &event)
{
    const QStringList serialBits = event.split('\t');
    if (serialBits.size() < 2)
        return;

    // Sample output of adb track-devices, the first 4 digits are for state type
    // and sometimes 4 zeros are reported as part for the serial number.
    // 00546db0e8d7 authorizing
    // 00546db0e8d7 device
    // 0000001711201JEC207789 offline
    // emulator-5554 device
    QString dirtySerial = serialBits.first().trimmed();
    if (dirtySerial.startsWith("0000"))
        dirtySerial = dirtySerial.mid(4);
    if (dirtySerial.startsWith("00"))
        dirtySerial = dirtySerial.mid(4);
    const bool isEmulator = dirtySerial.startsWith("emulator");

    const QString &serial = dirtySerial;
    const QString stateStr = serialBits.at(1).trimmed();

    IDevice::DeviceState state;
    if (stateStr == "device")
        state = IDevice::DeviceReadyToUse;
    else if (stateStr == "offline")
        state = IDevice::DeviceDisconnected;
    else
        state = IDevice::DeviceConnected;

    if (isEmulator) {
        // A disconnect forgets the serial; take() still hands out a known
        // id so the disconnect itself gets routed.
        const bool disconnected = state == IDevice::DeviceDisconnected;
        const Id avdId = disconnected ? s_trackedAvdSerialIds.take(serial)
                                      : s_trackedAvdSerialIds.value(serial);
        if (avdId.isValid()) {
            routeEmulatorEvent(serial, avdId, state);
        } else if (!disconnected && !s_trackedAvdSerialIds.contains(serial)) {
            const Storage<QString> name;
            GlobalTaskTree::start({
                name,
                onGroupSetup([serial] { s_trackedAvdSerialIds.insert(serial, Id()); }),
                emulatorNameRecipe(serial, name),
                onGroupDone([serial, state, name] {
                    if (!s_trackedAvdSerialIds.contains(serial)
                        || s_trackedAvdSerialIds.value(serial).isValid())
                        return;
                    if (name->isEmpty()) {
                        s_trackedAvdSerialIds.remove(serial);
                        return;
                    }
                    const Id avdId = androidDeviceId(*name);
                    s_trackedAvdSerialIds.insert(serial, avdId);
                    routeEmulatorEvent(serial, avdId, state);
                })
            });
        }
    } else {
        const Id id = androidDeviceId(serial);
        QString displayName = AndroidConfig::getProductModel(serial);
        // Check if the device is connected via WiFi. A sample serial of such devices can be
        // like: "192.168.1.190:5555"
        static const auto ipRegex = QRegularExpression(ipRegexStr + QStringLiteral(":(\\d{1,5})"));
        if (ipRegex.match(serial).hasMatch())
            displayName += QLatin1String(" (WiFi)");

        IDevice::Ptr dev = DeviceManager::find(id);
        // DeviceManager doesn't seem to have a way to directly update the name, if the name
        // of the device has changed, remove it and register it again with the new name.
        if (dev && dev->displayName() != displayName) {
            DeviceManager::removeDevice(id);
            dev = nullptr;
        }
        if (dev) {
            if (state == IDevice::DeviceReadyToUse
                && dev->deviceState() != IDevice::DeviceReadyToUse) {
                updateHardwareDeviceProperties(dev, serial);
            }
            dev->setDeviceState(state);
        } else {
            AndroidDevice::Ptr newDev = std::make_shared<AndroidDevice>();
            newDev->setupId(IDevice::AutoDetected, id);
            newDev->setDisplayName(displayName);
            newDev->setMachineType(IDevice::Hardware);
            newDev->setDeviceState(state);

            newDev->updateSerialNumber(serial);
            if (state == IDevice::DeviceReadyToUse)
                updateHardwareDeviceProperties(newDev, serial);

            qCDebug(androidDeviceLog, "Registering new Android device id \"%s\".",
                    newDev->id().toString().toUtf8().data());
            DeviceManager::addDevice(newDev);
        }
        updateDeviceFileAccess(id);
    }
}

static void modifyManufacturerTag(const FilePath &avdPath, TagModification modification)
{
    if (!avdPath.exists())
        return;

    const FilePath configFilePath = avdPath / "config.ini";
    const Result<QByteArray> res = configFilePath.fileContents();
    if (!res)
        return;

    FileSaver saver(configFilePath);
    QTextStream textStream(normalizeNewlines(*res));
    while (!textStream.atEnd()) {
        QString line = textStream.readLine();
        if (line.contains("hw.device.manufacturer")) {
            if (modification == Uncomment)
                line.replace("#", "");
            else
                line.prepend("#");
        }
        line.append("\n");
        saver.write(line.toUtf8());
    }
    saver.finalize();
}

static void handleAvdListChange(const AndroidDeviceInfoList &avdList)
{
    QList<Id> existingAvds;
    for (int i = 0; i < DeviceManager::deviceCount(); ++i) {
        const IDevice::ConstPtr dev = DeviceManager::deviceAt(i);
        const bool isEmulator = dev->machineType() == IDevice::Emulator;
        if (isEmulator && dev->type() == Constants::ANDROID_DEVICE_TYPE)
            existingAvds.append(dev->id());
    }

    QList<Id> connectedDevs;
    for (const AndroidDeviceInfo &item : avdList) {
        const Id deviceId = AndroidDevice::idFromDeviceInfo(item);
        const QString displayName = displayNameFromInfo(item);
        IDevice::Ptr dev = DeviceManager::find(deviceId);
        if (dev) {
            const auto androidDev = static_cast<const AndroidDevice *>(dev.get());
            // DeviceManager doesn't seem to have a way to directly update the name, if the name
            // of the device has changed, remove it and register it again with the new name.
            // Also account for the case of an AVD registered through old QC which might have
            // invalid data by checking if the avdPath is not empty.
            if (dev->displayName() != displayName || androidDev->avdPath().isEmpty()) {
                DeviceManager::removeDevice(dev->id());
                dev = nullptr;
            }
        }
        if (!dev) {
            AndroidDevice::Ptr newDev = std::make_shared<AndroidDevice>();
            newDev->setupId(IDevice::AutoDetected, deviceId);
            newDev->setDisplayName(displayName);
            newDev->setMachineType(item.type);
            newDev->setDeviceState(item.state);

            newDev->setExtraData(Constants::AndroidAvdName, item.avdName);
            newDev->setExtraData(Constants::AndroidSerialNumber, item.serialNumber);
            newDev->setExtraData(Constants::AndroidCpuAbi, item.cpuAbi);
            newDev->setExtraData(Constants::AndroidSdk, item.sdk);
            newDev->setAvdPath(item.avdPath);

            qCDebug(
                androidDeviceLog,
                "Registering new Android device id \"%s\".",
                newDev->id().toString().toUtf8().data());
            DeviceManager::addDevice(newDev);
            dev = newDev;
        }
        connectedDevs.append(dev->id());
        // The cached serial can be stale (emulators reuse ports): use the
        // live mapping and write it back.
        auto androidDevice = qobject_cast<AndroidDevice *>(dev.get());
        QTC_ASSERT(androidDevice, continue);
        const QString serial = s_trackedAvdSerialIds.key(androidDevice->id());
        androidDevice->updateSerialNumber(serial);
        // The path set when the AVD was created is only a guess, avdmanager
        // reports the real one.
        if (!item.avdPath.isEmpty() && androidDevice->avdPath() != item.avdPath)
            androidDevice->setAvdPath(item.avdPath);
        // Device events own a running AVD's state. A stopped one is just connected.
        if (serial.isEmpty())
            DeviceManager::setDeviceState(dev->id(), IDevice::DeviceConnected);
    }

    // Remove AVDs that no longer exist from Qt Creator's device list.
    for (const Id &id : existingAvds) {
        if (!connectedDevs.contains(id)) {
            qCDebug(androidDeviceLog, "Removing AVD id \"%s\" because it no longer exists.",
                    id.toString().toUtf8().data());
            DeviceManager::removeDevice(id);
        }
    }
    // update the device file access for "connected" AVDs
    for (const Id &deviceId : std::as_const(connectedDevs))
        updateDeviceFileAccess(deviceId);
}

AndroidDeviceManagerInstance::AndroidDeviceManagerInstance()
{
    QTC_ASSERT(!s_instance, return);
    s_instance = this;

    const Storage<FilePaths> storage;

    const UntilIterator iterator([storage](int iteration) {
        return iteration == 0 || storage->count() > 0;
    });

    const auto onProcessSetup = [](Process &process) {
        const CommandLine cmd(AndroidConfig::avdManagerToolPath(), {"list", "avd"});
        qCDebug(androidDeviceLog).noquote() << "Running AVD Manager command:" << cmd.toUserOutput();
        process.setEnvironment(AndroidConfig::toolsEnvironment());
        process.setCommand(cmd);
    };
    const auto onProcessDone = [storage](const Process &process, DoneWith result) {
        const QString output = process.allOutput();
        if (result != DoneWith::Success) {
            qCDebug(androidDeviceLog)
                << "Avd list command failed" << output << AndroidConfig::sdkToolsVersion();
            return DoneResult::Error;
        }

        const auto parsedAvdList = parseAvdList(output);
        if (parsedAvdList.errorPaths.isEmpty()) {
            for (const FilePath &avdPath : std::as_const(*storage))
                modifyManufacturerTag(avdPath, Uncomment);
            storage->clear(); // Don't repeat anymore
            handleAvdListChange(parsedAvdList.avdList);
        } else {
            for (const FilePath &avdPath : parsedAvdList.errorPaths)
                modifyManufacturerTag(avdPath, CommentOut);
            storage->append(parsedAvdList.errorPaths);
        }
        return DoneResult::Success; // Repeat
    };

    // Currenly avdmanager tool fails to parse some AVDs because the correct
    // device definitions at devices.xml does not have some of the newest devices.
    // Particularly, failing because of tag "hw.device.manufacturer", thus removing
    // it would make paring successful. However, it has to be returned afterwards,
    // otherwise, Android Studio would give an error during parsing also. So this fix
    // aim to keep support for Qt Creator and Android Studio.

    m_avdListRecipe = For (iterator) >> Do {
        storage,
        ProcessTask(onProcessSetup, onProcessDone)
    };
}

void AndroidDeviceManagerInstance::setupDevicesWatcher()
{
    if (!AndroidConfig::adbToolPath().exists()) {
        qCDebug(androidDeviceLog) << "Cannot start ADB device watcher"
                                  <<  "because adb path does not exist.";
        return;
    }

    if (m_avdDeviceWatcherRunner.isRunning()) {
        qCDebug(androidDeviceLog) << "ADB device watcher is already running.";
        return;
    }

    const auto onSetup = [](Process &process) {
        const CommandLine command{AndroidConfig::adbToolPath(), {"track-devices"}};
        process.setCommand(command);
        process.setWorkingDirectory(command.executable().parentDir());
        process.setEnvironment(AndroidConfig::toolsEnvironment());
        process.setStdErrLineCallback([](const QString &error) {
            qCDebug(androidDeviceLog) << "ADB device watcher error" << error; });
        process.setStdOutLineCallback([](const QString &output) {
            handleDevicesListChange(output);
        });
    };
    const auto onDone = [](const Process &process, DoneWith result) {
        qCDebug(androidDeviceLog) << "ADB device watcher finished.";
        if (result != DoneWith::Error)
            return DoneResult::Error; // Stop the Forever loop.

        qCDebug(androidDeviceLog) << "ADB device watcher encountered an error:"
                                  << process.errorString();
        qCDebug(androidDeviceLog) << "Restarting the ADB device watcher now.";
        return DoneResult::Success; // Continue the Forever loop.
    };

    m_avdDeviceWatcherRunner.start({ Forever { ProcessTask(onSetup, onDone) } });

    // Setup AVD filesystem watcher to listen for changes when an avd is created/deleted,
    // or started/stopped
    m_avdFileSystemWatcher.addPath(avdFilePath().toFSPathString());
    connect(&m_avdFileSystemWatcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        if (!m_avdPathGuard.isLocked())
            updateAvdList();
    });
    // Call initial update
    updateAvdList();
}

void AndroidDeviceManagerInstance::eraseAvd(const IDevice::Ptr &device)
{
    if (!device)
        return;

    if (device->machineType() == IDevice::Hardware)
        return;

    const QString name = static_cast<const AndroidDevice *>(device.get())->avdName();
    const QString question
        = Tr::tr("Erase the Android AVD \"%1\"?\nThis cannot be undone.").arg(name);
    if (!AndroidDeviceWidget::questionDialog(question))
        return;

    qCDebug(androidDeviceLog) << QString("Erasing Android AVD \"%1\" from the system.").arg(name);
    m_removeAvdProcess.reset(new Process);
    const CommandLine command(AndroidConfig::avdManagerToolPath(), {"delete", "avd", "-n", name});
    qCDebug(androidDeviceLog).noquote() << "Running command (removeAvd):" << command.toUserOutput();
    m_removeAvdProcess->setEnvironment(AndroidConfig::toolsEnvironment());
    m_removeAvdProcess->setCommand(command);
    connect(m_removeAvdProcess.get(), &Process::done, this, [this, device] {
        const QString name = device->displayName();
        if (m_removeAvdProcess->result() == ProcessResult::FinishedWithSuccess) {
            qCDebug(androidDeviceLog, "Android AVD id \"%s\" removed from the system.",
                    qPrintable(name));
            // Remove the device from QtC after it's been removed using avdmanager.
            DeviceManager::removeDevice(device->id());
        } else {
            AndroidDeviceWidget::criticalDialog(Tr::tr("An error occurred while removing the "
                                                       "Android AVD \"%1\" using avdmanager tool.").arg(name));
        }
        m_removeAvdProcess.release()->deleteLater();
    });
    m_removeAvdProcess->start();
}

void setupDevicesWatcher()
{
    s_instance->setupDevicesWatcher();
}

void updateAvdList()
{
    if (AndroidConfig::adbToolPath().exists())
        s_instance->m_avdListRunner.start(s_instance->m_avdListRecipe);
}

Group createAvdRecipe(const Storage<std::optional<QString>> &errorStorage,
                      const CreateAvdInfo &info, bool force)
{
    struct GuardWrapper {
        GuardLocker locker = GuardLocker(s_instance->m_avdPathGuard);
        QByteArray buffer;
    };

    const Storage<GuardWrapper> storage;

    const auto onSetup = [storage, info, force](Process &process) {
        CommandLine cmd(AndroidConfig::avdManagerToolPath(), {"create", "avd", "-n", info.name});
        cmd.addArgs({"-k", info.sdkStylePath});
        if (info.sdcardSize > 0)
            cmd.addArgs({"-c", QString("%1M").arg(info.sdcardSize)});

        const QString deviceDef = info.deviceDefinition;
        if (!deviceDef.isEmpty() && deviceDef != "Custom")
            cmd.addArgs({"-d", deviceDef});

        if (force)
            cmd.addArg("-f");

        process.setProcessMode(ProcessMode::Writer);
        process.setEnvironment(AndroidConfig::toolsEnvironment());
        process.setCommand(cmd);
        process.setWriteData("yes\n"); // yes to "Do you wish to create a custom hardware profile"

        QByteArray *buffer = &storage->buffer;
        Process *processPtr = &process;

        QObject::connect(processPtr, &Process::readyReadStandardOutput, processPtr, [processPtr, buffer] {
            // This interaction is needed only if there is no "-d" arg for the avdmanager command.
            *buffer += processPtr->readAllRawStandardOutput();
            if (buffer->endsWith(QByteArray("]:"))) {
                // truncate to last line
                const int index = buffer->lastIndexOf('\n');
                if (index != -1)
                    *buffer = buffer->mid(index);
                if (buffer->contains("hw.gpu.enabled"))
                    processPtr->write("yes\n");
                else
                    processPtr->write("\n");
                buffer->clear();
            }
        });
    };

    const auto onDone = [errorStorage](const Process &process) {
        const QString stdErr = process.stdErr();
        const QString errorMessage = stdErr.isEmpty() ? process.exitMessage()
                                                      : process.exitMessage() + "\n\n" + stdErr;
        *errorStorage = errorMessage;
    };

    return {
        storage,
        ProcessTask(onSetup, onDone, CallDoneFlag::OnError)
    };
}

// Factory

class AndroidDeviceFactory final : public IDeviceFactory
{
public:
    AndroidDeviceFactory()
        : IDeviceFactory(Constants::ANDROID_DEVICE_TYPE)
    {
        setDisplayName(Tr::tr("Android Device"));
        setCombinedIcon(":/android/images/androiddevicesmall.png",
                        ":/android/images/androiddevice.png");
        setConstructionFunction(&AndroidDevice::create);
        setCreator([] {
            if (!AndroidConfig::sdkToolsOk()) {
                AndroidDeviceWidget::infoDialog(Tr::tr("Android support is not yet configured."));
                return IDevice::Ptr();
            }

            const auto info = executeAvdCreatorDialog();
            if (!info)
                return IDevice::Ptr();

            const IDevice::Ptr dev = createDeviceFromInfo(*info);
            if (const auto androidDev = static_cast<AndroidDevice *>(dev.get())) {
                qCDebug(androidDeviceLog, "Created new Android AVD id \"%s\".",
                        qPrintable(androidDev->avdName()));
                androidDev->addActionsIfNotFound();
                return dev;
            }
            AndroidDeviceWidget::criticalDialog(
                Tr::tr("The device info returned from AvdDialog is invalid."));
            return IDevice::Ptr();
        });
        setExecutionTypeId(Constants::ANDROID_EXECUTION_TYPE_ID);
    }
};

void setupAndroidDevice()
{
    static AndroidDeviceFactory theAndroidDeviceFactory;
}

void setupAndroidDeviceManager()
{
    static GuardedObject<AndroidDeviceManagerInstance> theAndroidDeviceManager;
}

#ifdef WITH_TESTS

class AndroidDeviceTest final : public QObject
{
    Q_OBJECT

private slots:
    void testCanSupportAbis_data();
    void testCanSupportAbis();
};

void AndroidDeviceTest::testCanSupportAbis_data()
{
    QTest::addColumn<bool>("isHardware");
    QTest::addColumn<QStringList>("deviceAbis");
    QTest::addColumn<QStringList>("kitAbis");
    QTest::addColumn<bool>("supported");

    using namespace ProjectExplorer::Constants;
    const QString arm64 = ANDROID_ABI_ARM64_V8A;
    const QString armv7 = ANDROID_ABI_ARMEABI_V7A;
    const QString armeabi = ANDROID_ABI_ARMEABI;
    const QString x86 = ANDROID_ABI_X86;
    const QString x86_64 = ANDROID_ABI_X86_64;

    QTest::newRow("hardware: exact match")
        << true << QStringList{arm64, armv7, armeabi} << QStringList{arm64} << true;
    QTest::newRow("hardware: one matching ABI is enough")
        << true << QStringList{arm64} << QStringList{x86_64, arm64} << true;
    QTest::newRow("hardware: 32-bit ABI listed by the device")
        << true << QStringList{arm64, armv7, armeabi} << QStringList{armv7} << true;
    QTest::newRow("hardware: 64-bit only device rejects armeabi-v7a")
        << true << QStringList{arm64} << QStringList{armv7} << false;
    QTest::newRow("hardware: 64-bit only device rejects armeabi")
        << true << QStringList{arm64} << QStringList{armeabi} << false;
    QTest::newRow("hardware: x86_64 only device rejects x86")
        << true << QStringList{x86_64} << QStringList{x86} << false;
    QTest::newRow("hardware: arm64 rejects x86_64")
        << true << QStringList{arm64} << QStringList{x86_64} << false;

    QTest::newRow("emulator: exact match")
        << false << QStringList{x86_64} << QStringList{x86_64} << true;
    QTest::newRow("emulator: arm64 assumed to run armeabi-v7a")
        << false << QStringList{arm64} << QStringList{armv7} << true;
    QTest::newRow("emulator: x86 assumed to run armeabi-v7a")
        << false << QStringList{x86} << QStringList{armv7} << true;
    QTest::newRow("emulator: x86_64 assumed to run x86")
        << false << QStringList{x86_64} << QStringList{x86} << true;
    QTest::newRow("emulator: arm64 rejects x86_64")
        << false << QStringList{arm64} << QStringList{x86_64} << false;
    QTest::newRow("emulator: x86_64 rejects armeabi-v7a")
        << false << QStringList{x86_64} << QStringList{armv7} << false;
}

void AndroidDeviceTest::testCanSupportAbis()
{
    QFETCH(bool, isHardware);
    QFETCH(QStringList, deviceAbis);
    QFETCH(QStringList, kitAbis);
    QFETCH(bool, supported);

    AndroidDevice device;
    device.setMachineType(isHardware ? IDevice::Hardware : IDevice::Emulator);
    device.setExtraData(Constants::AndroidCpuAbi, deviceAbis);

    QCOMPARE(device.canSupportAbis(kitAbis), supported);
}

QObject *createAndroidDeviceTest()
{
    return new AndroidDeviceTest;
}

#endif // WITH_TESTS

} // Android::Internal

#include "androiddevice.moc"
