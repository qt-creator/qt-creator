// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "../projectexplorer_export.h"
#include "filetransferinterface.h"
#include "idevicefwd.h"

#include <QtTaskTree/QTaskTree>

#include <utils/aspects.h>
#include <utils/environmentfwd.h>
#include <utils/filepath.h>
#include <utils/hostosinfo.h>
#include <utils/id.h>
#include <utils/portlist.h>
#include <utils/result.h>
#include <utils/store.h>

#include <QAbstractSocket>
#include <QCoreApplication>
#include <QList>
#include <QObject>
#include <QUrl>

#include <functional>
#include <optional>

QT_BEGIN_NAMESPACE
class QPixmap;
class QWidget;
QT_END_NAMESPACE

namespace Utils {
class CommandLine;
class DeviceFileAccess;
class Environment;
class PortList;
class Port;
class Process;
class ProcessInterface;
} // Utils

namespace Layouting { class Layout; }

namespace ProjectExplorer {

class PROJECTEXPLORER_EXPORT ToolDetectionLogger
{
public:
    ToolDetectionLogger() = default;
    ToolDetectionLogger(const std::function<void(const QString &)> &logger)
        : m_logger(logger)
    {}

    void logTopLevel(const QString &message) const { m_logger(message); }
    void logItem(const QString &message) const { m_logger("  " + message); }

    operator bool() const { return bool(m_logger); }

private:
    std::function<void(const QString &)> m_logger;
};

class DeviceConstRef;
class FileTransferInterface;
class FileTransferSetupData;
class Kit;
class Project;
class SshParameters;
class SshParametersAspectContainer;
class Target;
class Task;

namespace Internal { class IDevicePrivate; }

class IDeviceWidget;
class DeviceTester;

class PROJECTEXPLORER_EXPORT DeviceToolAspect : public Utils::FilePathAspect
{
public:
    enum ToolType {
        RunTool = 1,     // Tool used in connection with project running (on target device)
        BuildTool = 2,   // Tool used in connection with project building (on build device)
        SourceTool = 4,  // Tool used on project sources (typically, but not necessarily build device)
        AllTools = RunTool | BuildTool | SourceTool
    };
    Q_DECLARE_FLAGS(ToolTypes, ToolType)

    using Utils::FilePathAspect::FilePathAspect;

    void addToLayoutImpl(Layouting::Layout &parent) override;

    Utils::Id toolId() const;
    ToolTypes toolType() const;
    QString toolDisplayName() const;

    Utils::FilePath toolPath() const;
    void setToolPath(const Utils::FilePath &toolPath);

    void setToolId(const Utils::Id toolId);
    void setToolType(ToolTypes toolType);
    void setToolDisplayName(const QString &displayName);

public:
    Utils::Id m_toolId;
    QString m_toolName;
    ToolTypes m_toolType = AllTools;
};

class PROJECTEXPLORER_EXPORT DeviceToolAspectFactory
{
public:
    DeviceToolAspectFactory();
    ~DeviceToolAspectFactory();

    DeviceToolAspect *createAspect(const DeviceConstRef &device) const;

    Utils::Id toolId() const;
    QStringList filePattern() const;
    Utils::Result<> check(const DeviceConstRef &device, const Utils::FilePath &) const;

protected:
    using Checker = std::function<Utils::Result<>(const DeviceConstRef &device, const Utils::FilePath &)>;
    void setToolId(const Utils::Id &toolId);
    void setFilePattern(const QStringList &filePattern);
    void setLabelText(const QString &labelText);
    void setToolTip(const QString &toolTip);
    void setDisplayName(const QString &displayName);
    void setVariablePrefix(const QByteArray &variablePrefix);
    void setChecker(const Checker &checker);
    void setToolType(DeviceToolAspect::ToolTypes toolType);

    Utils::Id m_toolId;
    QString m_labelText;
    QString m_toolTip;
    QString m_displayName;
    QStringList m_filePattern;
    QByteArray m_variablePrefix;
    Checker m_checker;
    DeviceToolAspect::ToolTypes m_toolType = DeviceToolAspect::AllTools;
};

enum class SignalOperationMode
{
    KillByPath,
    KillByPid,
    InterruptByPid
};

class PROJECTEXPLORER_EXPORT SignalOperationData
{
public:
    SignalOperationMode mode = SignalOperationMode::KillByPath;
    Utils::FilePath filePath = {};
    qint64 pid = 0;
    Utils::FilePath debuggerPath = {}; // Used only for Win / Desktop.

    Utils::Result<> isValid() const;
};

// See cpp file for documentation.
class PROJECTEXPLORER_EXPORT IDevice
        : public Utils::AspectContainer, public std::enable_shared_from_this<IDevice>
{
    friend class Internal::IDevicePrivate;
public:
    using Ptr = IDevicePtr;
    using ConstPtr = IDeviceConstPtr;

    enum Origin { ManuallyAdded, AutoDetected, AddedBySdk };
    enum MachineType { Hardware, Emulator };

    ~IDevice() override;

    QString displayName() const;
    void setDisplayName(const QString &name);

    QString defaultDisplayName() const;
    void setDefaultDisplayName(const QString &name);

    void addDisplayNameToLayout(Layouting::Layout &layout) const;

    // Provide some information on the device suitable for formated
    // output, e.g. in tool tips. Get a list of name value pairs.
    class DeviceInfoItem {
    public:
        DeviceInfoItem(const QString &k, const QString &v) : key(k), value(v) { }

        QString key;
        QString value;
    };
    using DeviceInfo = QList<DeviceInfoItem>;
    virtual DeviceInfo deviceInformation() const;

    void setType(Utils::Id type);

    bool isAutoDetected() const;
    bool isFromSdk() const;
    bool isPersistent() const;
    bool hasTemporaryTools() const;
    Utils::Id id() const;

    virtual QList<Task> validate() const;

    QString displayType() const;
    Utils::OsType osType() const;

    virtual IDeviceWidget *createWidget() = 0;

    struct DeviceAction
    {
        DeviceAction(const QString &display,
                     const std::function<void(const IDevice::Ptr &)> &execute,
                     const std::function<bool(const IDevice::ConstPtr &)> &activeChecker = {})
            : display(display), execute(execute), activeChecker(activeChecker)
        {}

        QString display;
        std::function<void(const IDevice::Ptr &device)> execute;
        std::function<bool(const IDevice::ConstPtr &device)> activeChecker;
    };
    void addDeviceAction(const DeviceAction &deviceAction);
    const QList<DeviceAction> deviceActions() const;

    virtual QtTaskTree::ExecutableItem portsGatheringRecipe(
        const QtTaskTree::Storage<Utils::PortsOutputData> &output) const;
    virtual bool canCreateProcessModel() const { return false; }
    // Whether an application running on this device can be fed standard input while it runs.
    virtual bool supportsStandardInput() const { return true; }
    virtual bool hasDeviceTester() const { return false; }
    virtual DeviceTester *createDeviceTester();
    void setIsTesting(bool isTesting);
    bool isTesting() const;

    virtual bool canMount(const Utils::FilePath &filePath) const;

    // Devices without a command-bridge binary (e.g. QNX) return false to use ssh.
    virtual bool usesCmdBridge() const { return true; }

    // Checks the data before handing it to signalOperationRecipeImpl().
    QtTaskTree::ExecutableItem signalOperationRecipe(
        const SignalOperationData &data,
        const QtTaskTree::Storage<Utils::Result<>> &resultStorage) const;

    enum DeviceState { DeviceReadyToUse, DeviceConnected, DeviceDisconnected, DeviceStateUnknown };
    DeviceState deviceState() const;
    void setDeviceState(const DeviceState state);
    // True when the device is known to be reachable, i.e. either ready to use or connected.
    // Returns false for an explicitly disconnected device and for one in an as-yet-undetermined
    // state. Operations that would block on a (possibly unreachable) device should skip unless
    // this holds.
    bool isUp() const;
    virtual QString deviceStateToString() const;
    virtual QPixmap deviceStateIcon() const;

    QIcon overlayIcon() const;

    static Utils::Id typeFromMap(const Utils::Store &map);
    static Utils::Id idFromMap(const Utils::Store &map);

    static QString defaultPrivateKeyFilePath();
    static QString defaultPublicKeyFilePath();

    SshParameters sshParameters() const;
    void setDefaultSshParameters(const SshParameters &sshParameters);

    SshParametersAspectContainer &sshParametersAspectContainer() const;

    enum ControlChannelHint { QmlControlChannel };
    virtual QUrl toolControlChannel(const ControlChannelHint &) const;

    // Returns the bind host the inferior should use for QML debug TCP connections,
    // or an empty string for the default (loopback).  Remote devices that require
    // the application to bind on all interfaces so a port forwarder can reach it
    // (e.g. Docker via docker-proxy) return "0.0.0.0" here.
    virtual QString qmlDebugServerBindHost() const { return {}; }

    // Called when a run has picked channel, a port of the device, for a
    // connection of a tool on this machine, before the application is started.
    // Returns the URL the tool connects to. A device that carries such
    // connections through a tunnel makes the port reachable here, and returns
    // nothing if it cannot, so that the run picks another port.
    virtual std::optional<QUrl> makeToolPortReachable(const QUrl &channel) const
    {
        return channel;
    }

    Utils::PortList freePorts() const;
    void setFreePorts(const Utils::PortList &freePorts);

    MachineType machineType() const;
    void setMachineType(MachineType machineType);

    virtual Utils::FilePath rootPath() const;
    virtual Utils::FilePath filePath(const QString &pathOnDevice) const;

    static Utils::FilePath deviceToolPath(Utils::Id toolId, const Utils::FilePath &deviceHint);
    Utils::FilePath deviceToolPath(Utils::Id toolId) const;
    void setDeviceToolPath(Utils::Id toolId, const Utils::FilePath &path);
    QList<DeviceToolAspect *> deviceToolAspects(DeviceToolAspect::ToolTypes supportType) const;

    std::function<void(Layouting::Layout *)> deviceToolsGui();
    void runAutoDetect(const ToolDetectionLogger &logger,
                       const std::function<void(QtTaskTree::DoneWith)> &onDone);
    void detectToolsAndKits(
        const std::function<void(const Utils::Result<QList<Kit *>> &)> &callback);

    void setExtraData(Utils::Id kind, const QVariant &data);
    QVariant extraData(Utils::Id kind) const;

    void setupId(Origin origin, Utils::Id id = Utils::Id());

    bool canOpenTerminal() const;
    void openTerminal(const Utils::Environment &env,
                      const Utils::FilePath &workingDir,
                      const Utils::Continuation<> &cont = {}) const;

    bool isWindowsDevice() const { return osType() == Utils::OsTypeWindows; }
    bool isLinuxDevice() const { return osType() == Utils::OsTypeLinux; }
    bool isMacDevice() const { return osType() == Utils::OsTypeMac; }
    bool isAnyUnixDevice() const;

    Utils::DeviceFileAccessPtr fileAccess() const;
    bool supportsFileAccess() const;
    virtual void tryToConnect(const Utils::Continuation<> &cont) const;
    virtual Utils::Result<> handlesFile(const Utils::FilePath &filePath) const;

    virtual Utils::FilePath searchExecutableInPath(const QString &fileName) const;
    virtual Utils::FilePath searchExecutable(const QString &fileName,
                                             const Utils::FilePaths &dirs) const;

    // A device that only executes binaries carrying its own signature prepares
    // them here, before they are uploaded.
    virtual Utils::Result<QByteArray> prepareExecutableForUpload(const QByteArray &binary) const;

    virtual Utils::ProcessInterface *createProcessInterface() const;
    virtual FileTransferInterface *createFileTransferInterface(
            const FileTransferSetupData &setup) const;
    bool supportsFileTransferMethod(FileTransferMethod method) const;

    Utils::Environment systemEnvironment() const;
    virtual Utils::Result<Utils::Environment> systemEnvironmentWithError() const;
    // Answers from the cache only, and starts filling it when it is empty. For
    // callers that must not block or reenter, e.g. anything that runs while a
    // device or kit change is being announced. Reimplement in devices that can
    // answer without talking to the device; the cache is for those that cannot.
    virtual Utils::Result<Utils::Environment> systemEnvironmentIfKnown() const;
    virtual Utils::Result<Utils::Environment> sourcedEnvironment(const Utils::FilePath &script) const;
    virtual Utils::Result<Utils::Environment> inheritedEnvironmentIfKnown() const;
    Utils::EnvironmentItems environmentChanges(const Utils::Environment &env) const;
    static QString unsetScript(const Utils::EnvironmentItems &changes);
    static QString listChangesScript(const Utils::EnvironmentItems &changes);

    virtual void aboutToBeRemoved() const;

    virtual Utils::Result<> ensureReachable(const Utils::FilePath &other) const;
    virtual Utils::Result<Utils::FilePath> localSource(const Utils::FilePath &other) const;

    // The counterpart of localSource(), answered from the device configuration
    // alone: no connection is opened, and in particular none is started. Empty
    // when the device cannot tell without one, which is the default.
    virtual Utils::FilePath configuredDevicePath(const Utils::FilePath &localPath) const;

    virtual bool prepareForBuild(const Target *target);

    virtual void checkOsType() {}

    void doApply() const;

    virtual bool supportsQtTargetDeviceType(const QSet<Utils::Id> &targetDeviceTypes) const;

    Utils::FilePaths toolSearchPaths() const;

    QtTaskTree::Group autoDetectDeviceToolsRecipe(ToolDetectionLogger logger = {});

    void offerKitCreation();
    bool kitCreationRefused() const;
    IDeviceConstPtr runDeviceForKits() const;

    void requestToolDetection(const Utils::FilePaths &searchPaths,
                               const ToolDetectionLogger &logger = {});

    virtual Utils::Result<> supportsBuildingProject(const Utils::FilePath &projectDir) const;

public:
    Utils::IdAspect type{this};
    Utils::TypedSelectionAspect<Origin> origin{this};
    Utils::BoolAspect allowEmptyCommand{this};
    Utils::StringSelectionAspect linkDevice{this};
    Utils::BoolAspect sshForwardDebugServerPort{this};
    Utils::PortListAspect freePortsAspect{this};

protected:
    IDevice();

    void fromMap(const Utils::Store &map) override;
    void toMap(Utils::Store &map) const override;
    virtual void postLoad() {}

    using OpenTerminal = std::function<void(const Utils::Environment &,
                                            const Utils::FilePath &,
                                            const Utils::Continuation<> &)>;
    void setOpenTerminal(const OpenTerminal &openTerminal);
    void setDisplayType(const QString &type);
    void setOsType(Utils::OsType osType);
    void setPersistent(bool persistent);
    void setHasTemporaryTools(bool temporary);
    void setFileAccess(Utils::DeviceFileAccessPtr fileAccess, bool announce = true);
    void setFileAccessFactory(std::function<Utils::DeviceFileAccessPtr()> fileAccessFactory);

    virtual void initDeviceToolAspects();

    // Connects the device before tool detection, and ends with an error to skip it.
    virtual QtTaskTree::ExecutableItem connectRecipe(const ToolDetectionLogger &logger);

    // Drops the environment cached by systemEnvironmentWithError().
    void invalidateSystemEnvironment() const;

    // Retrieves the environment in the background, so that later requests,
    // including the ones that must not block, are answered from the cache.
    void warmSystemEnvironment() const;

    Utils::Result<Utils::Environment> getUnixEnvironment(
        const Utils::FilePath &scriptToSource = {}) const;

private:
    IDevice(const IDevice &) = delete;
    IDevice &operator=(const IDevice &) = delete;

    virtual QtTaskTree::ExecutableItem signalOperationRecipeImpl(
        const SignalOperationData &data,
        const QtTaskTree::Storage<Utils::Result<>> &resultStorage) const;

    int version() const;
    void setFromSdk();
    bool kitCreationEnabled() const;
    bool lacksDeviceToolAspects() const;
    void addMissingDeviceToolAspects();
    void startToolDetection(const QtTaskTree::Group &recipe,
                            const std::function<void(QtTaskTree::DoneWith)> &onDone);
    void cancelToolDetection();
    QtTaskTree::GroupItem createKitsTask(const ToolDetectionLogger &logger);

    const std::unique_ptr<Internal::IDevicePrivate> d;
    friend class DeviceManager;
    friend class IDeviceFactory;
};

class PROJECTEXPLORER_EXPORT DeviceConstRef
{
public:
    DeviceConstRef(const IDevice::ConstPtr &device);
    DeviceConstRef(const IDevice::Ptr &device);
    virtual ~DeviceConstRef();

    IDevice::ConstPtr lock() const;

    Utils::Id id() const;
    QString displayName() const;
    SshParameters sshParameters() const;
    Utils::FilePath filePath(const QString &pathOnDevice) const;
    QVariant extraData(Utils::Id kind) const;
    Utils::Id linkDeviceId() const;

private:
    std::weak_ptr<const IDevice> m_constDevice;
};

class PROJECTEXPLORER_EXPORT DeviceRef : public DeviceConstRef
{
public:
    DeviceRef(const IDevice::Ptr &device);

    IDevice::Ptr lock() const;

    void setDisplayName(const QString &displayName);
    void setSshParameters(const SshParameters &params);

private:
    std::weak_ptr<IDevice> m_mutableDevice;
};

class PROJECTEXPLORER_EXPORT DeviceTester : public QObject
{
    Q_OBJECT

public:
    enum TestResult { TestSuccess, TestFailure };

    virtual void testDevice() = 0;
    virtual void stopTest() = 0;

signals:
    void progressMessage(const QString &message);
    void errorMessage(const QString &message);
    void finished(ProjectExplorer::DeviceTester::TestResult result);

protected:
    explicit DeviceTester(const IDevice::Ptr &device, QObject *parent = nullptr);
    ~DeviceTester() override;
    const IDevice::Ptr &device() const { return m_device; }

private:
    const IDevice::Ptr m_device;
};

// The display of the X11 session Qt Creator runs in, empty if there is none.
PROJECTEXPLORER_EXPORT QString hostX11Display();

} // namespace ProjectExplorer
