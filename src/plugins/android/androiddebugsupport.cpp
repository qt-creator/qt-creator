// Copyright (C) 2016 BogDan Vatra <bog_dan_ro@yahoo.com>
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "androiddebugsupport.h"

#include "androidconfigurations.h"
#include "androidconstants.h"
#include "androiddevice.h"
#include "androidlogcat.h"
#include "androidrunner.h"
#include "androidtr.h"
#include "androidqtversion.h"
#include "androidutils.h"
#ifdef ANDROID_EMULATOR_VIEW
#include "emulatorview.h"
#endif

#include <debugger/debuggerkitaspect.h>
#include <debugger/debuggerruncontrol.h>

#include <java/javaclasspath.h>

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/buildtargetinfo.h>
#include <projectexplorer/project.h>
#include <projectexplorer/target.h>
#include <projectexplorer/toolchain.h>

#include <qtsupport/qtkitaspect.h>

#include <QtTaskTree/QBarrier>

#include <utils/hostosinfo.h>
#include <utils/qtcprocess.h>

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>

namespace {
static Q_LOGGING_CATEGORY(androidDebugSupportLog, "qtc.android.run.androiddebugsupport", QtWarningMsg)
}

using namespace Debugger;
using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;

namespace Android::Internal {

static FilePaths getSoLibSearchPath(BuildConfiguration *bc, const QString &buildKey)
{
    if (!bc)
        return {};

    FilePaths res;
    const QStringList paths
        = bc->buildSystem()->extraData(buildKey, Constants::AndroidSoLibPath).toStringList();
    res.append(Utils::transform(paths, &FilePath::fromUserInput));

    const FilePath jsonFile = AndroidQtVersion::androidDeploymentSettings(bc);
    if (const Result<QByteArray> contents = jsonFile.fileContents()) {
        QJsonParseError error;
        QJsonDocument doc = QJsonDocument::fromJson(*contents, &error);
        if (error.error == QJsonParseError::NoError) {
            auto rootObj = doc.object();
            auto it = rootObj.find("stdcpp-path");
            if (it != rootObj.constEnd())
                res.append(FilePath::fromUserInput(it.value().toString()));
        }
    }

    FilePath::removeDuplicates(res);
    return res;
}

static FilePaths getExtraLibs(BuildConfiguration *bc, const QString &buildKey)
{
    if (!bc)
        return {};

    const QStringList paths
        = bc->buildSystem()->extraData(buildKey, Constants::AndroidExtraLibs).toStringList();
    FilePaths res = Utils::transform(paths, [](const QString &path) {
        return FilePath::fromUserInput(path).parentDir();
    });

    FilePath::removeDuplicates(res);
    return res;
}

// AndroidDebugWorkerFactory

static DebuggerRunParameters debuggerRunParameters(RunControl *runControl)
{
    DebuggerRunParameters rp = DebuggerRunParameters::fromRunControl(runControl);
    rp.setupPortsGatherer(runControl);
    rp.setSkipDebugServer(true);
    rp.setLldbPlatform("remote-android");
#ifdef ANDROID_EMULATOR_VIEW
    const auto device = static_cast<const AndroidDevice *>(runControl->device().get());
    if (device && !device->avdName().isEmpty() && showsEmulatorInCreator(device->avdName())) {
        rp.setDeviceViewFactory([avdName = device->avdName()] {
            return createAndroidEmulatorDeviceView(avdName);
        });
    }
#endif

    BuildConfiguration *bc = runControl->buildConfiguration();
    Kit *kit = runControl->kit();
    rp.setStartMode(AttachToRemoteServer);
    const QString packageName = Internal::packageName(bc);
    rp.setDisplayName(packageName);
    rp.setUseContinueInsteadOfRun(true);

    QtSupport::QtVersion *qtVersion = QtSupport::QtKitAspect::qtVersion(kit);
    if (!HostOsInfo::isWindowsHost()
        && (qtVersion && AndroidConfig::ndkVersion(qtVersion) >= QVersionNumber(11, 0, 0))) {
        qCDebug(androidDebugSupportLog) << "UseTargetAsync: " << true;
        rp.setUseTargetAsync(true);
    }

    if (rp.isCppDebugging()) {
        qCDebug(androidDebugSupportLog) << "C++ debugging enabled";
        FilePaths solibSearchPath = getSoLibSearchPath(bc, runControl->buildKey());
        if (qtVersion)
            solibSearchPath.append(qtVersion->qtSoPaths());
        const FilePaths extraLibs = getExtraLibs(bc, runControl->buildKey());
        solibSearchPath.append(extraLibs);

        FilePath buildDir = Internal::buildDirectory(bc);
        const RunConfiguration *activeRunConfig = bc->activeRunConfiguration();
        if (activeRunConfig)
            solibSearchPath.append(activeRunConfig->buildTargetInfo().workingDirectory);
        solibSearchPath.append(buildDir);
        const FilePath androidLibsPath = androidBuildDirectory(bc)
                                             .pathAppended("libs")
                                             .pathAppended(apkDevicePreferredAbi(bc));
        solibSearchPath.append(androidLibsPath);
        FilePath::removeDuplicates(solibSearchPath);
        rp.setSolibSearchPath(solibSearchPath);
        qCDebug(androidDebugSupportLog).noquote() << "SoLibSearchPath: " << solibSearchPath;
        rp.setUseExtendedRemote(true);
        const QString devicePreferredAbi = apkDevicePreferredAbi(bc);
        rp.setToolChainAbi(androidAbi2Abi(devicePreferredAbi));

        const auto androidDevice = static_cast<const AndroidDevice *>(runControl->device().get());
        rp.modifyDebuggerEnvironment({{"ANDROID_SERIAL", androidDevice->serialNumber()}});

        auto qt = static_cast<AndroidQtVersion *>(qtVersion);
        const int minimumNdk = qt ? qt->minimumNDK() : 0;

        int sdkVersion = qMax(Internal::minimumSDK(kit), minimumNdk);
        if (qtVersion) {
            const FilePath ndkLocation = AndroidConfig::ndkLocation(qtVersion);
            FilePath sysRoot = ndkLocation
                               / "platforms"
                               / QString("android-%1").arg(sdkVersion)
                               / devicePreferredAbi; // Legacy Ndk structure
            if (!sysRoot.exists())
                sysRoot = AndroidConfig::toolchainPathFromNdk(ndkLocation) / "sysroot";
            rp.setSysRoot(sysRoot);
            qCDebug(androidDebugSupportLog).noquote() << "Sysroot: " << sysRoot.toUserOutput();
        }
    }
    if (rp.isJavaDebugging()) {
        // The Java of an Android application is more than the files of the
        // project: the Java that Qt ships for Android is built into the
        // application and stepped into like any other, and it lies in the Qt
        // installation. The class path of the build configuration is what
        // knows where all of it is.
        if (const std::optional<Java::JavaClassPath> classPath = Java::javaClassPath(bc)) {
            for (const FilePath &directory : classPath->sourceDirectories)
                rp.addSearchDirectory(directory);
            qCDebug(androidDebugSupportLog).noquote()
                << "Java source directories: " << classPath->sourceDirectories;
        }
    }
    if (rp.isQmlDebugging()) {
        qCDebug(androidDebugSupportLog) << "QML debugging enabled. QML server: "
                                        << runControl->qmlChannel().toDisplayString();
        //TODO: Not sure if these are the right paths.
        if (qtVersion)
            rp.addSearchDirectory(qtVersion->qmlPath());
    }
    return rp;
}

class AndroidDebugWorkerFactory final : public RunWorkerFactory
{
public:
    AndroidDebugWorkerFactory()
    {
        setId("AndroidDebugWorkerFactory");
        setRecipeProducer([](RunControl *runControl) -> Group {
            QObject::connect(runControl, &RunControl::aboutToStart, runControl,
                             [runControl] { adoptRunControlForLogcat(runControl); });
            if (!runControl->device())
                return runControl->errorTask(Tr::tr("No Android device is available."));
            const DebuggerRunParameters rp = debuggerRunParameters(runControl);
            // androidKicker() launches the application and asks it for a TCP QML connection.
            if (rp.isNativeMixedDebugging())
                return runControl->errorTask(msgCombinedEngineUnsupported("Android"));

            const auto javaDebugChannel = std::make_shared<QString>();
            const auto kicker = [runControl, javaDebugChannel](const QStoredBarrier &barrier) {
                return androidKicker(barrier, runControl, javaDebugChannel);
            };
            const auto useJavaDebugChannel = [javaDebugChannel](DebuggerRunParameters &rp) {
                rp.setJavaDebugChannel(*javaDebugChannel);
            };
            // Stopping a debug session cancels it, which is an error, and an error in the
            // debugger would take the runner down with it. The runner has to run out
            // instead: what it forwarded and started on the device is undone only after
            // the application is gone. Asking the run control to stop is what ends it, and
            // it ends gracefully.
            const auto stopRunner = [runControl] { runControl->initiateStop(); };
            return Group {
                When (kicker) >> Do {
                    Group {
                        finishAllAndSuccess,
                        debuggerRecipe(runControl, rp, useJavaDebugChannel),
                        QSyncTask(stopRunner)
                    }
                }
            };
        });
        addSupportedRunMode(ProjectExplorer::Constants::DEBUG_RUN_MODE);
        addSupportedRunConfig(Constants::ANDROID_RUNCONFIG_ID);
    }
};

void setupAndroidDebugWorker()
{
    static AndroidDebugWorkerFactory theAndroidDebugWorkerFactory;
}

} // Android::Internal
