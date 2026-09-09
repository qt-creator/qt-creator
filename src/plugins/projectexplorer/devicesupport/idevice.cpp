// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "idevice.h"

#include "devicekitaspects.h"
#include "devicemanager.h"
#include "idevice.h"
#include "idevicefactory.h"
#include "sshparameters.h"

#include "../kit.h"
#include "../kitaspect.h"
#include "../kitmanager.h"
#include "../projectexplorerconstants.h"
#include "../projectexplorericons.h"
#include "../projectexplorertr.h"
#include "../target.h"
#include "../toolchain.h"
#include "../toolchainmanager.h"

#include <coreplugin/messagemanager.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/commandline.h>
#include <utils/devicefileaccess.h>
#include <utils/environment.h>
#include <utils/icon.h>
#include <utils/layoutbuilder.h>
#include <utils/macroexpander.h>
#include <utils/pathchooser.h>
#include <utils/portlist.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/shutdownguard.h>
#include <utils/synchronizedvalue.h>
#include <utils/url.h>
#include <utils/fsengine/fsengine.h>
#include <utils/futuresynchronizer.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <QComboBox>
#include <QCoreApplication>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStandardPaths>

#include <QDateTime>
#include <QReadWriteLock>
#include <QRegularExpression>
#include <QStandardItem>
#include <QString>
#include <QVersionNumber>

#include <memory>
#include <utility>

/*!
 * \class ProjectExplorer::IDevice::DeviceAction
 * \brief The DeviceAction class describes an action that can be run on a device.
 *
 * The description consists of a human-readable string that will be displayed
 * on a button which, when clicked, executes a functor, and the functor itself.
 * This is typically some sort of dialog or wizard, so \a parent widget is provided.
 */

/*!
 * \class ProjectExplorer::IDevice
 * \brief The IDevice class is the base class for all devices.
 *
 * The term \e device refers to some host to which files can be deployed or on
 * which an application can run, for example.
 * In the typical case, this would be some sort of embedded computer connected in some way to
 * the PC on which \QC runs. This class itself does not specify a connection
 * protocol; that
 * kind of detail is to be added by subclasses.
 * Devices are managed by a \c DeviceManager.
 * \sa ProjectExplorer::DeviceManager
 */

/*!
 * \fn Utils::Id ProjectExplorer::IDevice::invalidId()
 * A value that no device can ever have as its internal id.
 */

/*!
 * \fn QString ProjectExplorer::IDevice::displayType() const
 * Prints a representation of the device's type suitable for displaying to a
 * user.
 */

/*!
 * \fn ProjectExplorer::IDeviceWidget *ProjectExplorer::IDevice::createWidget()
 * Creates a widget that displays device information not part of the IDevice base class.
 *        The widget can also be used to let the user change these attributes.
 */

/*!
 * \fn void ProjectExplorer::IDevice::addDeviceAction(const DeviceAction &deviceAction)
 * Adds an actions that can be run on this device.
 * These actions will be available in the \gui Devices options page.
 */

/*!
 * \fn ProjectExplorer::IDevice::Ptr ProjectExplorer::IDevice::clone() const
 * Creates an identical copy of a device object.
 */

using namespace QtTaskTree;
using namespace Utils;

namespace ProjectExplorer {

static Id newId()
{
    return Id::generate();
}

const char TypeKey[] = "OsType";
const char ClientOsTypeKey[] = "ClientOsType";
const char IdKey[] = "InternalId";
const char OriginKey[] = "Origin";
const char MachineTypeKey[] = "Type";
const char VersionKey[] = "Version";
const char ExtraDataKey[] = "ExtraData";

// Connection
const char HostKey[] = "Host";
const char SshPortKey[] = "SshPort";
const char PortsSpecKey[] = "FreePortsSpec";
const char UserNameKey[] = "Uname";
const char AuthKey[] = "Authentication";
const char KeyFileKey[] = "KeyFile";
const char TimeoutKey[] = "Timeout";
const char HostKeyCheckingKey[] = "HostKeyChecking";
const char X11ForwardToDisplayKey[] = "X11ForwardToDisplay";

const char SshForwardDebugServerPortKey[] = "SshForwardDebugServerPort";
const char LinkDeviceKey[] = "LinkDevice";

using AuthType = SshParameters::AuthenticationType;
const AuthType DefaultAuthType = SshParameters::AuthenticationTypeAll;
const IDevice::MachineType DefaultMachineType = IDevice::Hardware;

const int DefaultTimeout = 10;

namespace Internal {

// Holds the id of the run device for kits created for this device's own operating system.
// Empty means the device itself.
class RunDeviceForKitsAspect final : public TypedAspect<QString>
{
public:
    RunDeviceForKitsAspect(IDevice *device)
        : TypedAspect(device), m_device(device)
    {}

    IDeviceConstPtr runDevice() const
    {
        if (const IDeviceConstPtr dev = DeviceManager::find(Id::fromString(volatileValue())))
            return dev;
        return m_device->shared_from_this();
    }

private:
    void addToLayoutImpl(Layouting::Layout &parent) final
    {
        auto comboBox = createSubWidget<QComboBox>();
        comboBox->setToolTip(
            Tr::tr("Kits created for toolchains that target the operating system of \"%1\" use "
                   "it as build device and the selected device as run device.")
                .arg(m_device->displayName()));
        const auto showCurrent = [this, comboBox] {
            const QSignalBlocker blocker(comboBox);
            comboBox->setCurrentIndex(std::max(0, comboBox->findData(m_undoable.get())));
        };
        const auto populate = [this, comboBox, showCurrent] {
            {
                const QSignalBlocker blocker(comboBox);
                comboBox->clear();
                comboBox->addItem(Tr::tr("This device"), QString());
                DeviceManager::forEachDevice([this, comboBox](const IDeviceConstPtr &dev) {
                    if (dev->id() != m_device->id() && dev->osType() == m_device->osType())
                        comboBox->addItem(dev->displayName(), dev->id().toString());
                });
            }
            showCurrent();
        };
        m_undoable.setSilently(m_volatileValue);
        populate();
        connect(DeviceManager::instance(), &DeviceManager::deviceAdded, comboBox, populate);
        connect(DeviceManager::instance(), &DeviceManager::deviceRemoved, comboBox, populate);
        connect(DeviceManager::instance(), &DeviceManager::deviceUpdated, comboBox, populate);
        connect(comboBox, &QComboBox::activated, this, [this, comboBox] {
            m_undoable.set(undoStack(), comboBox->currentData().toString());
        });
        connect(&m_undoable.m_signal, &UndoSignaller::changed, comboBox, showCurrent);
        // Once per change however many combo boxes there are.
        connect(&m_undoable.m_signal, &UndoSignaller::changed,
                this, &RunDeviceForKitsAspect::handleGuiChanged, Qt::UniqueConnection);
        parent.addItem(comboBox);
    }

    void volatileValueToGui() final
    {
        m_undoable.setWithoutUndo(m_volatileValue);
    }

    bool guiToVolatileValue() final
    {
        return updateStorage(m_volatileValue, m_undoable.get());
    }

    IDevice *m_device;
    UndoableValue<QString> m_undoable;
};

class IDevicePrivate
{
public:
    IDevicePrivate(IDevice *q)
        : q(q),
          displayName(q),
          sshParametersAspectContainer(q),
          autoDetectInPath(q),
          autoDetectInQtInstallation(q),
          autoDetectQtInstallation(q),
          autoDetectInDirectories(q),
          autoDetectDirectories(q),
          autoCreateKits(q),
          runDeviceForKits(q)
    {
        displayName.setSettingsKey("Name");
        displayName.setDisplayStyle(StringAspect::DisplayStyle::LineEditDisplay);

        autoDetectInPath.setSettingsKey("AutoDetectInPath");
        autoDetectInPath.setDefaultValue(true);
        autoDetectInPath.setLabelText(Tr::tr("Search in PATH"));
        autoDetectInPath.setLabelPlacement(BoolAspect::LabelPlacement::Compact);

        autoDetectInQtInstallation.setSettingsKey("AutoDetectInQtInstallation");
        autoDetectInQtInstallation.setDefaultValue(true);
        autoDetectInQtInstallation.setLabelText(Tr::tr("Search in Qt installation"));
        autoDetectInQtInstallation.setLabelPlacement(BoolAspect::LabelPlacement::Compact);

        autoDetectQtInstallation.setSettingsKey("AutoDetectQtInstallation");
        autoDetectQtInstallation.setHistoryCompleter("QtInstallation");
        autoDetectQtInstallation.setPlaceHolderText("Leave empty to search in $HOME/Qt");
        autoDetectQtInstallation.setExpectedKind(PathChooserKind::ExistingDirectory);
        autoDetectQtInstallation.setEnabler(&autoDetectInQtInstallation);

        autoDetectInDirectories.setSettingsKey("AutoDetectInDirectories");
        autoDetectInDirectories.setDefaultValue(false);
        autoDetectInDirectories.setLabelText(Tr::tr("Search in directories"));
        autoDetectInDirectories.setLabelPlacement(BoolAspect::LabelPlacement::Compact);

        autoDetectDirectories.setSettingsKey("AutoDetectDirectories");
        autoDetectDirectories.setDisplayStyle(StringAspect::LineEditDisplay);
        autoDetectDirectories.setPlaceHolderText(Tr::tr("Semicolon-separated list of directories"));
        autoDetectDirectories.setToolTip(
            Tr::tr("Select the paths on the device that should be scanned for binaries."));
        autoDetectDirectories.setHistoryCompleter("Directories");
        autoDetectDirectories.setEnabler(&autoDetectInDirectories);

        autoCreateKits.setSettingsKey("AutoCreateKits");
        autoCreateKits.setDefaultValue(true);
        autoCreateKits.setLabelText(Tr::tr("Create kits targeting"));
        autoCreateKits.setToolTip(Tr::tr("Set up kits for this device's toolchains."));
        autoCreateKits.setLabelPlacement(BoolAspect::LabelPlacement::Compact);
        autoCreateKits.setVisible(false);

        runDeviceForKits.setSettingsKey("RunDeviceForKits");
        runDeviceForKits.setVisible(false);

        QObject::connect(&sshParametersAspectContainer, &AspectContainer::applied, q, [this] {
            *sshParameters.writeLocked() = sshParametersAspectContainer.sshParameters();
        });
    }

    void updateAutoDetectPlaceholders()
    {
        if (osType == OsTypeWindows)
            autoDetectQtInstallation.setPlaceHolderText(Tr::tr("Leave empty to search in C:\\Qt"));
        else
            autoDetectQtInstallation.setPlaceHolderText(Tr::tr("Leave empty to search in $HOME/Qt"));
    }

    FilePaths autoDetectionPaths() const;
    void startSystemEnvironmentFetch(const DeviceFileAccessPtr &access);

    IDevice *q;

    QString displayType;
    bool persistent = true;
    bool hasTemporaryTools = false;
    Id id;
    IDevice::MachineType machineType = IDevice::Hardware;
    SynchronizedValue<OsType> osType = OsTypeOther;
    SynchronizedValue<DeviceFileAccessPtr> fileAccess;
    struct CachedEnvironment
    {
        std::optional<Environment> value;
        bool fetchRunning = false;
    };
    SynchronizedValue<CachedEnvironment> systemEnvironment;
    std::function<DeviceFileAccessPtr()> fileAccessFactory;
    int version = 0; // This is used by devices that have been added by the SDK.

    SynchronizedValue<SshParameters> sshParameters;

    QList<IDevice::DeviceAction> deviceActions;
    Store extraData;
    Store unclaimedSettings;
    IDevice::OpenTerminal openTerminal;

    StringAspect displayName;

    SshParametersAspectContainer sshParametersAspectContainer;

    QHash<Id, DeviceToolAspect *> deviceToolAspects;

    QSingleTaskTreeRunner toolDetectionRunner;
    QObject toolDetectionShutdownContext;
    bool toolDetectionResetsOnShutdown = false;

    bool isTesting = false;

    BoolAspect autoDetectInPath;
    BoolAspect autoDetectInQtInstallation;
    FilePathAspect autoDetectQtInstallation;
    BoolAspect autoDetectInDirectories;
    StringAspect autoDetectDirectories;
    BoolAspect autoCreateKits;
    RunDeviceForKitsAspect runDeviceForKits;
};

} // namespace Internal


// DeviceToolAspect

Id DeviceToolAspect::toolId() const
{
    return m_toolId;
}

void DeviceToolAspect::setToolId(const Id toolId)
{
    m_toolId = toolId;
}

DeviceToolAspect::ToolTypes DeviceToolAspect::toolType() const
{
    return m_toolType;
}

void DeviceToolAspect::setToolType(ToolTypes toolType)
{
    m_toolType = toolType;
}

/*!
    Sets the \a displayName of the tool to use for the detection log.
*/
void DeviceToolAspect::setToolDisplayName(const QString &displayName)
{
    m_toolName = displayName;
}

void DeviceToolAspect::addToLayoutImpl(Layouting::Layout &parent)
{
    FilePathAspect::addToLayoutImpl(parent);
    parent.flush();
}

/*!
    Returns the display name of the tool to use for the detection log.
*/
QString DeviceToolAspect::toolDisplayName() const
{
    return m_toolName;
}

/*!
    Returns the path of the tool.

    A value without scheme and host is a path on the device the base directory
    is on, not on the host.
*/
FilePath DeviceToolAspect::toolPath() const
{
    const FilePath filePath = expandedValue();
    if (filePath.isEmpty() || !filePath.isLocal())
        return filePath;
    return baseDirectory().withNewPath(filePath.path());
}

/*!
    Sets the tool to \a toolPath, which is stored without scheme and host,
    and with the separators of its device, if it is on the device of the
    base directory.
*/
void DeviceToolAspect::setToolPath(const FilePath &toolPath)
{
    setValue(toolPath.isSameDevice(baseDirectory()) ? toolPath.nativePath()
                                                    : toolPath.toUserOutput());
}

// DeviceToolFactory

static QList<DeviceToolAspectFactory *> theDeviceToolFactories;

DeviceToolAspectFactory::DeviceToolAspectFactory()
{
    theDeviceToolFactories.append(this);
    DeviceManager::deviceToolFactoryAdded();
}

DeviceToolAspectFactory::~DeviceToolAspectFactory()
{
    theDeviceToolFactories.removeOne(this);
}

Id DeviceToolAspectFactory::toolId() const
{
    return m_toolId;
}

QStringList DeviceToolAspectFactory::filePattern() const
{
    return m_filePattern;
}

/*!
    Sets the \a displayName of the tool to use for the detection log.
*/
void DeviceToolAspectFactory::setDisplayName(const QString &displayName)
{
    m_displayName = displayName;
}

Result<> DeviceToolAspectFactory::check(const DeviceConstRef &device, const FilePath &candidate) const
{
    if (!m_checker)
        return ResultOk;

    return m_checker(device, candidate);
}

/*!
    Returns if the device supports the file transfer \a method.
    The device must set the corresponding SUPPORTS_RSYNC or SUPPORTS_SFTP values, or have a path
    for the rsync tool set.
*/
bool IDevice::supportsFileTransferMethod(FileTransferMethod method) const
{
    switch (method) {
    case FileTransferMethod::Sftp:
        return extraData(Constants::SUPPORTS_SFTP).toBool();
    case FileTransferMethod::Rsync:
        return extraData(Constants::SUPPORTS_RSYNC).toBool();
    case FileTransferMethod::GenericCopy:
        return true;
    }
    QTC_CHECK(false);
    return false;
}

void IDevice::offerKitCreation()
{
    d->autoCreateKits.setVisible(true);
    d->runDeviceForKits.setVisible(true);
}

bool IDevice::kitCreationEnabled() const
{
    return d->autoCreateKits.isVisible() && d->autoCreateKits.volatileValue();
}

bool IDevice::kitCreationRefused() const
{
    return d->autoCreateKits.isVisible() && !d->autoCreateKits.volatileValue();
}

IDeviceConstPtr IDevice::runDeviceForKits() const
{
    return d->runDeviceForKits.runDevice();
}

static void createKitsForBuildDevice(const IDevicePtr &device, const ToolDetectionLogger &logger)
{
    const QList<Kit *> before = KitManager::kits();
    KitManager::createKitsForBuildDevice(device);
    if (!logger)
        return;
    const QList<Kit *> added = Utils::filtered(KitManager::kits(),
        [&before](Kit *kit) { return !before.contains(kit); });
    if (added.isEmpty())
        logger.logTopLevel(Tr::tr("No new kits created."));
    for (const Kit *kit : added)
        logger.logTopLevel(Tr::tr("Created kit \"%1\".").arg(kit->displayName()));
}

bool IDevice::isUp() const
{
    const DeviceState state = deviceState();
    return state == DeviceReadyToUse || state == DeviceConnected;
}

Result<Environment> IDevice::getUnixEnvironment(const FilePath &scriptToSource) const
{
    if (!isUp() && !isTesting())
        return ResultError(Tr::tr("Device is not connected."));
    return Utils::getUnixEnvironment(filePath("env"), osType(), scriptToSource);
}

GroupItem IDevice::createKitsTask(const ToolDetectionLogger &logger)
{
    return QSyncTask([weakSelf = weak_from_this(), logger] {
        const IDevice::Ptr self = weakSelf.lock();
        if (self && self->kitCreationEnabled())
            createKitsForBuildDevice(self, logger);
    });
}

// A new detection supersedes a running one. That one is cancelled rather than
// dropped, so that its caller is not left waiting.
void IDevice::startToolDetection(const Group &recipe, const std::function<void(DoneWith)> &onDone)
{
    // A running tree holds a reference to this device, so it lives until shutdown.
    // Drop it before the plugins of its detectors are deleted.
    if (!d->toolDetectionResetsOnShutdown) {
        d->toolDetectionResetsOnShutdown = true;
        QObject::connect(Utils::shutdownGuard(), &QObject::destroyed,
                         &d->toolDetectionShutdownContext,
                         [runner = &d->toolDetectionRunner] { runner->reset(); });
    }
    d->toolDetectionRunner.cancel();
    d->toolDetectionRunner.start(recipe, {}, [onDone](DoneWith result) {
        if (onDone)
            onDone(result);
    });
}

void IDevice::cancelToolDetection()
{
    d->toolDetectionRunner.cancel();
}

void IDevice::requestToolDetection(const FilePaths &searchPaths, const ToolDetectionLogger &logger)
{
    startToolDetection(
        Group{DeviceManager::toolDetectionRecipe(shared_from_this(), searchPaths, logger),
              createKitsTask(logger)},
        {});
}

FilePaths IDevice::toolSearchPaths() const
{
    return d->autoDetectionPaths();
}

// The returned pointer does not own the device. Its deleter keeps a reference and gives
// it up on the main thread, so a canceled search that outlives its tree does not destroy
// the device on a pool thread.
static IDeviceConstPtr releasedOnMainThread(std::shared_ptr<IDevice> device)
{
    return IDeviceConstPtr(device.get(), [device](const IDevice *) mutable {
        if (QCoreApplication *app = QCoreApplication::instance())
            QMetaObject::invokeMethod(app, [device = std::move(device)] {}, Qt::QueuedConnection);
    });
}

Group IDevice::autoDetectDeviceToolsRecipe(ToolDetectionLogger logger)
{
    struct Data
    {
        DeviceToolAspectFactory *factory;
        FilePaths patterns;
        FilePath currentValue;
        FilePaths candidates = {};
        QString label;
    };

    QList<Data> datas;

    for (DeviceToolAspectFactory *factory : std::as_const(theDeviceToolFactories)) {
        FilePaths patterns = FilePaths::fromStrings(factory->filePattern());
        patterns.setSchemeAndHost(rootPath());

        DeviceToolAspect *toolAspect = d->deviceToolAspects.value(factory->toolId());
        QTC_ASSERT(toolAspect, continue);
        QTC_CHECK(!toolAspect->toolDisplayName().isEmpty());
        datas << Data{
            factory, patterns, toolAspect->toolPath(), {}, toolAspect->toolDisplayName()};
    }

    const ListIterator iterator(datas);

    std::weak_ptr<IDevice> weakDevice = shared_from_this();

    const Storage<FilePaths> searchPaths;

    const auto setupSearchPaths = [weakDevice, searchPaths] {
        if (const std::shared_ptr<IDevice> device = weakDevice.lock())
            *searchPaths = device->toolSearchPaths();
    };

    const auto onSetupSearch = [weakDevice, iterator, logger, searchPaths](Async<Data> &task) {
        std::shared_ptr<IDevice> device = weakDevice.lock();
        if (!device)
            return;
        if (logger)
            logger.logTopLevel(Tr::tr("Searching for %1...").arg(iterator->label));
        const FilePaths detectionPaths = *searchPaths;
        const auto searchForTools = [detectionPaths](Data data, IDeviceConstPtr device) -> Data {
            FilePaths candidates;
            for (const FilePath &pattern : std::as_const(data.patterns)) {
                candidates += Utils::filtered(
                    pattern.searchAllInDirectories(detectionPaths), [&](const FilePath &toolPath) {
                        // We assume that check() is thread safe to call. check() is a
                        // predicate here: a failed result just means the candidate does
                        // not apply to this device (e.g. a file suffix that does not match
                        // the OS), so filter it out silently rather than asserting.
                        return bool(data.factory->check(device, toolPath));
                    });
            }
            data.candidates = candidates.uniqueExecutables();
            if (!data.currentValue.isEmpty() && !data.currentValue.isExecutableFile())
                data.currentValue.clear();
            return data;
        };

        task.setConcurrentCallData(searchForTools, *iterator, releasedOnMainThread(device));
    };

    const auto onSearchDone = [weakDevice, iterator, logger](const Async<Data> &task) {
        std::shared_ptr<IDevice> device = weakDevice.lock();
        if (!device)
            return;

        const Data data = task.result();

        DeviceToolAspect *toolAspect = device->d->deviceToolAspects.value(
            iterator->factory->toolId());
        QTC_ASSERT(toolAspect, return);
        toolAspect->setValueAlternatives(data.candidates);

        const FilePath newValue = [&] {
            if (!data.currentValue.isEmpty())
                return data.currentValue;
            if (!data.candidates.isEmpty())
                return data.candidates.front();
            return FilePath{};
        }();

        // A tool that is still there stays as written if that uses macros.
        const QString written = toolAspect->value();
        if (data.currentValue.isEmpty() || toolAspect->macroExpander()->expand(written) == written)
            toolAspect->setToolPath(newValue);

        if (logger) {
            const QString storedValue = toolAspect->value();
            if (storedValue.isEmpty()) {
                //: %1 = tool name
                logger.logItem(Tr::tr("%1: not found").arg(data.label));
            } else {
                //: %1 = tool name, %2 = tool path
                logger.logItem(Tr::tr("%1: %2").arg(data.label, storedValue));
            }
        }
    };

    const auto onDone = [weakDevice] {
        if (const std::shared_ptr<IDevice> device = weakDevice.lock())
            DeviceManager::announceDeviceUpdate(device->id());
    };

    // clang-format off
    return Group {
        searchPaths,
        QSyncTask(setupSearchPaths),
        For (iterator) >> Do {
            AsyncTask<Data>(onSetupSearch, onSearchDone, CallDoneFlag::OnSuccess)
        },
        onGroupDone(onDone, CallDoneFlag::OnSuccess | CallDoneFlag::OnError)
    };
    // clang-format on
}

DeviceToolAspect *DeviceToolAspectFactory::createAspect(const DeviceConstRef &device) const
{
    auto toolAspect = new DeviceToolAspect;
    toolAspect->setToolId(m_toolId);
    toolAspect->setSettingsKey(m_toolId.name());
    toolAspect->setLabelText(m_labelText);
    toolAspect->setToolTip(m_toolTip);
    toolAspect->setToolDisplayName(m_displayName);
    toolAspect->setPlaceHolderText(Tr::tr("Leave empty to look up executable in PATH"));
    toolAspect->setHistoryCompleter(m_toolId.name());
    const FilePath rootPath = device.lock()->rootPath();
    toolAspect->setValidationFunction(
        [toolAspect, device, rootPath, checker = m_checker](
            const QString &newValue) -> FancyLineEdit::AsyncValidationFuture {
            const QString expanded = toolAspect->macroExpander()->expand(newValue);
            return asyncRun([device, rootPath, checker, newValue, expanded]() -> Result<QString> {
                if (!checker)
                    return newValue;
                FilePath path = FilePath::fromUserInput(expanded);
                if (!path.isEmpty() && path.isLocal())
                    path = rootPath.withNewPath(path.path());
                Result<> result = checker(device, path);
                return result ? Result<QString>(newValue) : ResultError(result.error());
            });
        });

    toolAspect->setAllowPathFromDevice(true);
    toolAspect->setExpectedKind(PathChooserKind::ExistingCommand);
    toolAspect->setBaseDirectory(rootPath);
    toolAspect->setToolType(m_toolType);
    return toolAspect;
}

void DeviceToolAspectFactory::setToolId(const Id &toolId)
{
    m_toolId = toolId;
}

void DeviceToolAspectFactory::setLabelText(const QString &labelText)
{
    m_labelText = labelText;
}

void DeviceToolAspectFactory::setToolTip(const QString &toolTip)
{
    m_toolTip = toolTip;
}

void DeviceToolAspectFactory::setVariablePrefix(const QByteArray &variablePrefix)
{
    m_variablePrefix = variablePrefix;
}

void DeviceToolAspectFactory::setChecker(const Checker &checker)
{
    m_checker = checker;
}

void DeviceToolAspectFactory::setFilePattern(const QStringList &filePattern)
{
    m_filePattern = filePattern;
}

void DeviceToolAspectFactory::setToolType(DeviceToolAspect::ToolTypes toolType)
{
    m_toolType = toolType;
}

// DeviceTester

DeviceTester::DeviceTester(const IDevice::Ptr &device, QObject *parent)
    : QObject(parent)
    , m_device(device)
{
    m_device->setIsTesting(true);
}

DeviceTester::~DeviceTester()
{
    m_device->setIsTesting(false);
}

IDevice::IDevice()
    : d(new Internal::IDevicePrivate(this))
{
    setAutoApply(false);

    type.setSettingsKey(TypeKey);

    origin.setSettingsKey(OriginKey);
    origin.addOption({Tr::tr("Manually added"), {}, int(ManuallyAdded)});
    origin.addOption({Tr::tr("Auto-detected"), {}, int(AutoDetected)});
    origin.addOption({Tr::tr("Added by SDK"), {}, int(AddedBySdk)});
    origin.setDefaultValue(ManuallyAdded);
    origin.setValue(AutoDetected);

    // allowEmptyCommand.setSettingsKey() intentionally omitted, this is not persisted.

    sshForwardDebugServerPort.setSettingsKey(SshForwardDebugServerPortKey);
    sshForwardDebugServerPort.setLabelText(Tr::tr("Use SSH port forwarding for debugging"));
    sshForwardDebugServerPort.setToolTip(
        Tr::tr("Enable debugging on remote targets that cannot expose GDB server ports.\n"
               "The SSH tunneling is used to map the remote GDB server port to localhost.\n"
               "The local and remote ports are determined automatically."));
    sshForwardDebugServerPort.setDefaultValue(false);
    sshForwardDebugServerPort.setLabelPlacement(BoolAspect::LabelPlacement::AtCheckBox);

    linkDevice.setSettingsKey(LinkDeviceKey);
    linkDevice.setLabelText(Tr::tr("Access via:"));
    linkDevice.setToolTip(Tr::tr("Select the device to connect through."));
    linkDevice.setDefaultValue("direct");
    linkDevice.setComboBoxEditable(false);
    linkDevice.setFillCallback([this](const StringSelectionAspect::ResultCallback &cb) {
        QList<QStandardItem *> items;
        auto defaultItem = new QStandardItem(Tr::tr("Direct"));
        defaultItem->setData("direct");
        items.append(defaultItem);
        for (int i = 0, n = DeviceManager::deviceCount(); i < n; ++i) {
            const auto device = DeviceManager::deviceAt(i);
            if (device->id() == this->id())
                continue;
            QStandardItem *newItem = new QStandardItem(device->displayName());
            newItem->setData(device->id().toSetting());
            items.append(newItem);
        }
        cb(items);
    });

    auto validateDisplayName = [](const QString &old, const QString &newValue) -> Result<> {
        if (old == newValue)
            return ResultOk;

        if (newValue.trimmed().isEmpty())
            return ResultError(Tr::tr("The device name cannot be empty."));

        if (DeviceManager::hasDevice(newValue))
            return ResultError(Tr::tr("A device with this name already exists."));

        return ResultOk;
    };

    d->displayName.setValidationFunction(
        [this, validateDisplayName](const QString &text) -> Result<> {
            return validateDisplayName(d->displayName.value(), text);
        });

    d->displayName.setValueAcceptor(
        [validateDisplayName](const QString &old,
                              const QString &newValue) -> std::optional<QString> {
            if (!validateDisplayName(old, newValue))
                return std::nullopt;

            return newValue;
        });

    freePortsAspect.setSettingsKey(PortsSpecKey);
    freePortsAspect.setLabelText(Tr::tr("Free ports:"));
    freePortsAspect.setToolTip(
        Tr::tr("Enter lists and ranges like this: \"1024,1026-1028,1030\"."));
    freePortsAspect.setHistoryCompleter("PortRange");
}

IDevice::~IDevice() = default;

void IDevice::initDeviceToolAspects()
{
    addMissingDeviceToolAspects();
}

void IDevice::addMissingDeviceToolAspects()
{
    // shared_from_this doesn't work in the ctor.
    for (const DeviceToolAspectFactory *factory : std::as_const(theDeviceToolFactories)) {
        if (d->deviceToolAspects.contains(factory->toolId()))
            continue;
        DeviceToolAspect *toolAspect = factory->createAspect(shared_from_this());
        registerAspect(toolAspect, true);
        toolAspect->setBaseDirectory([this] { return rootPath(); });
        // The factory may have been registered only after the device was restored.
        if (d->unclaimedSettings.contains(toolAspect->settingsKey())) {
            toolAspect->fromMap(d->unclaimedSettings);
            d->unclaimedSettings.remove(toolAspect->settingsKey());
        }
        d->deviceToolAspects.insert(factory->toolId(), toolAspect);
    }
}

bool IDevice::lacksDeviceToolAspects() const
{
    return Utils::anyOf(theDeviceToolFactories, [this](const DeviceToolAspectFactory *factory) {
        return !d->deviceToolAspects.contains(factory->toolId());
    });
}

void IDevice::setOpenTerminal(const IDevice::OpenTerminal &openTerminal)
{
    d->openTerminal = openTerminal;
}

void IDevice::setupId(Origin origin, Id id)
{
    this->origin.setValue(origin);
    QTC_CHECK(origin == ManuallyAdded || id.isValid());
    d->id = id.isValid() ? id : newId();
}

bool IDevice::canOpenTerminal() const
{
    return bool(d->openTerminal);
}

void IDevice::openTerminal(const Environment &env,
                           const FilePath &workingDir,
                           const Continuation<> &cont) const
{
    QTC_ASSERT(canOpenTerminal(),
               cont(ResultError(Tr::tr("Opening a terminal is not supported."))); return);
    tryToConnect(Continuation<>([=, this](const Result<> &res) {
        if (res)
            d->openTerminal(env, workingDir, cont);
        else
            cont(ResultError(res.error()));
    }));
}

bool IDevice::isAnyUnixDevice() const
{
    return d->osType == OsTypeLinux || d->osType == OsTypeMac || d->osType == OsTypeFreeBSD
           || d->osType == OsTypeOpenBSD || d->osType == OsTypeNetBSD
           || d->osType == OsTypeOtherUnix;
}

DeviceFileAccessPtr IDevice::fileAccess() const
{
    if (d->fileAccessFactory)
        return d->fileAccessFactory();

    return *d->fileAccess.readLocked();
}

bool IDevice::supportsFileAccess() const
{
    return d->fileAccessFactory || *d->fileAccess.readLocked();
}

void IDevice::tryToConnect(const Continuation<> &cont) const
{
    cont(ResultOk);
}

FilePath IDevice::filePath(const QString &pathOnDevice) const
{
    return rootPath().withNewPath(pathOnDevice);
}

Result<> IDevice::handlesFile(const FilePath &filePath) const
{
    if (filePath.scheme() == u"device" && filePath.host() == id().toString())
        return ResultOk;
    return ResultError(
        Tr::tr("The file \"%1\" cannot be handled by the device \"%2\".")
            .arg(filePath.toUserOutput())
            .arg(displayName()));
}

FilePath IDevice::searchExecutableInPath(const QString &fileName) const
{
    FilePaths paths;
    for (const FilePath &pathEntry : systemEnvironment().path())
        paths.append(filePath(pathEntry.path()));
    return searchExecutable(fileName, paths);
}

FilePath IDevice::searchExecutable(const QString &fileName, const FilePaths &dirs) const
{
    for (FilePath dir : dirs) {
        if (!handlesFile(dir)) // Allow device-local dirs to be used.
            dir = filePath(dir.path());
        QTC_CHECK(handlesFile(dir));
        const FilePath candidate = dir / fileName;
        if (candidate.isExecutableFile())
            return candidate;
    }

    return {};
}

Result<QByteArray> IDevice::prepareExecutableForUpload(const QByteArray &binary) const
{
    return binary;
}

ProcessInterface *IDevice::createProcessInterface() const
{
    return nullptr;
}

FileTransferInterface *IDevice::createFileTransferInterface(
        const FileTransferSetupData &setup) const
{
    return createGenericFileTransferInterface(setup);
}

Environment IDevice::systemEnvironment() const
{
    const Result<Environment> env = systemEnvironmentWithError();
    if (!env) {
        // Empty, but with the device's OsType: callers merge kit and project
        // items into this, and mixing entries of a foreign OsType asserts.
        return Environment(osType());
    }
    return *env;
}

Result<Environment> IDevice::systemEnvironmentWithError() const
{
    if (const std::optional<Environment> cached = d->systemEnvironment.readLocked()->value)
        return *cached;

    DeviceFileAccessPtr access = fileAccess();
    if (!access) {
        // Not a programming error: LinuxDevice for one sets its file access up
        // asynchronously, so everything asking before that is done ends up
        // here, restoring a project among it. Once setFileAccess() announces
        // the device, the kits using it are updated, and the build
        // configurations recompute their environment.
        return ResultError(Tr::tr("Device is not connected."));
    }

    // Only a success is cached: a device that is not ready yet must be asked
    // again, and callers like FilePath::tmpDir() need a real answer.
    const Result<Environment> env = access->deviceEnvironment();
    if (env)
        d->systemEnvironment.writeLocked()->value = *env;
    return env;
}

Result<Environment> IDevice::systemEnvironmentIfKnown() const
{
    if (const std::optional<Environment> cached = d->systemEnvironment.readLocked()->value)
        return *cached;

    if (const DeviceFileAccessPtr access = fileAccess())
        d->startSystemEnvironmentFetch(access);
    return ResultError(Tr::tr("Device environment is not available yet."));
}

/*!
    Returns the environment a process on the device inherits, if it is
    cached. Does not fetch it, as this runs on any thread.
*/
Result<Environment> IDevice::inheritedEnvironmentIfKnown() const
{
    if (const std::optional<Environment> cached = d->systemEnvironment.readLocked()->value)
        return *cached;
    return ResultError(Tr::tr("Device environment is not available yet."));
}

/*!
    Returns the changes that turn what a process on the device inherits into
    \a env, with values expanded and disabled variables unset.

    If \a env is complete, these are the differences to the inherited
    environment, or all of \a env if the inherited environment is not known.

    If \a env holds only changes, these are its changes. Its prepends and
    appends to variables it does not set stay Prepend and Append items. The
    script that starts the process applies them to the values on the device.
*/
EnvironmentItems IDevice::environmentChanges(const Environment &env) const
{
    EnvironmentItems changes;
    if (!env.isComplete()) {
        changes = env.changeItems();
    } else if (const Result<Environment> inherited = inheritedEnvironmentIfKnown()) {
        changes = inherited->diff(env);
    } else {
        env.forEachEntry([&changes](const QString &key, const QString &value, bool enabled) {
            changes.append({key, value, enabled ? EnvironmentItem::SetEnabled
                                                : EnvironmentItem::SetDisabled});
        });
    }

    EnvironmentItems result;
    for (const EnvironmentItem &item : std::as_const(changes)) {
        if (item.name.trimmed().isEmpty())
            continue;
        switch (item.operation) {
        case EnvironmentItem::SetEnabled:
        case EnvironmentItem::Prepend:
        case EnvironmentItem::Append:
            result.append({item.name, env.expandVariables(item.value), item.operation});
            break;
        case EnvironmentItem::SetDisabled:
        case EnvironmentItem::Unset:
            result.append({item.name, {}, EnvironmentItem::Unset});
            break;
        case EnvironmentItem::Comment:
            break;
        }
    }
    return result;
}

/*!
    Returns a POSIX shell snippet that unsets the variables \a changes
    removes. Failures are ignored and invalid names left out, as a failing
    \c unset ends dash and ash.
*/
QString IDevice::unsetScript(const EnvironmentItems &changes)
{
    static const QRegularExpression shellName("^[A-Za-z_][A-Za-z0-9_]*$");
    QStringList names;
    for (const EnvironmentItem &item : changes) {
        if (item.operation == EnvironmentItem::Unset && shellName.match(item.name).hasMatch())
            names.append(item.name);
    }
    if (names.isEmpty())
        return {};
    return "for n in " + names.join(' ') + "; do command unset \"$n\"; done 2>/dev/null;";
}

/*!
    Returns a POSIX shell snippet that applies the Prepend and Append items
    of \a changes to the shell's variables and exports these variables.
    Items with an invalid name or with a line break in the value are skipped.
*/
QString IDevice::listChangesScript(const EnvironmentItems &changes)
{
    static const QRegularExpression shellName("^[A-Za-z_][A-Za-z0-9_]*$");
    QString script;
    for (const EnvironmentItem &item : changes) {
        if (item.operation != EnvironmentItem::Prepend
            && item.operation != EnvironmentItem::Append) {
            continue;
        }
        if (!shellName.match(item.name).hasMatch() || item.value.contains('\n'))
            continue;
        const QString &name = item.name;
        QString sep = Environment::listSeparator(name, OsTypeLinux);
        QString raw = item.value;
        if (item.operation == EnvironmentItem::Prepend && raw.endsWith(sep))
            raw.chop(sep.size());
        else if (item.operation == EnvironmentItem::Append && raw.startsWith(sep))
            raw.remove(0, sep.size());
        const QString value = ProcessArgs::quoteArgUnix(raw);
        static const QRegularExpression special("([\"\\\\$`])");
        sep.replace(special, "\\\\1");
        if (item.operation == EnvironmentItem::Prepend)
            script += name + '=' + value + "\"${" + name + ":+" + sep + '$' + name + "}\"";
        else
            script += name + "=\"${" + name + ":+$" + name + sep + "}\"" + value;
        script += "; export " + name + ';';
    }
    return script;
}

void IDevice::warmSystemEnvironment() const
{
    if (d->systemEnvironment.readLocked()->value)
        return;
    if (const DeviceFileAccessPtr access = fileAccess())
        d->startSystemEnvironmentFetch(access);
}

void IDevice::invalidateSystemEnvironment() const
{
    d->systemEnvironment.writeLocked()->value.reset();
}

Utils::Result<Environment> IDevice::sourcedEnvironment(const Utils::FilePath &script) const
{
    Q_UNUSED(script)
    return ResultError(Tr::tr("Sourcing a script is not supported on this platform."));
}

QString IDevice::displayType() const
{
    return d->displayType;
}

void IDevice::setDisplayType(const QString &type)
{
    d->displayType = type;
}

void IDevice::setOsType(OsType osType)
{
    d->osType = osType;
    d->updateAutoDetectPlaceholders();
}

void IDevice::setFileAccess(DeviceFileAccessPtr fileAccess, bool announce)
{
    d->fileAccess.writeLocked()->swap(fileAccess);
    invalidateSystemEnvironment();
    Utils::FSEngine::invalidateFileInfoCache();
    if (announce)
        emit DeviceManager::instance()->deviceUpdated(id());
}

void IDevice::setFileAccessFactory(std::function<DeviceFileAccessPtr()> fileAccessFactory)
{
    d->fileAccessFactory = fileAccessFactory;
}

IDevice::DeviceInfo IDevice::deviceInformation() const
{
    const QString key = Tr::tr("Device");
    return DeviceInfo() << IDevice::DeviceInfoItem(key, deviceStateToString());
}

/*!
    Sets the type of the device to \a id. Devices with the same type share
    certain abilities.

    \sa ProjectExplorer::IDeviceFactory
 */

void IDevice::setType(Id id)
{
    type.setValue(id);
}

/*!
    Returns \c true if the device has been added via some sort of auto-detection
    mechanism. Devices that are not auto-detected can only ever be created
    interactively from the \gui Options page. This attribute is immutable.

    \sa DeviceSettingsWidget
*/

bool IDevice::isAutoDetected() const
{
    return origin() == AutoDetected || isFromSdk();
}

/*!
    Returns \c true if the device has been added by the sdktool. This normally implies it was
    set up by the installer aka Qt Maintenance tool.
*/
bool IDevice::isFromSdk() const
{
    return origin() == AddedBySdk;
}

/*!
    Returns whether the device is written to the device settings, and is
    therefore there again the next time Qt Creator is started.

    \sa setPersistent()
*/
bool IDevice::isPersistent() const
{
    return d->persistent;
}

/*!
    Keeps the device out of the device settings if \a persistent is \c false.

    \sa isPersistent()
*/
void IDevice::setPersistent(bool persistent)
{
    d->persistent = persistent;
}

/*!
    Returns whether the tools and kits that auto-detection finds on the device
    exist only for as long as the device does, and are not written to the
    settings.

    \sa setHasTemporaryTools()
*/
bool IDevice::hasTemporaryTools() const
{
    return d->hasTemporaryTools;
}

/*!
    Makes the tools and kits that auto-detection finds on the device temporary
    if \a temporary is \c true.

    \sa hasTemporaryTools()
*/
void IDevice::setHasTemporaryTools(bool temporary)
{
    d->hasTemporaryTools = temporary;
}

/*!
    Identifies the device. If an id is given when constructing a device then
    this id is used. Otherwise, a UUID is generated and used to identity the
    device.

    \sa ProjectExplorer::DeviceManager::findInactiveAutoDetectedDevice()
*/

Id IDevice::id() const
{
    return d->id;
}

QList<Task> IDevice::validate() const
{
    return {};
}

void IDevice::addDeviceAction(const DeviceAction &deviceAction)
{
    d->deviceActions.append(deviceAction);
}

const QList<IDevice::DeviceAction> IDevice::deviceActions() const
{
    return d->deviceActions;
}

ExecutableItem IDevice::portsGatheringRecipe(const Storage<PortsOutputData> &output) const
{
    const Storage<PortsInputData> input;

    const auto onSetup = [this, input] {
        const CommandLine cmd = filePath("/proc/net").isReadableDir()
                              ? CommandLine{filePath("/bin/sh"), {"-c", "cat /proc/net/tcp*"}}
                              : CommandLine{filePath("netstat"), {"-a", "-n"}};
        *input = {freePorts(), cmd};
    };

    return Group {
        input,
        onGroupSetup(onSetup),
        portsFromProcessRecipe(input, output)
    };
}

DeviceTester *IDevice::createDeviceTester()
{
    QTC_ASSERT(false, qDebug("This should not have been called..."));
    return nullptr;
}

void IDevice::setIsTesting(bool isTesting)
{
    d->isTesting = isTesting;
}

bool IDevice::isTesting() const
{
    return d->isTesting;
}

bool IDevice::canMount(const FilePath &) const
{
    return false;
}

OsType IDevice::osType() const
{
    return d->osType.get();
}

ExecutableItem IDevice::signalOperationRecipe(
    const SignalOperationData &data,
    const Storage<Utils::Result<>> &resultStorage) const
{
    const auto onSetup = [data, resultStorage] {
        const Result<> validResult = data.isValid();
        if (validResult)
            return SetupResult::Continue;

        *resultStorage = validResult;
        return SetupResult::StopWithError;
    };

    return Group {
        onGroupSetup(onSetup),
        signalOperationRecipeImpl(data, resultStorage)
    };
}

ExecutableItem IDevice::signalOperationRecipeImpl(
    const SignalOperationData &data,
    const Storage<Utils::Result<>> &resultStorage) const
{
    Q_UNUSED(data)
    return QSyncTask([resultStorage] {
        *resultStorage = ResultError(
            Tr::tr("No signal operation recipe is available for this device."));
        return DoneResult::Error;
    });
}

void IDevice::setDeviceState(DeviceState deviceState)
{
    DeviceManager::setDeviceState(id(), deviceState);
}

IDevice::DeviceState IDevice::deviceState() const
{
    return DeviceManager::deviceState(id());
}

QIcon IDevice::overlayIcon() const
{
    switch (deviceState()) {
    case IDevice::DeviceStateUnknown:
        return QIcon();
    case IDevice::DeviceReadyToUse: {
        static const QIcon ready = Icons::DEVICE_READY_INDICATOR_OVERLAY.icon();
        return ready;
    }
    case IDevice::DeviceConnected: {
        static const QIcon connected = Icons::DEVICE_CONNECTED_INDICATOR_OVERLAY.icon();
        return connected;
    }
    case IDevice::DeviceDisconnected: {
        static const QIcon disconnected = Icons::DEVICE_DISCONNECTED_INDICATOR_OVERLAY.icon();
        return disconnected;
    }
    }
    return QIcon();
}

Id IDevice::typeFromMap(const Store &map)
{
    return Id::fromSetting(map.value(TypeKey));
}

Id IDevice::idFromMap(const Store &map)
{
    return Id::fromSetting(map.value(IdKey));
}

// Backwards compatibility: Pre 17.0 a bunch of settings were stored in the extra data
namespace {

static const char LinkDevice[] = "RemoteLinux.LinkDevice";
static const char SSH_FORWARD_DEBUGSERVER_PORT[] = "RemoteLinux.SshForwardDebugServerPort";

static void backwardsFromExtraData(IDevice *device, const Store &map)
{
    if (map.contains(LinkDevice))
        device->linkDevice.setValue(Id::fromSetting(map.value(LinkDevice)).toString());

    if (map.contains(SSH_FORWARD_DEBUGSERVER_PORT))
        device->sshForwardDebugServerPort.setValue(map.value(SSH_FORWARD_DEBUGSERVER_PORT).toBool());
}

static void backwardsToExtraData(const IDevice *const device, Store &map)
{
    if (device->linkDevice() != "direct")
        map.insert(LinkDevice, QVariant::fromValue(device->linkDevice()));
    map.insert(SSH_FORWARD_DEBUGSERVER_PORT, device->sshForwardDebugServerPort());
}

static void removeClaimedSettings(const AspectContainer &container, Store &map)
{
    for (const BaseAspect *aspect : container.aspects()) {
        map.remove(aspect->settingsKey());
        if (const auto subContainer = qobject_cast<const AspectContainer *>(aspect))
            removeClaimedSettings(*subContainer, map);
    }
}

} // namespace

/*!
    Restores a device object from a serialized state as written by toMap().
    If subclasses override this to restore additional state, they must call the
    base class implementation.
*/
void IDevice::fromMap(const Store &map)
{
    AspectContainer::fromMap(map);
    d->unclaimedSettings = map;
    removeClaimedSettings(*this, d->unclaimedSettings);
    // The type aspect is read by AspectContainer::fromMap() above; verify it
    // matches the value the manual code would have read during the transition.
    QTC_CHECK(typeFromMap(map) == type());

    d->id = Id::fromSetting(map.value(IdKey));
    d->osType = osTypeFromString(map.value(ClientOsTypeKey).toString()).value_or(OsTypeLinux);
    if (!d->id.isValid())
        d->id = newId();

    d->machineType = static_cast<MachineType>(map.value(MachineTypeKey, DefaultMachineType).toInt());
    d->version = map.value(VersionKey, 0).toInt();

    d->extraData = storeFromVariant(map.value(ExtraDataKey));

    backwardsFromExtraData(this, d->extraData);

    SshParameters ssh;
    ssh.setHost(map.value(HostKey).toString());
    ssh.setPort(map.value(SshPortKey, 22).toInt());
    ssh.setUserName(map.value(UserNameKey).toString());

    // Pre-4.9, the authentication enum used to have more values
    const int storedAuthType = map.value(AuthKey, DefaultAuthType).toInt();
    const bool outdatedAuthType = storedAuthType > SshParameters::AuthenticationTypeSpecificKey;
    ssh.setAuthenticationType(
        outdatedAuthType ? SshParameters::AuthenticationTypeAll
                         : static_cast<AuthType>(storedAuthType));

    ssh.setPrivateKeyFile(
        FilePath::fromSettings(map.value(KeyFileKey, defaultPrivateKeyFilePath())));
    ssh.setTimeout(map.value(TimeoutKey, DefaultTimeout).toInt());
    SshHostKeyCheckingMode hostKeyCheckingMode = static_cast<SshHostKeyCheckingMode>(
            map.value(HostKeyCheckingKey, SshHostKeyCheckingNone).toInt());
    if (hostKeyCheckingMode < SshHostKeyCheckingNone || hostKeyCheckingMode > SshHostKeyCheckingAllowNoMatch)
        hostKeyCheckingMode = SshHostKeyCheckingNone;
    ssh.setHostKeyCheckingMode(hostKeyCheckingMode);
    ssh.setX11DisplayName(map.value(X11ForwardToDisplayKey).toString());

    d->sshParametersAspectContainer.setSshParameters(ssh);
}

/*!
    Serializes a device object, for example to save it to a file.
    If subclasses override this function to save additional state, they must
    call the base class implementation.
*/

void IDevice::toMap(Store &map) const
{
    AspectContainer::toMap(map);

    map.insert(ClientOsTypeKey, osTypeToString(d->osType.get()));
    map.insert(IdKey, d->id.toSetting());

    map.insert(MachineTypeKey, d->machineType);
    map.insert(VersionKey, d->version);

    Store extraData = d->extraData;
    backwardsToExtraData(this, extraData);

    map.insert(ExtraDataKey, variantFromStore(extraData));

    SshParameters ssh = d->sshParametersAspectContainer.sshParameters();
    map.insert(HostKey, ssh.host());
    map.insert(SshPortKey, ssh.port());
    map.insert(UserNameKey, ssh.userName());
    map.insert(AuthKey, ssh.authenticationType());
    map.insert(KeyFileKey, ssh.privateKeyFile().toSettings());
    map.insert(TimeoutKey, ssh.timeout());
    map.insert(HostKeyCheckingKey, ssh.hostKeyCheckingMode());
    map.insert(X11ForwardToDisplayKey, ssh.x11DisplayName());

    Store merged = d->unclaimedSettings;
    merged.insert(map);
    map = std::move(merged);
}

QString IDevice::displayName() const
{
    return d->displayName();
}

void IDevice::setDisplayName(const QString &name)
{
    d->displayName.setValue(name);
}

QString IDevice::defaultDisplayName() const
{
    return d->displayName.defaultValue();
}

void IDevice::setDefaultDisplayName(const QString &name)
{
    d->displayName.setDefaultValue(name);
}

void IDevice::addDisplayNameToLayout(Layouting::Layout &layout) const
{
    d->displayName.addToLayout(layout);
}

QString IDevice::deviceStateToString() const
{
    switch (deviceState()) {
    case IDevice::DeviceReadyToUse: return Tr::tr("Ready to use");
    case IDevice::DeviceConnected: return Tr::tr("Connected");
    case IDevice::DeviceDisconnected: return Tr::tr("Disconnected");
    case IDevice::DeviceStateUnknown: return Tr::tr("Unknown");
    default: return Tr::tr("Invalid");
    }
}

QPixmap IDevice::deviceStateIcon() const
{
    switch (deviceState()) {
    case IDevice::DeviceReadyToUse: return Icons::DEVICE_READY_INDICATOR.pixmap();
    case IDevice::DeviceConnected: return Icons::DEVICE_CONNECTED_INDICATOR.pixmap();
    case IDevice::DeviceDisconnected: return Icons::DEVICE_DISCONNECTED_INDICATOR.pixmap();
    case IDevice::DeviceStateUnknown: break;
    }
    return {};
}

SshParameters IDevice::sshParameters() const
{
    return *d->sshParameters.readLocked();
}

void IDevice::setDefaultSshParameters(const SshParameters &sshParameters)
{
    QTC_ASSERT(QThread::isMainThread(), return);

    sshParametersAspectContainer().host.setDefaultValue(sshParameters.host());
    sshParametersAspectContainer().port.setDefaultValue(sshParameters.port());
    sshParametersAspectContainer().userName.setDefaultValue(sshParameters.userName());
    sshParametersAspectContainer().privateKeyFile.setDefaultPathValue(
        sshParameters.privateKeyFile());
    sshParametersAspectContainer().timeout.setDefaultValue(sshParameters.timeout());
    sshParametersAspectContainer().useKeyFile.setDefaultValue(
        sshParameters.authenticationType() == SshParameters::AuthenticationTypeSpecificKey);
    sshParametersAspectContainer().hostKeyCheckingMode.setDefaultValue(
        sshParameters.hostKeyCheckingMode());

    *d->sshParameters.writeLocked() = sshParametersAspectContainer().sshParameters();
}

QUrl IDevice::toolControlChannel(const ControlChannelHint &) const
{
    QUrl url;
    url.setScheme(urlTcpScheme());
    url.setHost(d->sshParameters.readLocked()->host());
    return url;
}

void IDevice::setFreePorts(const PortList &freePorts)
{
    freePortsAspect.setPortList(freePorts);
}

PortList IDevice::freePorts() const
{
    return freePortsAspect.portList();
}

IDevice::MachineType IDevice::machineType() const
{
    return d->machineType;
}

void IDevice::setMachineType(MachineType machineType)
{
    d->machineType = machineType;
}

FilePath IDevice::deviceToolPath(Id toolId) const
{
    DeviceToolAspect *toolAspect = d->deviceToolAspects.value(toolId);
    QTC_ASSERT(toolAspect, return {});
    return toolAspect->toolPath();
}

void IDevice::setDeviceToolPath(Id toolId, const FilePath &path)
{
    DeviceToolAspect *toolAspect = d->deviceToolAspects.value(toolId);
    QTC_ASSERT(toolAspect, return);
    toolAspect->setToolPath(path);
}

FilePath IDevice::deviceToolPath(Id toolId, const FilePath &deviceHint)
{
    IDevice::ConstPtr dev = DeviceManager::deviceForPath(deviceHint);
    QTC_ASSERT(dev, return {});
    return dev->deviceToolPath(toolId);
}

QList<DeviceToolAspect *> IDevice::deviceToolAspects(DeviceToolAspect::ToolTypes supportType) const
{
    const QList<DeviceToolAspect *> list =
        filtered(d->deviceToolAspects.values(), [supportType](DeviceToolAspect *aspect) {
            return aspect->toolType() & supportType;
        });

    return Utils::sorted(list, [](DeviceToolAspect *left, DeviceToolAspect *right) {
        return left->labelText().toCaseFolded() < right->labelText().toCaseFolded();
    });
}

std::function<void(Layouting::Layout *)> IDevice::deviceToolsGui()
{
    using namespace Layouting;
    return [this](Layout *layout) {
        const IDevicePtr device = shared_from_this();
        auto detectButton = new QPushButton(Tr::tr("Run Auto-Detection Now"));
        auto logView = new QPlainTextEdit;
        logView->setReadOnly(true);
        logView->setMaximumHeight(120);
        logView->setPlaceholderText(
            Tr::tr("Press \"Run Auto-Detection Now\" to detect tools."));

        QObject::connect(detectButton, &QPushButton::clicked, detectButton,
            [device, detectButton, lv = QPointer<QPlainTextEdit>(logView)] {
                detectButton->setEnabled(false);
                if (lv)
                    lv->clear();
                const ToolDetectionLogger logger([lv](const QString &msg) {
                    if (lv)
                        lv->appendPlainText(msg);
                });
                const auto onDone = [btn = QPointer<QWidget>(detectButton),
                                     logger](DoneWith result) {
                    if (btn)
                        btn->setEnabled(true);
                    logger.logTopLevel(
                        result == DoneWith::Cancel ? Tr::tr("Canceled.") : Tr::tr("Done."));
                };
                device->runAutoDetect(logger, onDone);
            });

        layout->addItems({
            Column { Space(20) }, br,
            Layouting::Group {
                title(Tr::tr("Run Tools on This Device")),
                Form {
                    deviceToolAspects(DeviceToolAspect::RunTool)
                }
            }, br,
            Layouting::Group {
                title(Tr::tr("Source and Build Tools on This Device")),
                Form {
                    deviceToolAspects(DeviceToolAspect::ToolTypes(
                        DeviceToolAspect::SourceTool | DeviceToolAspect::BuildTool))
                }
            }, br,
            Layouting::Group {
                title(Tr::tr("Auto-Detection")),
                Column {
                    Grid {
                        d->autoDetectInPath, br,
                        d->autoDetectInQtInstallation, d->autoDetectQtInstallation, br,
                        d->autoDetectInDirectories, d->autoDetectDirectories, br,
                    },
                    Row { detectButton, st },
                }
            }, br,
        });

        if (d->autoCreateKits.isVisible()) {
            auto kitButton = new QPushButton(Tr::tr("Create Kits Now"));
            const auto updateKitButton = [device, kitButton] {
                const Toolchains toolchains
                    = Utils::filtered(ToolchainManager::toolchains(), [&device](Toolchain *tc) {
                          return tc->isSameDevice(device->rootPath());
                      });
                kitButton->setEnabled(!toolchains.isEmpty());
                if (toolchains.isEmpty()) {
                    kitButton->setToolTip(Tr::tr("There are no toolchains for this device yet. "
                                                 "Run auto-detection first."));
                } else {
                    kitButton->setToolTip(
                        Tr::tr("Set up kits for these toolchains of this device:") + '\n'
                        + Utils::transform(toolchains, &Toolchain::displayName).join('\n'));
                }
            };
            updateKitButton();
            QObject::connect(ToolchainManager::instance(), &ToolchainManager::toolchainsChanged,
                             kitButton, updateKitButton);

            QObject::connect(kitButton, &QPushButton::clicked, kitButton,
                [device, lv = QPointer<QPlainTextEdit>(logView)] {
                    createKitsForBuildDevice(device, ToolDetectionLogger([lv](const QString &msg) {
                        if (lv)
                            lv->appendPlainText(msg);
                    }));
                });

            layout->addItems({
                Layouting::Group {
                    title(Tr::tr("Kit Creation")),
                    Column {
                        Row { d->autoCreateKits, d->runDeviceForKits, st },
                        Row { kitButton, st },
                    }
                }, br,
            });
        }

        layout->addItems({logView, br});
    };
}

class DeviceConnection
{
public:
    std::weak_ptr<const IDevice> device;
    Result<> result = ResultOk;
};

class DeviceConnectionTaskAdapter final
{
public:
    void operator()(DeviceConnection *task, QTaskInterface *iface) const
    {
        const IDevice::ConstPtr device = task->device.lock();
        if (!device) {
            task->result = ResultError(Tr::tr("The device was removed."));
            iface->reportDone(DoneResult::Error);
            return;
        }
        device->tryToConnect(Continuation<>(iface, [task, iface](const Result<> &result) {
            task->result = result;
            iface->reportDone(toDoneResult(result.has_value()));
        }));
    }
};

using DeviceConnectionTask = QCustomTask<DeviceConnection, DeviceConnectionTaskAdapter>;

// Ends with an error when the device cannot be connected, so that nothing is detected on it.
ExecutableItem IDevice::connectRecipe(const ToolDetectionLogger &logger)
{
    const auto onSetup = [weakSelf = weak_from_this(), logger](DeviceConnection &connection) {
        const IDevice::Ptr self = weakSelf.lock();
        if (self && !self->isUp() && logger)
            logger.logTopLevel(Tr::tr("Connecting..."));
        connection.device = weakSelf;
    };
    const auto onError = [logger](const DeviceConnection &connection) {
        if (logger)
            logger.logTopLevel(Tr::tr("Connection failed: %1").arg(connection.result.error()));
    };
    return DeviceConnectionTask(onSetup, onError, CallDoneFlag::OnError);
}

void IDevice::runAutoDetect(const ToolDetectionLogger &logger,
                            const std::function<void(DoneWith)> &onDone)
{
    // The search paths and what the detectors read from the device are only
    // available once the device is connected.
    const auto onDetectorsSetup = [weakSelf = weak_from_this(), logger](QTaskTree &tree) {
        const IDevice::Ptr self = weakSelf.lock();
        if (!self)
            return SetupResult::StopWithError;
        tree.setRecipe(
            DeviceManager::toolDetectionRecipe(self, self->toolSearchPaths(), logger));
        return SetupResult::Continue;
    };

    // The device tools and the tool detectors search independently of each other,
    // and both belong to this detection: it is done when the last of them is.
    startToolDetection(
        Group{connectRecipe(logger),
              Group{parallel,
                    finishAllAndSuccess,
                    autoDetectDeviceToolsRecipe(logger),
                    QTaskTreeTask(onDetectorsSetup)},
              createKitsTask(logger)},
        onDone);
}

// Only a device offering kit creation gets kits out of the detection itself, so
// they are created here when the device has none.
void IDevice::detectToolsAndKits(
    const std::function<void(const Result<QList<Kit *>> &)> &callback)
{
    const IDevice::Ptr self = shared_from_this();

    const auto messages = std::make_shared<QStringList>();
    const ToolDetectionLogger logger([messages](const QString &message) {
        messages->append(message.trimmed());
    });

    const auto reportKits = [self, callback, messages](DoneWith result) {
        if (result == DoneWith::Cancel) {
            callback(ResultError(Tr::tr("The tool detection was canceled.")));
            return;
        }
        if (result == DoneWith::Error) {
            messages->removeAll(Tr::tr("Connecting..."));
            callback(ResultError(messages->isEmpty() ? Tr::tr("The device could not be connected.")
                                                     : messages->join('\n')));
            return;
        }
        const QList<Kit *> buildKits = Utils::filtered(KitManager::kits(), [self](Kit *kit) {
            return BuildDeviceKitAspect::deviceId(kit) == self->id();
        });
        if (buildKits.isEmpty()) {
            KitManager::createKitsForBuildDevice(self);
        } else {
            // Kits set up before the device was reachable can miss tools that are
            // only detectable then, a CMake on the device for example, so bind the
            // newly detected ones into the aspects that are still unset.
            for (Kit *kit : buildKits)
                KitManager::completeKit(kit);
        }
        callback(Utils::filtered(KitManager::kits(), [self](Kit *kit) {
            return BuildDeviceKitAspect::deviceId(kit) == self->id()
                   || RunDeviceKitAspect::deviceId(kit) == self->id();
        }));
    };

    runAutoDetect(logger, reportKits);
}

void IDevice::aboutToBeRemoved() const
{
    QTaskTree tree(removeDetectedKitsRecipe(shared_from_this(), [](const QString &msg) {
        Core::MessageManager::writeSilently(msg);
    }));
    tree.runBlocking();
}

FilePath IDevice::rootPath() const
{
    // match DeviceManager::deviceForPath
    return FilePath::fromParts(u"device", id().toString(), u"/");
}

void IDevice::setExtraData(Id kind, const QVariant &data)
{
    d->extraData.insert(keyFromString(kind.toString()), data);
}

QVariant IDevice::extraData(Id kind) const
{
    return d->extraData.value(keyFromString(kind.toString()));
}

int IDevice::version() const
{
    return d->version;
}

void IDevice::setFromSdk()
{
    origin.setValue(AddedBySdk);
}

QString IDevice::defaultPrivateKeyFilePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::HomeLocation)
        + QLatin1String("/.ssh/id_rsa");
}

QString IDevice::defaultPublicKeyFilePath()
{
    return defaultPrivateKeyFilePath() + QLatin1String(".pub");
}

Utils::Result<> IDevice::ensureReachable(const FilePath &other) const
{
    return handlesFile(other); // Some first approximation.
}

Result<FilePath> IDevice::localSource(const FilePath &other) const
{
    Q_UNUSED(other)
    return make_unexpected(Tr::tr("localSource() not implemented for this device type."));
}

FilePath IDevice::configuredDevicePath(const FilePath &localPath) const
{
    Q_UNUSED(localPath)
    return {};
}

bool IDevice::prepareForBuild(const Target *target)
{
    Q_UNUSED(target)
    return true;
}

void IDevice::doApply() const
{
    const_cast<IDevice *>(this)->apply();
}

Result<> SignalOperationData::isValid() const
{
    switch (mode) {
    case SignalOperationMode::KillByPath:
        if (filePath.isEmpty())
            return ResultError(Tr::tr("No path specified for SignalOperationData."));
        break;
    case SignalOperationMode::KillByPid:
    case SignalOperationMode::InterruptByPid:
        if (pid <= 0)
            return ResultError(Tr::tr("No valid PID specified for SignalOperationData."));
        break;
    }
    return ResultOk;
}

// DeviceConstRef

DeviceConstRef::DeviceConstRef(const IDevice::ConstPtr &device)
    : m_constDevice(device)
{}

DeviceConstRef::DeviceConstRef(const IDevice::Ptr &device)
    : m_constDevice(device)
{}

IDevice::ConstPtr DeviceConstRef::lock() const
{
    return m_constDevice.lock();
}

DeviceConstRef::~DeviceConstRef() = default;

Id DeviceConstRef::id() const
{
    const IDevice::ConstPtr device = m_constDevice.lock();
    QTC_ASSERT(device, return {});
    return device->id();
}

QString DeviceConstRef::displayName() const
{
    const IDevice::ConstPtr device = m_constDevice.lock();
    QTC_ASSERT(device, return {});
    return device->displayName();
}

SshParameters DeviceConstRef::sshParameters() const
{
    const IDevice::ConstPtr device = m_constDevice.lock();
    QTC_ASSERT(device, return {});
    return device->sshParameters();
}

QVariant DeviceConstRef::extraData(Id kind) const
{
    const IDevice::ConstPtr device = m_constDevice.lock();
    QTC_ASSERT(device, return {});
    return device->extraData(kind);
}

Id DeviceConstRef::linkDeviceId() const
{
    const IDevice::ConstPtr device = m_constDevice.lock();
    QTC_ASSERT(device, return {});
    return Id::fromString(device->linkDevice.value());
}

FilePath DeviceConstRef::filePath(const QString &pathOnDevice) const
{
    const IDevice::ConstPtr device = m_constDevice.lock();
    QTC_ASSERT(device, return {});
    return device->filePath(pathOnDevice);
}

// DeviceRef, mutable

DeviceRef::DeviceRef(const IDevice::Ptr &device)
    : DeviceConstRef(device), m_mutableDevice(device)
{}

IDevice::Ptr DeviceRef::lock() const
{
    return m_mutableDevice.lock();
}

void DeviceRef::setDisplayName(const QString &displayName)
{
    const IDevice::Ptr device = m_mutableDevice.lock();
    QTC_ASSERT(device, return);
    device->setDisplayName(displayName);
}

void DeviceRef::setSshParameters(const SshParameters &params)
{
    const IDevice::Ptr device = m_mutableDevice.lock();
    QTC_ASSERT(device, return);
    device->sshParametersAspectContainer().setSshParameters(params);
}

SshParametersAspectContainer &IDevice::sshParametersAspectContainer() const
{
    return d->sshParametersAspectContainer;
}

bool IDevice::supportsQtTargetDeviceType(const QSet<Id> &targetDeviceTypes) const
{
    return targetDeviceTypes.contains(type());
}

void Internal::IDevicePrivate::startSystemEnvironmentFetch(const DeviceFileAccessPtr &access)
{
    {
        auto cache = systemEnvironment.writeLocked();
        if (cache->fetchRunning)
            return;
        cache->fetchRunning = true;
    }

    QFuture<Result<Environment>> future
        = Utils::asyncRun([access] { return access->deviceEnvironment(); });
    future.then(q, [this](const Result<Environment> &env) {
        {
            auto cache = systemEnvironment.writeLocked();
            cache->fetchRunning = false;
            if (!env)
                return;
            cache->value = *env;
        }
        emit DeviceManager::instance()->deviceUpdated(id);
    });
    Utils::futureSynchronizer()->addFuture(future);
}

FilePaths Internal::IDevicePrivate::autoDetectionPaths() const
{
    FilePaths paths;
    if (autoDetectInPath.volatileValue())
        paths += q->systemEnvironment().path();

    if (autoDetectInQtInstallation.volatileValue()) {
        QString qtPath = autoDetectQtInstallation.volatileValue();
        if (qtPath.isEmpty()) {
            qtPath = q->isWindowsDevice() ? QString("C:/Qt")
                                          : q->systemEnvironment().value("HOME") + "/Qt";
        }

        using VersionAndPath = QPair<QVersionNumber, FilePath>;
        QList<VersionAndPath> qtBinPaths;

        // We are looking for something like ~/Qt/6.6.3/gcc_64/bin/
        const FilePath qtInstallation = q->filePath(qtPath);
        for (const FilePath &qtVersion : qtInstallation.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot)) {
            if (qtVersion.fileName().count(".") == 2) {
                const QVersionNumber qtVersionNumber = QVersionNumber::fromString(qtVersion.fileName());
                for (const FilePath &qtArch : qtVersion.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot)) {
                    const FilePath qtBinPath = qtArch.pathAppended("bin");
                    if (qtBinPath.exists())
                        qtBinPaths += std::make_pair(qtVersionNumber, qtBinPath);
                }
            }
        }

        // Prefer higher Qt versions.
        sort(qtBinPaths, [](const VersionAndPath &a, const VersionAndPath &b) {
            return a.first > b.first;
        });

        for (const VersionAndPath &vp : std::as_const(qtBinPaths))
            paths += vp.second;

        // The Qt online installer also ships build tools (CMake, Ninja) under
        // <QtInstallation>/Tools/, which the version/arch scan above does not cover.
        // Add their binary directories so cmake and ninja get detected as well.
        const FilePath toolsDir = qtInstallation.pathAppended("Tools");
        for (const FilePath &tool : toolsDir.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot)) {
            paths += tool; // e.g. Tools/Ninja holding the ninja binary directly.
            const FilePath binDir = tool.pathAppended("bin");
            if (binDir.exists()) { // e.g. Tools/CMake/bin on Linux and Windows.
                paths += binDir;
                // Qt Creator's own installation carries jom one level deeper.
                const FilePath jomDir = binDir.pathAppended("jom");
                if (jomDir.exists())
                    paths += jomDir;
            }
            // On macOS the tool is an application bundle, e.g. Tools/CMake/CMake.app/Contents/bin.
            for (const FilePath &sub : tool.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot)) {
                if (sub.fileName().endsWith(".app")) {
                    const FilePath appBin = sub.pathAppended("Contents/bin");
                    if (appBin.exists())
                        paths += appBin;
                }
            }
        }
    }

    if (autoDetectInDirectories.volatileValue()) {
        for (const QString &path : autoDetectDirectories.volatileValue().split(';'))
            paths.append(FilePath::fromString(path.trimmed()));
    }

    paths = transform(paths, [this](const FilePath &path) { return q->filePath(path.path()); });

    return paths;
}

Result<> IDevice::supportsBuildingProject(const FilePath &projectDir) const
{
    return handlesFile(projectDir);
}

QString hostX11Display()
{
    return Utils::qtcEnvironmentVariable("DISPLAY");
}

} // namespace ProjectExplorer
