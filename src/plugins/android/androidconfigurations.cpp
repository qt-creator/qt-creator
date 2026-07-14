// Copyright (C) 2022 The Qt Company Ltd.
// Copyright (C) 2016 BogDan Vatra <bog_dan_ro@yahoo.com>
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "androidconfigurations.h"
#include "androidconstants.h"
#include "androiddevice.h"
#include "androidqtversion.h"
#include "androidsdkmanager.h"
#include "androidtoolchain.h"
#include "androidtr.h"
#include "androidutils.h"
#include "avdmanageroutputparser.h"

#include <coreplugin/icore.h>
#include <coreplugin/messagemanager.h>

#include <java/javaconstants.h>
#include <java/javakitaspect.h>
#include <java/jdkmanager.h>

#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/environmentkitaspect.h>
#include <projectexplorer/kitmanager.h>
#include <projectexplorer/project.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/toolchainkitaspect.h>
#include <projectexplorer/toolchainmanager.h>

#include <debugger/debuggeritemmanager.h>
#include <debugger/debuggeritem.h>
#include <debugger/debuggerkitaspect.h>

#include <qtsupport/baseqtversion.h>
#include <qtsupport/qtkitaspect.h>
#include <qtsupport/qtversionmanager.h>

#include <utils/algorithm.h>
#include <utils/environment.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/persistentsettings.h>
#include <utils/qtcprocess.h>
#include <utils/qtcsettings.h>
#include <utils/stringutils.h>

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>

#include <functional>

#ifdef WITH_TESTS
#   include <QFile>
#   include <QScopeGuard>
#   include <QTemporaryDir>
#   include <QTest>
#endif // WITH_TESTS

/*
Suggested NDK and Debugger version per Qt version:

| Qt5              | Qt6       | NDK           | GDB    | LLDB   |
| ---------------- | --------- | ------------- | ------ | ------ |
| 5.12.0 - 5.13.1  |           | 19.2.5345600  | 7.11.0 |        |
| 5.13.2 - 5.15.8  | 6.0 - 6.1 | 21.3.6528147  | 8.3.0  |        |
| 5.15.9 - 5.15.16 | 6.2 - 6.3 | 22.1.7171670  | 8.3.0  | 11.0.5 |
|                  | 6.4       | 23.1.7779620  | 8.3.0  | 12.0.8 |
|                  | 6.5 - 6.6 | 25.1.8937393  |        | 14.0.6 |
|                  | 6.7 - 6.9 | 26.1.10909125 |        | 17.0.2 |
|                  | 6.10      | 27.2.12479018 |        | 18.0.3 |

< Qt 6.5: Mapping read from sdk_definitions.json
>= Qt 6.5: Mapping read from <QtDir>/modules/Core.json
*/

using namespace Java;
using namespace ProjectExplorer;
using namespace QtSupport;
using namespace QtTaskTree;
using namespace Utils;

namespace {
static Q_LOGGING_CATEGORY(avdConfigLog, "qtc.android.androidconfig", QtWarningMsg)

std::optional<FilePath> tryGetFirstDirectory(const FilePath &path, const QStringList &nameFilters)
{
    std::optional<FilePath> ret;
    path.iterateDirectory(
        [&ret](const FilePath &p) {
            if (p.exists()) {
                ret = p;
                return IterationPolicy::Stop;
            }

            return IterationPolicy::Continue;
        },
        FileFilter{nameFilters, DirFilterFlag::Dirs});

    return ret;
}
}

namespace Android::Internal {

#ifdef Q_OS_WIN32
#define ANDROID_BAT_SUFFIX ".bat"
#else
#define ANDROID_BAT_SUFFIX ""
#endif

const char JsonFilePath[] = "android/sdk_definitions.json";
const char SdkToolsUrlKey[] = "sdk_tools_url";
const char CommonKey[] = "common";
const char SdkEssentialPkgsKey[] = "sdk_essential_packages";
const char VersionsKey[] = "versions";
const char NdksSubDir[] = "ndk/";
const char SpecificQtVersionsKey[] = "specific_qt_versions";
const char DefaultVersionKey[] = "default";
const char LinuxOsKey[] = "linux";
const char WindowsOsKey[] = "windows";
const char macOsKey[] = "mac";
const char macOsX86_64Key[] = "mac_x86_64";
const char macOsArm64Key[] = "mac_arm64";

const char SettingsGroup[] = "AndroidConfigurations";
const char SDKLocationKey[] = "SDKLocation";
const char CustomNdkLocationsKey[] = "CustomNdkLocations";
const char DefaultNdkLocationKey[] = "DefaultNdkLocation";
const char SdkFullyConfiguredKey[] = "AllEssentialsInstalled";
const char SDKManagerToolArgsKey[] = "SDKManagerToolArgs";
const char OpenJDKLocationKey[] = "OpenJDKLocation";
const char OpenSslPriLocationKey[] = "OpenSSLPriLocation";
const char AutomaticKitCreationKey[] = "AutomatiKitCreation";
const char EmulatorArgsKey[] = "EmulatorArgs";
const char ShowEmulatorsInCreatorKey[] = "ShowEmulatorsInCreator";

const QLatin1String ArmToolsPrefix ("arm-linux-androideabi");
const QLatin1String X86ToolsPrefix("i686-linux-android");
const QLatin1String AArch64ToolsPrefix("aarch64-linux-android");
const QLatin1String X86_64ToolsPrefix("x86_64-linux-android");

const QLatin1String ArmToolsDisplayName("arm");
const QLatin1String X86ToolsDisplayName("i686");
const QLatin1String AArch64ToolsDisplayName("aarch64");
const QLatin1String X86_64ToolsDisplayName("x86_64");

const QLatin1String Unknown("unknown");
const QLatin1String keytoolName("keytool");
const Key changeTimeStamp("ChangeTimeStamp");

const char sdkToolsVersionKey[] = "Pkg.Revision";
const char ndkRevisionKey[] = "Pkg.Revision";
const char androidConfigurationId[] = "AndroidConfiguration";

static FilePath sdkSettingsFileName()
{
    return Core::ICore::installerResourcePath("android.xml");
}

static QString ndkPackageMarker()
{
    return QLatin1String(Constants::ndkPackageName) + ";";
}

static QString platformsPackageMarker()
{
    return QLatin1String(Constants::platformsPackageName) + ";";
}

static QString buildToolsPackageMarker()
{
    return QLatin1String(Constants::buildToolsPackageName) + ";";
}

static QString getDeviceProperty(const QString &device, const QString &property)
{
    // workaround for '????????????' serial numbers
    Process adbProc;
    adbProc.setCommand({AndroidConfig::adbToolPath(),
                        {adbSelector(device), "shell", "getprop", property}});
    adbProc.runBlocking();
    if (adbProc.result() == ProcessResult::FinishedWithSuccess)
        return adbProc.allOutput();
    return {};
}

static QLatin1String toolsPrefix(const Abi &abi)
{
    switch (abi.architecture()) {
    case Abi::ArmArchitecture:
        if (abi.wordWidth() == 64)
            return AArch64ToolsPrefix;
        return ArmToolsPrefix;
    case Abi::X86Architecture:
        if (abi.wordWidth() == 64)
            return X86_64ToolsPrefix;
        return X86ToolsPrefix;
    default:
        return Unknown;
    }
}

static FilePath lldbPathFromNdk(const FilePath &ndkLocation)
{
    const FilePath path = ndkLocation.pathAppended(Utils::HostOsInfo::withExecutableSuffix(
        QString("toolchains/llvm/prebuilt/%1/bin/lldb")
            .arg(AndroidConfig::toolchainHostFromNdk(ndkLocation))));
    return path.exists() ? path : FilePath();
}

namespace AndroidConfig {

struct SdkForQtVersions
{
    QList<QVersionNumber> versions;
    QStringList essentialPackages;

    bool containsVersion(const QVersionNumber &qtVersion) const
    {
        return versions.contains(qtVersion)
               || versions.contains(QVersionNumber(qtVersion.majorVersion(),
                                                   qtVersion.minorVersion()));
    }
};

struct AndroidConfigData
{
    void load();
    void save() const;
    void parseDependenciesJson();

    FilePath m_sdkLocation;
    FilePath m_temporarySdkToolsPath;
    QStringList m_sdkManagerToolArgs;
    FilePath m_openJDKLocation;
    FilePath m_keystoreLocation;
    FilePath m_openSslLocation;
    QString m_emulatorArgs;
    bool m_automaticKitCreation = true;
    bool m_showEmulatorsInCreator = true;
    QUrl m_sdkToolsUrl;
    QByteArray m_sdkToolsSha256;
    QStringList m_commonEssentialPkgs;
    QList<SdkForQtVersions> m_specificQtVersions;
    FilePaths m_customNdkList;
    FilePath m_defaultNdk;
    bool m_sdkFullyConfigured = false;
    QHash<QString, QString> m_serialNumberToDeviceName; // cache
};

static AndroidConfigData &config()
{
    static AndroidConfigData theAndroidConfig;
    return theAndroidConfig;
}

static FilePath ndkSubPath(const SdkForQtVersions &packages)
{
    const QString ndkPrefix = ndkPackageMarker();
    for (const QString &package : packages.essentialPackages)
        if (package.startsWith(ndkPrefix))
            return FilePath::fromString(NdksSubDir) / package.sliced(ndkPrefix.size());

    return {};
}

static FilePath ndkSubPathFromQtVersion(const QtVersion &version)
{
    if (auto androidQtVersion = dynamic_cast<const AndroidQtVersion *>(&version)) {
        bool ok;
        const AndroidQtVersion::BuiltWith bw = androidQtVersion->builtWith(&ok);
        if (ok)
            return FilePath::fromString(NdksSubDir) / bw.ndkVersion.toString();
    }

    for (const SdkForQtVersions &item : std::as_const(config().m_specificQtVersions)) {
        if (item.containsVersion(version.qtVersion()))
            return ndkSubPath(item);
    }
    return {};
}

//////////////////////////////////
// AndroidConfig
//////////////////////////////////

QLatin1String displayName(const Abi &abi)
{
    switch (abi.architecture()) {
    case Abi::ArmArchitecture:
        if (abi.wordWidth() == 64)
            return AArch64ToolsDisplayName;
        return ArmToolsDisplayName;
    case Abi::X86Architecture:
        if (abi.wordWidth() == 64)
            return X86_64ToolsDisplayName;
        return X86ToolsDisplayName;
    default:
        return Unknown;
    }
}

void AndroidConfigData::load()
{
    QtcSettings &settings = *Core::ICore::settings();
    settings.beginGroup(SettingsGroup);

    // user settings
    QVariant emulatorArgs = settings.value(EmulatorArgsKey, QString("-netdelay none -netspeed full"));
    if (emulatorArgs.typeId() == QMetaType::QStringList) // Changed in 8.0 from QStringList to QString.
        emulatorArgs = ProcessArgs::joinArgs(emulatorArgs.toStringList());
    m_emulatorArgs = emulatorArgs.toString();
    m_sdkLocation = FilePath::fromSettings(settings.value(SDKLocationKey)).cleanPath();
    m_customNdkList = FilePaths::fromSettings(settings.value(CustomNdkLocationsKey));
    m_defaultNdk = FilePath::fromSettings(settings.value(DefaultNdkLocationKey)).cleanPath();
    m_sdkManagerToolArgs = settings.value(SDKManagerToolArgsKey).toStringList();
    // The old detection wrote a trailing separator.
    m_openJDKLocation = FilePath::fromSettings(settings.value(OpenJDKLocationKey)).cleanPath();
    m_openSslLocation = FilePath::fromSettings(settings.value(OpenSslPriLocationKey));
    m_automaticKitCreation = settings.value(AutomaticKitCreationKey, true).toBool();
    m_showEmulatorsInCreator = settings.value(ShowEmulatorsInCreatorKey, true).toBool();
    m_sdkFullyConfigured = settings.value(SdkFullyConfiguredKey, false).toBool();

    PersistentSettingsReader reader;
    if (reader.load(sdkSettingsFileName())
            && settings.value(changeTimeStamp).toInt() != sdkSettingsFileName().lastModified().toMSecsSinceEpoch() / 1000) {
        // persisten settings
        m_sdkLocation = FilePath::fromSettings(
                            reader.restoreValue(SDKLocationKey, m_sdkLocation.toSettings()))
                            .cleanPath();
        m_customNdkList = FilePaths::fromSettings(reader.restoreValue(CustomNdkLocationsKey));
        m_sdkManagerToolArgs = reader.restoreValue(SDKManagerToolArgsKey, m_sdkManagerToolArgs).toStringList();
        m_openJDKLocation = FilePath::fromSettings(
            reader.restoreValue(OpenJDKLocationKey, m_openJDKLocation.toSettings())).cleanPath();
        m_openSslLocation = FilePath::fromSettings(
            reader.restoreValue(OpenSslPriLocationKey, m_openSslLocation.toSettings()));
        m_automaticKitCreation = reader.restoreValue(AutomaticKitCreationKey, m_automaticKitCreation).toBool();
        m_sdkFullyConfigured = reader.restoreValue(SdkFullyConfiguredKey, m_sdkFullyConfigured).toBool();
        // persistent settings
    }
    m_customNdkList.removeAll("");
    if (!m_defaultNdk.isEmpty() && AndroidConfig::ndkVersion(m_defaultNdk).isNull()) {
        if (avdConfigLog().isDebugEnabled())
            qCDebug(avdConfigLog).noquote() << "Clearing invalid default NDK setting:"
                                            << m_defaultNdk.toUserOutput();
        m_defaultNdk.clear();
    }
    parseDependenciesJson();

    settings.endGroup();
}

void AndroidConfigData::save() const
{
    QtcSettings &settings = *Core::ICore::settings();
    settings.beginGroup(SettingsGroup);

    const FilePath sdkSettingsFile = sdkSettingsFileName();
    if (sdkSettingsFile.exists())
        settings.setValue(changeTimeStamp, sdkSettingsFile.lastModified().toMSecsSinceEpoch() / 1000);

    // user settings
    settings.setValue(SDKLocationKey, m_sdkLocation.toSettings());
    settings.setValue(CustomNdkLocationsKey, m_customNdkList.toSettings());
    settings.setValue(DefaultNdkLocationKey, m_defaultNdk.toSettings());
    settings.setValue(SDKManagerToolArgsKey, m_sdkManagerToolArgs);
    settings.setValue(OpenJDKLocationKey, m_openJDKLocation.toSettings());
    settings.setValue(OpenSslPriLocationKey, m_openSslLocation.toSettings());
    settings.setValue(EmulatorArgsKey, m_emulatorArgs);
    settings.setValue(AutomaticKitCreationKey, m_automaticKitCreation);
    settings.setValue(ShowEmulatorsInCreatorKey, m_showEmulatorsInCreator);
    settings.setValue(SdkFullyConfiguredKey, m_sdkFullyConfigured);

    settings.endGroup();
}

void AndroidConfigData::parseDependenciesJson()
{
    const FilePath sdkConfigUserFile = Core::ICore::userResourcePath(JsonFilePath);
    const FilePath sdkConfigFile = Core::ICore::resourcePath(JsonFilePath);

    if (!sdkConfigUserFile.exists()) {
        sdkConfigUserFile.absolutePath().ensureWritableDir();
        sdkConfigFile.copyFile(sdkConfigUserFile);
    }

    if (sdkConfigFile.lastModified() > sdkConfigUserFile.lastModified()) {
        const FilePath oldUserFile = sdkConfigUserFile.stringAppended(".old");
        oldUserFile.removeFile();
        sdkConfigUserFile.renameFile(oldUserFile);
        sdkConfigFile.copyFile(sdkConfigUserFile);
    }

    const Result<QByteArray> result = sdkConfigUserFile.fileContents();
    if (!result) {
        qCDebug(
            avdConfigLog,
            "Couldn't open JSON config file %s. %s",
            qPrintable(sdkConfigUserFile.fileName()),
            qPrintable(result.error()));
        return;
    }

    QJsonObject jsonObject = QJsonDocument::fromJson(*result).object();

    if (jsonObject.contains(CommonKey) && jsonObject[CommonKey].isObject()) {
        QJsonObject commonObject = jsonObject[CommonKey].toObject();
        // Parse SDK Tools URL
        if (commonObject.contains(SdkToolsUrlKey) && commonObject[SdkToolsUrlKey].isObject()) {
            QJsonObject sdkToolsObj(commonObject[SdkToolsUrlKey].toObject());
            QString hostKey;
            if (HostOsInfo::isMacHost()) {
                const QString archKey = QString::fromLatin1(
                    HostOsInfo::hostArchitecture() == OsArchArm64 ? macOsArm64Key
                                                                  : macOsX86_64Key);
                // A file written by an older Creator only has the "mac" key.
                hostKey = sdkToolsObj.contains(archKey) ? archKey
                                                        : QString::fromLatin1(macOsKey);
            } else if (HostOsInfo::isWindowsHost()) {
                hostKey = QString::fromLatin1(WindowsOsKey);
            } else {
                hostKey = QString::fromLatin1(LinuxOsKey);
            }
            const QString sha256Key = hostKey + "_sha256";
            m_sdkToolsUrl = sdkToolsObj[hostKey].toString();
            m_sdkToolsSha256 = QByteArray::fromHex(sdkToolsObj[sha256Key].toString().toUtf8());
        }

        // Parse common essential packages
        auto appendEssentialsFromArray = [this](QJsonArray array) {
            for (const QJsonValueRef &pkg : array)
                m_commonEssentialPkgs.append(pkg.toString());
        };

        QJsonObject commonEssentials = commonObject[SdkEssentialPkgsKey].toObject();
        appendEssentialsFromArray(commonEssentials[DefaultVersionKey].toArray());

        if (HostOsInfo::isWindowsHost())
            appendEssentialsFromArray(commonEssentials[WindowsOsKey].toArray());
        else if (HostOsInfo::isMacHost())
            appendEssentialsFromArray(commonEssentials[macOsKey].toArray());
        else
            appendEssentialsFromArray(commonEssentials[LinuxOsKey].toArray());
    }

    auto fillQtVersionsRange = [](const QString &shortVersion) {
        QList<QVersionNumber> versions;
        static const QRegularExpression re(R"(([0-9]\.[0-9]+\.)\[([0-9]+)\-([0-9]+)\])");
        QRegularExpressionMatch match = re.match(shortVersion);
        if (match.hasMatch() && match.lastCapturedIndex() == 3)
            for (int i = match.captured(2).toInt(); i <= match.captured(3).toInt(); ++i)
                versions.append(QVersionNumber::fromString(match.captured(1) + QString::number(i)));
        else
            versions.append(QVersionNumber::fromString(shortVersion + ".-1"));

        return versions;
    };

    if (jsonObject.contains(SpecificQtVersionsKey) && jsonObject[SpecificQtVersionsKey].isArray()) {
        const QJsonArray versionsArray = jsonObject[SpecificQtVersionsKey].toArray();
        for (const QJsonValue &item : versionsArray) {
            QJsonObject itemObj = item.toObject();
            SdkForQtVersions specificVersion;
            const auto pkgs = itemObj[SdkEssentialPkgsKey].toArray();
            for (const QJsonValue &pkg : pkgs)
                specificVersion.essentialPackages.append(pkg.toString());
            const auto versions = itemObj[VersionsKey].toArray();
            for (const QJsonValue &pkg : versions)
                specificVersion.versions.append(fillQtVersionsRange(pkg.toString()));

            m_specificQtVersions.append(specificVersion);
        }
    }
}

static QList<int> availableNdkPlatformsLegacy(const FilePath &ndkLocation)
{
    QList<int> availableNdkPlatforms;

    ndkLocation.pathAppended("platforms")
        .iterateDirectory(
            [&availableNdkPlatforms](const FilePath &filePath) {
                const QString fileName = filePath.fileName();
                availableNdkPlatforms.push_back(fileName.mid(fileName.lastIndexOf('-') + 1).toInt());
                return IterationPolicy::Continue;
            },
            {{"android-*"}, DirFilterFlag::Dirs});

    return availableNdkPlatforms;
}

static QList<int> availableNdkPlatformsV21Plus(const FilePath &ndkLocation, const Abis &abis,
                                                 OsType hostOs)
{
    if (abis.isEmpty())
        return {};

    const QString abi = toolsPrefix(abis.first());
    const FilePath libPath =
            AndroidConfig::toolchainPathFromNdk(ndkLocation, hostOs) / "sysroot/usr/lib" / abi;
    const FilePaths dirEntries = libPath.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
    const QList<int> availableNdkPlatforms =
            Utils::transform(dirEntries, [](const FilePath &path) {
                return path.fileName().toInt(); });
    return availableNdkPlatforms;
}

static QList<int> availableNdkPlatformsImpl(const FilePath &ndkLocation, const Abis &abis,
                                              OsType hostOs)
{
    QList<int> result = availableNdkPlatformsLegacy(ndkLocation);

    if (result.isEmpty())
        result = availableNdkPlatformsV21Plus(ndkLocation, abis, hostOs);

    return Utils::sorted(std::move(result), std::greater<>());
}

static QList<int> availableNdkPlatforms(const QtVersion *qtVersion)
{
    return availableNdkPlatformsImpl(AndroidConfig::ndkLocation(qtVersion), qtVersion->qtAbis(),
                                     HostOsInfo::hostOs());
}

FilePaths getCustomNdkList()
{
    return config().m_customNdkList;
}

void addCustomNdk(const FilePath &customNdk)
{
    if (!config().m_customNdkList.contains(customNdk))
        config().m_customNdkList.append(customNdk);
}

void removeCustomNdk(const FilePath &customNdk)
{
    config().m_customNdkList.removeAll(customNdk);
}

void setDefaultNdk(const FilePath &defaultNdk)
{
    config().m_defaultNdk = defaultNdk;
}

FilePath defaultNdk()
{
    return config().m_defaultNdk;
}

FilePath openSslLocation()
{
    return config().m_openSslLocation;
}

void setOpenSslLocation(const FilePath &openSslLocation)
{
    config().m_openSslLocation = openSslLocation;
}

QStringList apiLevelNamesFor(const SdkPlatformList &platforms)
{
    return Utils::transform(platforms, AndroidConfig::apiLevelNameFor);
}

QString apiLevelNameFor(const SdkPlatform *platform)
{
    if (platform && platform->apiLevel() > 0) {
        QString sdkStylePath = platform->sdkStylePath();
        return sdkStylePath.remove("platforms;");
    }
    return {};
}

FilePath adbToolPath()
{
    return config().m_sdkLocation.pathAppended("platform-tools/adb").withExecutableSuffix();
}

FilePath emulatorToolPath()
{
    const FilePath emulatorFile
        = config().m_sdkLocation.pathAppended("emulator/emulator").withExecutableSuffix();
    return emulatorFile.exists() ? emulatorFile : FilePath();
}

FilePath sdkManagerToolPath()
{
    const FilePath sdkmanagerPath = config()
                                        .m_sdkLocation.pathAppended(Constants::cmdlineToolsName)
                                        .pathAppended("latest/bin/sdkmanager" ANDROID_BAT_SUFFIX);
    if (sdkmanagerPath.exists())
        return sdkmanagerPath;

    // If it's a first time install use the path of Constants::cmdlineToolsName temporary download
    const FilePath sdkmanagerTmpPath = config().m_temporarySdkToolsPath.pathAppended(
        "/bin/sdkmanager" ANDROID_BAT_SUFFIX);
    return sdkmanagerTmpPath.exists() ? sdkmanagerTmpPath : FilePath();
}

FilePath avdManagerToolPath()
{
    const FilePath avdmanagerPath = config()
                                        .m_sdkLocation.pathAppended(Constants::cmdlineToolsName)
                                        .pathAppended("/latest/bin/avdmanager" ANDROID_BAT_SUFFIX);
    return avdmanagerPath.exists() ? avdmanagerPath : FilePath();
}

void setTemporarySdkToolsPath(const FilePath &path)
{
    config().m_temporarySdkToolsPath = path;
}

FilePath toolchainPathFromNdk(const FilePath &ndkLocation, OsType hostOs)
{
    const FilePath tcPath = ndkLocation / "toolchains";

    const std::optional<FilePath> llvmDir = tryGetFirstDirectory(tcPath, {"llvm*"});
    if (!llvmDir)
        return {};

    const FilePath prebuiltDir = *llvmDir / "prebuilt";

    // detect toolchain host
    QStringList hostPatterns;
    switch (hostOs) {
    case OsTypeLinux:
        hostPatterns << QLatin1String("linux*");
        break;
    case OsTypeWindows:
        hostPatterns << QLatin1String("windows*");
        break;
    case OsTypeMac:
        hostPatterns << QLatin1String("darwin*");
        break;
    default: /* unknown host */ return {};
    }

    const std::optional<FilePath> toolchainDir = tryGetFirstDirectory(prebuiltDir, hostPatterns);
    if (!toolchainDir)
        return {};

    return *toolchainDir;
}

FilePath toolchainPath(const QtVersion *qtVersion)
{
    return toolchainPathFromNdk(ndkLocation(qtVersion));
}

FilePath clangPathFromNdk(const FilePath &ndkLocation)
{
    const FilePath path = toolchainPathFromNdk(ndkLocation);
    if (path.isEmpty())
        return {};
    return path.pathAppended("bin/clang").withExecutableSuffix();
}

FilePath makePathFromNdk(const FilePath &ndkLocation)
{
    return ndkLocation.pathAppended(Utils::HostOsInfo::withExecutableSuffix(
        QString("prebuilt/%1/bin/make").arg(toolchainHostFromNdk(ndkLocation))));
}

static FilePath openJDKBinPath()
{
    const FilePath path = config().m_openJDKLocation;
    return path.isEmpty() ? path : path.pathAppended("bin");
}

FilePath keytoolPath()
{
    return openJDKBinPath().pathAppended(keytoolName).withExecutableSuffix();
}

QStringList devicesCommandOutput()
{
    Process adbProcess;
    adbProcess.setCommand({adbToolPath(), {"devices"}});
    adbProcess.runBlocking();
    if (adbProcess.result() != ProcessResult::FinishedWithSuccess)
        return {};

    // mid(1) - remove "List of devices attached" header line.
    // Example output: "List of devices attached\nemulator-5554\tdevice\n\n".
    return adbProcess.allOutput().split('\n', Qt::SkipEmptyParts).mid(1);
}

ExecutableItem devicesCommandOutputRecipe(const Storage<QStringList> &outputStorage)
{
    const auto onSetup = [](Process &process) { process.setCommand({adbToolPath(), {"devices"}}); };
    const auto onDone = [outputStorage](const Process &process) {
        // mid(1) - remove "List of devices attached" header line.
        // Example output: "List of devices attached\nemulator-5554\tdevice\n\n".
        *outputStorage = process.allOutput().split('\n', Qt::SkipEmptyParts).mid(1);
    };
    return ProcessTask(onSetup, onDone);
}

bool sdkFullyConfigured() { return config().m_sdkFullyConfigured; }

void setSdkFullyConfigured(bool allEssentialsInstalled)
{
    config().m_sdkFullyConfigured = allEssentialsInstalled;
}

int getSDKVersion(const QString &device)
{
    const QString tmp = getDeviceProperty(device, "ro.build.version.sdk");
    return tmp.isEmpty() ? -1 : tmp.trimmed().toInt();
}

//!
//! \brief AndroidConfig::getProductModel
//! \param device serial number
//! \return the produce model of the device or if that cannot be read the serial number
//!
QString getProductModel(const QString &device)
{
    if (config().m_serialNumberToDeviceName.contains(device))
        return config().m_serialNumberToDeviceName.value(device);

    const QString model = getDeviceProperty(device, "ro.product.model").trimmed();
    if (model.isEmpty())
        return device;

    if (!device.startsWith("????"))
        config().m_serialNumberToDeviceName.insert(device, model);
    return model;
}

QStringList getAbis(const QString &device)
{
    const FilePath adbTool = AndroidConfig::adbToolPath();
    QStringList result;
    // First try via ro.product.cpu.abilist
    Process adbProc;
    adbProc.setCommand({adbTool,
                        {adbSelector(device), "shell", "getprop", "ro.product.cpu.abilist"}});
    adbProc.runBlocking();
    if (adbProc.result() != ProcessResult::FinishedWithSuccess)
        return result;

    QString output = adbProc.allOutput().trimmed();
    if (!output.isEmpty()) {
        QStringList result = output.split(QLatin1Char(','));
        if (!result.isEmpty())
            return result;
    }

    // Fall back to ro.product.cpu.abi, ro.product.cpu.abi2 ...
    for (int i = 1; i < 6; ++i) {
        CommandLine cmd{adbTool, {adbSelector(device), "shell", "getprop"}};
        if (i == 1)
            cmd.addArg("ro.product.cpu.abi");
        else
            cmd.addArg(QString::fromLatin1("ro.product.cpu.abi%1").arg(i));
        Process abiProc;
        abiProc.setCommand(cmd);
        abiProc.runBlocking();
        if (abiProc.result() != ProcessResult::FinishedWithSuccess)
            return result;

        QString abi = abiProc.allOutput().trimmed();
        if (abi.isEmpty())
            break;
        result << abi;
    }
    return result;
}

bool isValidNdk(const FilePath &ndkPath)
{
    if (!ndkPath.exists() || !ndkPath.pathAppended("toolchains").exists())
        return false;

    const QVersionNumber version = AndroidConfig::ndkVersion(ndkPath);
    if (version.isNull())
        return false;

    const FilePath ndkPlatformsDir = ndkPath.pathAppended("platforms");
    if (version.majorVersion() <= 22
        && (!ndkPlatformsDir.exists() || ndkPlatformsDir.pathView().contains(' ')))
        return false;
    return true;
}

QString bestNdkPlatformMatch(int target, const QtVersion *qtVersion)
{
    int minSdk = 0;
    if (qtVersion->isAndroidQtVersion())
        minSdk = static_cast<const AndroidQtVersion *>(qtVersion)->defaultMinimumSDK();
    target = std::max(minSdk, target);
    const QList<int> platforms = availableNdkPlatforms(qtVersion);
    for (const int apiLevel : platforms) {
        if (apiLevel <= target)
            return QString::fromLatin1("android-%1").arg(apiLevel);
    }
    return QString("android-%1").arg(minSdk);
}

FilePath sdkLocation()
{
    return config().m_sdkLocation;
}

void setSdkLocation(const FilePath &sdkLocation)
{
    config().m_sdkLocation = sdkLocation;
    emit AndroidConfigurations::instance()->sdkLocationChanged();
}

static FilePath sdkToolsVersionPath()
{
    const FilePath sdkVersionPaths = config()
                                         .m_sdkLocation.pathAppended(Constants::cmdlineToolsName)
                                         .pathAppended("/latest/source.properties");
    if (sdkVersionPaths.exists())
        return sdkVersionPaths;

    // If it's a first time install use the path of Constants::cmdlineToolsName temporary download
    const FilePath tmpSdkPath = config().m_temporarySdkToolsPath.pathAppended("source.properties");
    if (tmpSdkPath.exists())
        return tmpSdkPath;

    return {};
}

QVersionNumber sdkToolsVersion()
{
    if (!config().m_sdkLocation.exists())
        return {};

    const FilePath sdkToolsPropertiesPath = sdkToolsVersionPath();
    const QSettings settings(sdkToolsPropertiesPath.toFSPathString(), QSettings::IniFormat);
    return QVersionNumber::fromString(settings.value(sdkToolsVersionKey).toString());
}

QVersionNumber buildToolsVersion()
{
    //TODO: return version according to qt version
    QVersionNumber maxVersion;
    const FilePath buildToolsPath = config().m_sdkLocation.pathAppended("build-tools");
    for (const FilePath &file : buildToolsPath.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot))
        maxVersion = qMax(maxVersion, QVersionNumber::fromString(file.fileName()));
    return maxVersion;
}

QStringList sdkManagerToolArgs() { return config().m_sdkManagerToolArgs; }

void setSdkManagerToolArgs(const QStringList &args) { config().m_sdkManagerToolArgs = args; }

FilePath ndkLocation(const QtVersion *qtVersion)
{
    if (!config().m_defaultNdk.isEmpty())
        return config().m_defaultNdk; // A selected default NDK is good for any Qt version
    return sdkLocation().resolvePath(ndkSubPathFromQtVersion(*qtVersion));
}

QVersionNumber ndkVersion(const QtVersion *qtVersion)
{
    return ndkVersion(ndkLocation(qtVersion));
}

QVersionNumber ndkVersion(const FilePath &ndkPath)
{
    QVersionNumber version;
    if (!ndkPath.exists()) {
        qCDebug(avdConfigLog).noquote() << "Cannot find ndk version. Check NDK path."
                                        << ndkPath.toUserOutput();
        return version;
    }

    const FilePath ndkPropertiesPath = ndkPath.pathAppended("source.properties");
    if (ndkPropertiesPath.exists()) {
        // source.properties files exists in NDK version > 11
        QSettings settings(ndkPropertiesPath.toFSPathString(), QSettings::IniFormat);
        auto versionStr = settings.value(ndkRevisionKey).toString();
        version = QVersionNumber::fromString(versionStr);
    } else {
        // No source.properties. There should be a file named RELEASE.TXT
        const FilePath ndkReleaseTxtPath = ndkPath.pathAppended("RELEASE.TXT");
        const Result<QByteArray> content = ndkReleaseTxtPath.fileContents();
        if (content) {
            // RELEASE.TXT contains the ndk version in either of the following formats:
            // r6a
            // r10e (64 bit)
            static const QRegularExpression re("(r)(?<major>[0-9]{1,2})(?<minor>[a-z]{1,1})");
            const QRegularExpressionMatch match = re.match(QString::fromUtf8(*content));
            if (match.hasMatch()) {
                QString major = match.captured("major");
                QString minor = match.captured("minor");
                // Minor version: a = 0, b = 1, c = 2 and so on.
                // Int equivalent = minorVersionChar - 'a'. i.e. minorVersionChar - 97.
                version = QVersionNumber::fromString(QString("%1.%2.0").arg(major)
                                                     .arg((int)minor[0].toLatin1() - 97));
            } else {
                qCDebug(avdConfigLog) << "Cannot find ndk version. Cannot parse RELEASE.TXT."
                                      << *content;
            }
        } else {
            qCDebug(avdConfigLog) << "Cannot find ndk version." << content.error();
        }
    }
    return version;
}

QUrl sdkToolsUrl() { return config().m_sdkToolsUrl; }

QByteArray getSdkToolsSha256() { return config().m_sdkToolsSha256; }

static QStringList commonEssentials()
{
    return config().m_commonEssentialPkgs;
}

static QString essentialBuiltWithBuildToolsPackage(int builtWithApiVersion)
{
    // For build-tools, to avoid the situation of potentially having the essential packages
    // invalidated whenever a new minor version is released, check if any version with major
    // version matching builtWith apiVersion and use it as essential, otherwise use the any
    // other one that has an minimum major version of builtWith apiVersion.
    const BuildToolsList buildTools = sdkManager().filteredBuildTools(builtWithApiVersion);
    const BuildToolsList apiBuildTools
        = Utils::filtered(buildTools, [builtWithApiVersion] (const BuildTools *pkg) {
              return pkg->revision().majorVersion() == builtWithApiVersion; });
    const QString installedBuildTool = [apiBuildTools] () -> QString {
        for (const BuildTools *pkg : apiBuildTools) {
            if (pkg->state() == AndroidSdkPackage::Installed)
                return pkg->sdkStylePath();
        }
        return {};
    }();

    if (installedBuildTool.isEmpty()) {
        if (!apiBuildTools.isEmpty())
            return apiBuildTools.first()->sdkStylePath();
        else if (!buildTools.isEmpty())
            return buildTools.first()->sdkStylePath();
        // This means there's  something wrong with sdkmanager, return a default version anyway
        else
            return buildToolsPackageMarker() + QString::number(builtWithApiVersion) + ".0.0";
    }

    return installedBuildTool;
}

static QStringList essentialsFromQtVersion(const QtVersion &version)
{
    if (auto androidQtVersion = dynamic_cast<const AndroidQtVersion *>(&version)) {
        bool ok;
        const AndroidQtVersion::BuiltWith bw = androidQtVersion->builtWith(&ok);
        if (ok) {
            QStringList builtWithPackages;
            builtWithPackages.append(ndkPackageMarker() + bw.ndkVersion.toString());
            builtWithPackages.append(
                platformsPackageMarker() + "android-" + bw.apiVersion.toString());
            builtWithPackages.append(
                essentialBuiltWithBuildToolsPackage(bw.apiVersion.majorVersion()));

            return builtWithPackages;
        }
    }

    const QVersionNumber qtVersion = version.qtVersion();
    for (const SdkForQtVersions &item : config().m_specificQtVersions) {
        if (item.containsVersion(qtVersion))
            return item.essentialPackages;
    }
    return {};
}

QStringList allEssentials()
{
    const QtVersions installedVersions = QtVersionManager::versions(&QtVersion::isAndroidQtVersion);

    QStringList allPackages(commonEssentials());
    for (const QtVersion *version : installedVersions)
        allPackages.append(essentialsFromQtVersion(*version));
    allPackages.removeDuplicates();

    return allPackages;
}

QString optionalSystemImagePackage()
{
    const QStringList essentialPkgs(allEssentials());
    QStringList platforms = Utils::filtered(essentialPkgs, [](const QString &item) {
        return item.startsWith(platformsPackageMarker(), Qt::CaseInsensitive);
    });
    if (platforms.isEmpty())
        return {};

    platforms.sort();
    const QString platformName = platforms.last().mid(platformsPackageMarker().size());
    const int apiLevel = platformNameToApiLevel(platformName);
    if (apiLevel < 1)
        return {};

    QString hostArch = QSysInfo::currentCpuArchitecture();
    if (hostArch == "arm64")
        hostArch = ProjectExplorer::Constants::ANDROID_ABI_ARM64_V8A;
    else if (hostArch == "i386")
        hostArch = ProjectExplorer::Constants::ANDROID_ABI_X86;
    else if (hostArch == "arm")
        hostArch = ProjectExplorer::Constants::ANDROID_ABI_ARMEABI_V7A;

    const auto imageName = QLatin1String("%1;%2;google_apis_playstore;%3")
                               .arg(Constants::systemImagesPackageName, platformName, hostArch);

    const SdkPlatformList sdkPlatforms = sdkManager().filteredSdkPlatforms(
        apiLevel, AndroidSdkPackage::AnyValidState);

    if (sdkPlatforms.isEmpty())
        return {};

    const SystemImageList images = sdkPlatforms.first()->systemImages(AndroidSdkPackage::Available);
    for (const SystemImage *img : images) {
        if (img->sdkStylePath() == imageName)
            return imageName;
    }

    return {};
}

static QStringList packagesWithoutNdks(const QStringList &packages)
{
    return Utils::filtered(packages, [] (const QString &p) {
        return !p.startsWith(ndkPackageMarker());
    });
}

bool allEssentialsInstalled()
{
    QStringList essentialPkgs(allEssentials());
    const auto installedPkgs = sdkManager().installedSdkPackages();
    for (const AndroidSdkPackage *pkg : installedPkgs) {
        if (essentialPkgs.contains(pkg->sdkStylePath()))
            essentialPkgs.removeOne(pkg->sdkStylePath());
        if (essentialPkgs.isEmpty())
            break;
    }
    if (!config().m_defaultNdk.isEmpty())
        essentialPkgs = packagesWithoutNdks(essentialPkgs);
    return essentialPkgs.isEmpty() ? true : false;
}

bool sdkToolsOk()
{
    const bool exists = sdkLocation().exists();
    const bool writable = sdkLocation().isWritableDir();
    const bool sdkToolsExist = !sdkToolsVersion().isNull();
    return exists && writable && sdkToolsExist;
}

FilePath openJDKLocation() { return config().m_openJDKLocation; }

// The setting stores a directory, but follows the entry when its directory is edited.
static Id jdkTheSettingNames;

void setOpenJDKLocation(const FilePath &openJDKLocation)
{
    config().m_openJDKLocation = openJDKLocation;
    jdkTheSettingNames = JdkManager::jdkForJavaHome(openJDKLocation).id;
}

QString toolchainHost(const QtVersion *qtVersion)
{
    return toolchainHostFromNdk(ndkLocation(qtVersion));
}

QString toolchainHostFromNdk(const FilePath &ndkPath)
{
    // detect toolchain host
    QStringList hostPatterns;
    switch (HostOsInfo::hostOs()) {
    case OsTypeLinux:
        hostPatterns << QLatin1String("linux*");
        break;
    case OsTypeWindows:
        hostPatterns << QLatin1String("windows*");
        break;
    case OsTypeMac:
        hostPatterns << QLatin1String("darwin*");
        break;
    default: /* unknown host */
        return {};
    }

    const std::optional<FilePath> toolchainDir
        = tryGetFirstDirectory(ndkPath.pathAppended("prebuilt"), hostPatterns);
    if (!toolchainDir)
        return {};

    return toolchainDir->fileName();
}

QString emulatorArgs() { return config().m_emulatorArgs; }

void setEmulatorArgs(const QString &args) { config().m_emulatorArgs = args; }

bool automaticKitCreation() { return config().m_automaticKitCreation; }

void setAutomaticKitCreation(bool b) { config().m_automaticKitCreation = b; }

/*!
    Returns whether running an application on an AVD shows the emulator in
    Qt Creator, instead of in a window of its own.
*/
bool showEmulatorsInCreator()
{
#ifdef ANDROID_EMULATOR_VIEW
    return config().m_showEmulatorsInCreator;
#else
    return false;
#endif
}

void setShowEmulatorsInCreator(bool show) { config().m_showEmulatorsInCreator = show; }

FilePath defaultSdkPath()
{
    QString sdkFromEnvVar = QString::fromLocal8Bit(getenv("ANDROID_SDK_ROOT"));
    if (!sdkFromEnvVar.isEmpty())
        return FilePath::fromUserInput(sdkFromEnvVar).cleanPath();

    // Set default path of SDK as used by Android Studio
    if (HostOsInfo::isMacHost()) {
        return FilePath::fromString(
            QStandardPaths::writableLocation(QStandardPaths::HomeLocation) + "/Library/Android/sdk");
    }

    if (HostOsInfo::isWindowsHost()) {
        return FilePath::fromString(
            QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/Android/Sdk");
    }

    return FilePath::fromString(
        QStandardPaths::writableLocation(QStandardPaths::HomeLocation) + "/Android/Sdk");
}

Environment toolsEnvironment()
{
    Environment env = Environment::systemEnvironment();
    // The Android CLI that cmdline-tools >= 23 forward sdkmanager to colorizes parts of its
    // output, also when that output is redirected into a pipe. The escape sequences confuse
    // our output parsers. https://no-color.org
    env.set("NO_COLOR", "1");
    FilePath jdkLocation = openJDKLocation();
    if (!jdkLocation.isEmpty()) {
        env.set(Constants::JAVA_HOME_ENV_VAR, jdkLocation.nativePath());
        env.prependOrSetPath(jdkLocation.pathAppended("bin"));
    }
    return env;
}

static FilePath androidStudioPath()
{
#if defined(Q_OS_WIN)
    const QLatin1String registryKey("HKEY_LOCAL_MACHINE\\SOFTWARE\\Android Studio");
    const QLatin1String valueName("Path");
    const QSettings settings64(registryKey, QSettings::Registry64Format);
    const QSettings settings32(registryKey, QSettings::Registry32Format);
    return FilePath::fromUserInput(
        settings64.value(valueName, settings32.value(valueName).toString()).toString());
#else
    const FilePath home = FileUtils::homePath();
    const FilePaths candidates = HostOsInfo::isMacHost()
        ? FilePaths{"/Applications/Android Studio.app/Contents",
                    home / "Applications/Android Studio.app/Contents"}
        : FilePaths{"/opt/android-studio",
                    "/usr/local/android-studio",
                    "/snap/android-studio/current/android-studio",
                    home / "android-studio",
                    home / ".local/share/JetBrains/Toolbox/apps/android-studio"};
    return Utils::findOrDefault(candidates, &FilePath::isReadableDir);
#endif
}

// The JDK detection does not look inside applications.
FilePaths androidStudioJdks()
{
    const FilePath studio = androidStudioPath();
    if (studio.isEmpty())
        return {};

    FilePaths jdks;
    for (const QString &name : QStringList{"jbr", "jre"}) {
        FilePath jdk = studio / name;
        if (HostOsInfo::isMacHost())
            jdk = jdk / "Contents/Home";
        if (jdk.isReadableDir())
            jdks << jdk;
    }
    return jdks;
}

// The user's pick, then JAVA_HOME, then Android Studio's JDK, then the machine default.
// The Android Studio JDKs are passed in for the test.
static FilePath defaultJdkLocationImpl(const FilePaths &studioJdks)
{
    if (const Jdk chosen = JdkManager::jdk(JdkManager::chosenDefaultJdkId());
        chosen.javaHome.isLocal() && chosen.hasJava()) {
        return chosen.javaHome;
    }
    if (const Jdk ofTheEnvironment = JdkManager::jdkOfTheEnvironment();
        ofTheEnvironment.javaHome.isLocal() && ofTheEnvironment.hasJava()) {
        return ofTheEnvironment.javaHome;
    }
    for (const FilePath &javaHome : studioJdks) {
        const Jdk jdk = JdkManager::jdkForJavaHome(javaHome);
        if (jdk.hasJava())
            return jdk.javaHome;
    }
    return JdkManager::defaultJdk().javaHome;
}

static FilePath defaultJdkLocation()
{
    return defaultJdkLocationImpl(androidStudioJdks());
}

QList<Jdk> jdksOfThisMachine()
{
    return Utils::filtered(JdkManager::jdks(), [](const Jdk &jdk) {
        return jdk.javaHome.isLocal();
    });
}

Jdk jdkOfTheSettings()
{
    const auto isOffered = [](const Jdk &jdk) {
        return jdk.id.isValid() && jdk.javaHome.isLocal();
    };

    const Jdk configured = JdkManager::jdkForJavaHome(openJDKLocation());
    if (isOffered(configured))
        return configured;
    const Jdk instead = JdkManager::jdkForJavaHome(defaultJdkLocation());
    return isOffered(instead) ? instead : Jdk();
}

// Returns whether the setting changed.
static bool updateOpenJdkLocation()
{
    // Detection finishing emits jdksChanged, which brings us here again.
    if (!JdkManager::jdksWereDetected())
        return false;

    const FilePath configured = openJDKLocation();
    if (configured.isEmpty())
        return false;
    if (const Jdk named = JdkManager::jdkForJavaHome(configured); named.id.isValid()) {
        jdkTheSettingNames = named.id;
        return false;
    }

    const Jdk moved = JdkManager::jdk(jdkTheSettingNames);
    setOpenJDKLocation(moved.javaHome.isLocal() && moved.hasJava() ? moved.javaHome
                                                                  : defaultJdkLocation());
    config().save();
    return true;
}

// Marked like a JDK a kit names, so that detection can take it over later.
static void registerConfiguredJdk()
{
    const FilePath configured = openJDKLocation();
    if (!configured.isEmpty() && !JdkManager::jdkForJavaHome(configured).id.isValid())
        JdkManager::registerJavaHome(configured, {DetectionSource::Manual, JDK_NAMED_BY_A_KIT});
}

} // namespace AndroidConfig

///////////////////////////////////
// AndroidConfigurations
///////////////////////////////////

AndroidConfigurations *m_instance = nullptr;

AndroidConfigurations::AndroidConfigurations()
{
    AndroidConfig::config().load();

    m_instance = this;

    // JDK detection may still be running here, the kits do not wait for it.
    const auto setupJdk = [this] {
        AndroidConfig::registerConfiguredJdk();
        // AndroidPlugin::kitsRestored() updates the kits right after this.
        AndroidConfig::updateOpenJdkLocation();
        // JavaKitAspect has already handled the change with the old setting.
        connect(JdkManager::instance(), &JdkManager::jdksChanged, this, [] {
            if (AndroidConfig::updateOpenJdkLocation())
                updateAutomaticKitList();
        });
    };
    // When the plugin is soft-loaded the kits are already loaded, so do it right away.
    if (KitManager::isLoaded())
        setupJdk();
    else
        connect(KitManager::instance(), &KitManager::kitsLoaded, this, setupJdk,
                Qt::SingleShotConnection);

    // The Android device is set up once the devices are loaded. When the plugin is soft-loaded
    // that has already happened, so do it once the plugin has finished initializing: the Android
    // device manager does not exist yet.
    if (DeviceManager::isLoaded()) {
        QMetaObject::invokeMethod(this, [] { updateAndroidDevice(); }, Qt::QueuedConnection);
    } else {
        connect(DeviceManager::instance(), &DeviceManager::devicesLoaded,
                this, &AndroidConfigurations::updateAndroidDevice);
    }
}

void AndroidConfigurations::applyConfig()
{
    emit m_instance->aboutToUpdate();
    AndroidConfig::config().save();

    updateAndroidDevice();
    registerNewToolchains();
    updateAutomaticKitList();
    removeOldToolchains();
}

static bool matchKit(const ToolchainBundle &bundle, const Kit &kit)
{
    using namespace ProjectExplorer::Constants;
    for (const Id lang : {Id(C_LANGUAGE_ID), Id(CXX_LANGUAGE_ID)}) {
        const Toolchain * const tc = ToolchainKitAspect::toolchain(&kit, lang);
        if (!tc || tc->typeId() != Constants::ANDROID_TOOLCHAIN_TYPEID
            || tc->targetAbi() != bundle.targetAbi()) {
            return false;
        }
    }
    return true;
}

void AndroidConfigurations::registerNewToolchains()
{
    const Toolchains existingAndroidToolchains
            = ToolchainManager::toolchains(Utils::equal(&Toolchain::typeId, Id(Constants::ANDROID_TOOLCHAIN_TYPEID)));
    ToolchainManager::registerToolchains(autodetectToolchains(existingAndroidToolchains));
    registerCustomToolchainsAndDebuggers();
}

void AndroidConfigurations::removeOldToolchains()
{
    const auto invalidAndroidTcs = ToolchainManager::toolchains([](const Toolchain *tc) {
        return tc->typeId() == Constants::ANDROID_TOOLCHAIN_TYPEID && !tc->isValid();
    });
    ToolchainManager::deregisterToolchains(invalidAndroidTcs);
}

void AndroidConfigurations::removeUnusedDebuggers()
{
    const QtVersions qtVersions = QtVersionManager::versions([](const QtVersion *v) {
        return v->type() == Constants::ANDROID_QT_TYPE;
    });

    FilePaths uniqueNdks;
    for (const QtVersion *qt : qtVersions) {
        FilePath ndkLocation = AndroidConfig::ndkLocation(qt);
        if (!uniqueNdks.contains(ndkLocation))
            uniqueNdks.append(ndkLocation);
    }

    uniqueNdks.append(AndroidConfig::getCustomNdkList());

    const QList<Debugger::DebuggerItem> allDebuggers = Debugger::DebuggerItemManager::debuggers();
    for (const Debugger::DebuggerItem &debugger : allDebuggers) {
        if (!debugger.displayName().contains("Android"))
            continue;

        bool isChildOfNdk = false;
        for (const FilePath &path : uniqueNdks) {
            if (debugger.command().isChildOf(path)) {
                isChildOfNdk = true;
                break;
            }
        }

        const bool isMultiAbiNdkGdb = debugger.command().fileName().startsWith("gdb");
        const bool hasMultiAbiName = debugger.displayName().contains("Multi-Abi");

        if (debugger.detectionSource().isAutoDetected()
            && (!isChildOfNdk || (isMultiAbiNdkGdb && !hasMultiAbiName)))
            Debugger::DebuggerItemManager::deregisterDebugger(debugger.id());
    }
}

static QStringList allSupportedAbis()
{
    return QStringList{
        ProjectExplorer::Constants::ANDROID_ABI_ARMEABI_V7A,
        ProjectExplorer::Constants::ANDROID_ABI_ARM64_V8A,
        ProjectExplorer::Constants::ANDROID_ABI_X86,
        ProjectExplorer::Constants::ANDROID_ABI_X86_64,
    };
}

static bool containsAllAbis(const QStringList &abis)
{
    QStringList supportedAbis{allSupportedAbis()};
    for (const QString &abi : abis)
        if (supportedAbis.contains(abi))
            supportedAbis.removeOne(abi);

    return supportedAbis.isEmpty();
}

static QString getMultiOrSingleAbiString(const QStringList &abis)
{
    return containsAllAbis(abis) ? "Multi-Abi" : abis.join(",");
}

static Debugger::DebuggerItem existingDebugger(const FilePath &command,
                                               Debugger::DebuggerEngineType type)
{
    // check if the debugger is already registered, but ignoring the display name
    const Debugger::DebuggerItem existing = Debugger::DebuggerItemManager::findByCommand(command);

    // Return existing debugger with same command
    if (existing && existing.engineType() == type && existing.detectionSource().isAutoDetected())
        return existing;
    return {};
}

static QVariant findOrRegisterDebugger(Toolchain *tc, bool customDebugger = false)
{
    const FilePath ndk = static_cast<AndroidToolchain *>(tc)->ndkLocation();
    const FilePath lldbCommand = lldbPathFromNdk(ndk);
    const Debugger::DebuggerItem existingLldb = existingDebugger(lldbCommand,
                                                                 Debugger::LldbEngineType);
    // Return existing debugger with same command - prefer lldb (limit to sdk/ndk min version?)
    if (existingLldb)
        return existingLldb.id();

    if (lldbCommand.isEmpty())
        return {};

    // debugger not found, register a new one, check lldb
    const QString custom = customDebugger ? QString{"Custom "} : QString{};
    Debugger::DebuggerItem debugger;
    debugger.setCommand(lldbCommand);
    debugger.setEngineType(Debugger::LldbEngineType);
    debugger.setUnexpandedDisplayName(custom + Tr::tr("Android Debugger (%1, NDK %2)")
        .arg(getMultiOrSingleAbiString(allSupportedAbis()), AndroidConfig::ndkVersion(ndk).toString())
        + ' ' + debugger.engineTypeName());
    debugger.setDetectionSource(DetectionSource::FromSystem);
    debugger.reinitializeFromFile();
    return Debugger::DebuggerItemManager::registerDebugger(debugger);
}

void AndroidConfigurations::registerCustomToolchainsAndDebuggers()
{
    const Toolchains existingAndroidToolchains = ToolchainManager::toolchains(
        Utils::equal(&Toolchain::typeId, Id(Constants::ANDROID_TOOLCHAIN_TYPEID)));

    const FilePaths customNdks = AndroidConfig::getCustomNdkList();
    const Toolchains customToolchains
        = autodetectToolchainsFromNdks(existingAndroidToolchains, customNdks, true);

    ToolchainManager::registerToolchains(customToolchains);
    for (Toolchain *tc : customToolchains)
        findOrRegisterDebugger(tc, true);
}

/*!
    Keeps the JDK of \a k in step with \a jdk, the one of the Android settings.

    A kit that runs on an Android device builds with that JDK: \c
    AndroidToolchain exports it, and the one of the kit, applied after it,
    would take its place. A kit left on the JDK of the day it was made would
    send CMake and Gradle to one JDK while androiddeployqt gets the one of
    these settings.

    Only the detected kits are written to, and the field of the kit page is
    closed for them: what it offered would be written over on the next update.
    That page makes a sticky field read-only for a detected kit alone, so a
    lock on one of the user's own would hold nothing back and only hide that
    the next update overwrites what they typed.

    The other kits are let go of instead - a clone of a detected one, which
    carries its JDK but is the user's from then on, or one put together by
    hand. What was written here is taken back out, so that they build with the
    live JAVA_HOME of the toolchain and their field is theirs to fill. A JDK
    the user has put there in the meantime stays; only the lock goes.

    A configuration with no JDK in it, or one naming a JDK that is no longer
    there, says nothing at all: the toolchain exports none for it either, so
    the kits it wrote to are let go of the same way.
*/
static void followTheConfiguredJdk(Kit *k, const FilePath &jdk)
{
    if (RunDeviceTypeKitAspect::deviceTypeId(k) == Constants::ANDROID_DEVICE_TYPE
        && k->detectionSource().isAutoDetected() && jdk.exists()) {
        JavaKitAspect::setJavaHome(k, jdk);
        // What the aspect made of that JDK, rather than the JDK, since the
        // kit is let go of again by what it holds no longer being this.
        if (const QVariant taken = k->value(JavaKitAspect::id()); !taken.isNull()) {
            k->setSticky(JavaKitAspect::id(), true);
            k->setValueSilently(Constants::ANDROID_KIT_JDK, taken);
            return;
        }
    }

    const QVariant written = k->value(Constants::ANDROID_KIT_JDK);
    if (written.isNull())
        return;
    // What this plugin wrote is the entry it gave the kit, so an entry the
    // list no longer holds is no JDK of any kit and there is nothing of this
    // plugin's to let go of.
    const Jdk ofThisPlugin = JdkManager::jdk(Id::fromSetting(written));
    const bool itWrote = ofThisPlugin.id.isValid()
                         && ofThisPlugin.id == Id::fromSetting(k->value(JavaKitAspect::id()));
    if (itWrote)
        k->removeKey(JavaKitAspect::id()); // Which takes the lock with it.
    else
        k->setSticky(JavaKitAspect::id(), false);
    k->removeKeySilently(Constants::ANDROID_KIT_JDK);
}

void AndroidConfigurations::updateAutomaticKitList()
{
    const FilePath configuredJdk = AndroidConfig::openJDKLocation();
    for (Kit *k : KitManager::kits()) {
        followTheConfiguredJdk(k, configuredJdk);
        if (RunDeviceTypeKitAspect::deviceTypeId(k) == Constants::ANDROID_DEVICE_TYPE) {
            if (k->value(Constants::ANDROID_KIT_NDK).isNull() || k->value(Constants::ANDROID_KIT_SDK).isNull()) {
                if (QtVersion *qt = QtKitAspect::qtVersion(k)) {
                    k->setValueSilently(
                        Constants::ANDROID_KIT_NDK, AndroidConfig::ndkLocation(qt).toSettings());
                    k->setValue(Constants::ANDROID_KIT_SDK, AndroidConfig::sdkLocation().toSettings());
                }
            }
        }
    }

    const QList<Kit *> existingKits = Utils::filtered(KitManager::kits(), [](Kit *k) {
        Id deviceTypeId = RunDeviceTypeKitAspect::deviceTypeId(k);
        if (!k->detectionSource().isSdkProvided() && deviceTypeId == Constants::ANDROID_DEVICE_TYPE)
            return true;
        return false;
    });

    removeUnusedDebuggers();

    QHash<Abi, QList<const QtVersion *> > qtVersionsForArch;
    const QtVersions qtVersions = QtVersionManager::versions([](const QtVersion *v) {
        return v->type() == Constants::ANDROID_QT_TYPE;
    });
    for (const QtVersion *qtVersion : qtVersions) {
        const Abis qtAbis = qtVersion->qtAbis();
        if (qtAbis.empty())
            continue;
        qtVersionsForArch[qtAbis.first()].append(qtVersion);
    }

    // register new kits

    const QList<ToolchainBundle> bundles = Utils::filtered(
        ToolchainBundle::collectBundles(
            ToolchainManager::toolchains([](const Toolchain *tc) {
                return tc->detectionSource().isAutoDetected()
                    && tc->typeId() == Constants::ANDROID_TOOLCHAIN_TYPEID;
            }),
            ToolchainBundle::HandleMissing::CreateAndRegister),
        [](const ToolchainBundle &b) { return b.isCompletelyValid(); });

    QList<Kit *> unhandledKits = existingKits;
    for (const ToolchainBundle &bundle : bundles) {
        for (const QtVersion *qt : qtVersionsForArch.value(bundle.targetAbi())) {
            const FilePath tcNdk = bundle.get(&AndroidToolchain::ndkLocation);
            if (tcNdk != AndroidConfig::ndkLocation(qt))
                continue;

            Kit *existingKit = Utils::findOrDefault(existingKits, [&](const Kit *b) {
                if (qt != QtKitAspect::qtVersion(b))
                    return false;
                return matchKit(bundle, *b);
            });

            const auto initializeKit = [&bundle, qt](Kit *k) {
                const auto source = qt->detectionSource().isAutoDetected() ?
                    DetectionSource::FromSystem : DetectionSource::Manual;
                k->setDetectionSource({source, androidConfigurationId});
                RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
                followTheConfiguredJdk(k, AndroidConfig::openJDKLocation());
                ToolchainKitAspect::setBundle(k, bundle);
                QtKitAspect::setQtVersion(k, qt);
                Debugger::DebuggerKitAspect::setDebugger(
                    k, findOrRegisterDebugger(bundle.toolchains().first()));

                BuildDeviceKitAspect::setDeviceId(k, DeviceManager::defaultDesktopDevice()->id());
                k->setSticky(QtKitAspect::id(), true);
                k->setSticky(RunDeviceTypeKitAspect::id(), true);
                k->setValueSilently(
                    Constants::ANDROID_KIT_NDK, AndroidConfig::ndkLocation(qt).toSettings());
                k->setValueSilently(
                    Constants::ANDROID_KIT_SDK, AndroidConfig::sdkLocation().toSettings());
            };

            if (existingKit) {
                initializeKit(existingKit); // Update the existing kit with new data.
                unhandledKits.removeOne(existingKit);
            } else {
                KitManager::registerKit([initializeKit, qt](Kit *k) {
                    const QStringList abis
                        = static_cast<const AndroidQtVersion *>(qt)->androidAbis();
                    k->setUnexpandedDisplayName(
                        Tr::tr("%1 for Android %2")
                            .arg(QLatin1String("Qt %{Qt:Version}"), getMultiOrSingleAbiString(abis)));
                    initializeKit(k);
                });
            }
        }
    }
    // cleanup any mess that might have existed before, by removing all Android kits that
    // existed before, but weren't re-used
    unhandledKits = Utils::filtered(unhandledKits, [](Kit *k) {
        return k->detectionSource().id == androidConfigurationId;
    });
    KitManager::deregisterKits(unhandledKits);
}

AndroidConfigurations *AndroidConfigurations::instance()
{
    return m_instance;
}

void AndroidConfigurations::updateAndroidDevice()
{
    // Remove any dummy Android device, because it won't be usable.
    if (IDevice::ConstPtr dev = DeviceManager::find(Constants::ANDROID_DEVICE_ID))
       DeviceManager::removeDevice(dev->id());
    setupDevicesWatcher();
}

#ifdef WITH_TESTS

class AndroidConfigurationsTest final : public QObject
{
    Q_OBJECT

private slots:
   void testAndroidConfigAvailableNdkPlatforms_data();
   void testAndroidConfigAvailableNdkPlatforms();
   void testADetectedAndroidKitFollowsTheConfiguredJdk();
   void testAJdkTakenOutOfTheListTakesTheSettingAndTheKitsAlong();
   void testAJdkThatMovesTakesTheSettingAndTheKitsWithIt();
   void testAnAndroidKitOfTheUserIsLeftWithItsOwnJdk();
   void testTheJdkOfAKitOfAnotherPluginIsLeftAlone();
   void testTheBuildAndAndroiddeployqtGetTheSameJdk();
   void testASettingThatNamesItsJdkByALinkKeepsIt();
   void testTheEnvironmentIsFollowedBeforeAndroidStudio();
};

void AndroidConfigurationsTest::testAndroidConfigAvailableNdkPlatforms_data()
{
    QTest::addColumn<FilePath>("ndkPath");
    QTest::addColumn<Abis>("abis");
    QTest::addColumn<OsType>("hostOs");
    QTest::addColumn<QList<int> >("expectedPlatforms");

    QTest::newRow("ndkLegacy")
                << FilePath::fromUserInput(":/android/tst/ndk/19.2.5345600")
                << Abis()
                << OsTypeOther
                << QList<int>{28, 27, 26, 24, 23, 22, 21, 19, 18, 17, 16};

    const FilePath ndkV21Plus = FilePath::fromUserInput(":/android/tst/ndk/23.1.7779620");
    const QList<int> abis32Bit = {31, 30, 29, 28, 27, 26, 24, 23, 22, 21, 19, 18, 17, 16};
    const QList<int> abis64Bit = {31, 30, 29, 28, 27, 26, 24, 23, 22, 21};
    QTest::newRow("ndkV21Plus armeabi-v7a OsTypeWindows")
                << ndkV21Plus
                << Abis{androidAbi2Abi(ProjectExplorer::Constants::ANDROID_ABI_ARMEABI_V7A)}
                << OsTypeWindows
                << abis32Bit;

    QTest::newRow("ndkV21Plus arm64-v8a OsTypeLinux")
                << ndkV21Plus
                << Abis{androidAbi2Abi(ProjectExplorer::Constants::ANDROID_ABI_ARM64_V8A)}
                << OsTypeLinux
                << abis64Bit;

    QTest::newRow("ndkV21Plus x86 OsTypeMac")
                << ndkV21Plus
                << Abis{androidAbi2Abi(ProjectExplorer::Constants::ANDROID_ABI_X86)}
                << OsTypeMac
                << abis32Bit;

    QTest::newRow("ndkV21Plus x86_64 OsTypeWindows")
                << ndkV21Plus
                << Abis{androidAbi2Abi(ProjectExplorer::Constants::ANDROID_ABI_X86_64)}
                << OsTypeWindows
                << abis64Bit;
}

void AndroidConfigurationsTest::testAndroidConfigAvailableNdkPlatforms()
{
    QFETCH(FilePath, ndkPath);
    QFETCH(Abis, abis);
    QFETCH(OsType, hostOs);
    QFETCH(QList<int>, expectedPlatforms);

    const QList<int> foundPlatforms = AndroidConfig::availableNdkPlatformsImpl(ndkPath, abis, hostOs);
    QCOMPARE(foundPlatforms, expectedPlatforms);
}

// Enough of a JDK for a kit to take it: what is looked for is bin/java.
static FilePath makeFakeJdk(const QTemporaryDir &directory, const QString &name)
{
    const FilePath home = FilePath::fromString(directory.path()) / name;
    const FilePath bin = home / "bin";
    if (!bin.ensureWritableDir())
        return {};
    for (const QString &tool : {QString("java"), QString("javac")}) {
        const FilePath path = (bin / tool).withExecutableSuffix();
        if (!path.writeFileContents("#!/bin/sh\n"))
            return {};
        path.setPermissions(path.permissions() | QFile::ExeOwner | QFile::ExeUser);
    }
    return home;
}

// updateAutomaticKitList() runs over every kit of the session, so what it
// writes into the ones this test did not make - a JDK in a directory that goes
// away with the test - is put back the way it was.
struct JdkOfAKit
{
    // Whether the key was there at all: a kit set to "None" holds it with
    // nothing in it, which is a choice of the user's, while a kit that has
    // none is one the default is written into. The mark says whether the JDK
    // it holds is one it was given rather than one the user picked.
    bool namesAJdk = false;
    QVariant javaHome;
    bool isOfTheMachine = false;
    QVariant ofTheMachine;
    QVariant written;
    bool locked = false;
};

// A JDK a test names is entered into the list of the ones of the machine, and
// one the user entered is never taken out of it again: a directory that goes
// away with the test would be left in their settings for good.
struct TheJdkList
{
    QList<Jdk> jdks;
    Id chosenDefault;
};

static TheJdkList theJdkList()
{
    return {JdkManager::jdks(), JdkManager::chosenDefaultJdkId()};
}

static void putTheJdkListBack(const TheJdkList &list)
{
    JdkManager::setJdks(list.jdks, list.chosenDefault);
}

// Saved too, as the tests can make updateOpenJdkLocation() save a temporary directory.
static void putTheSettingBack(const FilePath &javaHome)
{
    AndroidConfig::setOpenJDKLocation(javaHome);
    AndroidConfig::config().save();
}

static QHash<Kit *, JdkOfAKit> theJdksOfTheKits()
{
    QHash<Kit *, JdkOfAKit> jdks;
    for (Kit *k : KitManager::kits()) {
        const Id mark = Java::Constants::JAVA_HOME_OF_THE_MACHINE;
        jdks.insert(k, {k->hasValue(JavaKitAspect::id()), k->value(JavaKitAspect::id()),
                        k->hasValue(mark), k->value(mark),
                        k->value(Constants::ANDROID_KIT_JDK),
                        k->isSticky(JavaKitAspect::id())});
    }
    return jdks;
}

static void putTheJdksOfTheKitsBack(const QHash<Kit *, JdkOfAKit> &jdks)
{
    for (Kit *k : KitManager::kits()) {
        const auto jdk = jdks.constFind(k);
        if (jdk == jdks.constEnd())
            continue;
        const Id mark = Java::Constants::JAVA_HOME_OF_THE_MACHINE;
        if (!jdk->namesAJdk)
            k->removeKey(JavaKitAspect::id());
        else
            k->setValue(JavaKitAspect::id(), jdk->javaHome);
        // After the JDK, which is what removing it takes the mark with.
        if (!jdk->isOfTheMachine)
            k->removeKeySilently(mark);
        else
            k->setValueSilently(mark, jdk->ofTheMachine);
        if (jdk->written.isNull())
            k->removeKeySilently(Constants::ANDROID_KIT_JDK);
        else
            k->setValueSilently(Constants::ANDROID_KIT_JDK, jdk->written);
        k->setSticky(JavaKitAspect::id(), jdk->locked);
    }
}

// A kit this plugin detected builds with the JDK of these settings: the one
// the toolchain exports and the one the kit names have to be the same JDK.
void AndroidConfigurationsTest::testADetectedAndroidKitFollowsTheConfiguredJdk()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath configured = makeFakeJdk(directory, "jdk-configured");
    const FilePath changedTo = makeFakeJdk(directory, "jdk-changed-to");
    QVERIFY(!configured.isEmpty());
    QVERIFY(!changedTo.isEmpty());

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();
    AndroidConfig::setOpenJDKLocation(configured);

    // Detected, as the kits of this plugin and the ones an installer brings
    // are. It comes from an installer here because a kit of this plugin's own
    // that matches no Qt version is taken for one left over and removed below.
    Kit *k = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkTestKit");
        k->setDetectionSource({DetectionSource::FromSdk, "AndroidJdkTest"});
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(k);
    const QScopeGuard cleanup([k, savedJdk, savedJdks, savedList] {
        KitManager::deregisterKit(k);
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });

    QCOMPARE(JavaKitAspect::javaHome(k), configured);

    AndroidConfig::setOpenJDKLocation(changedTo);
    AndroidConfigurations::updateAutomaticKitList();
    QVERIFY2(JavaKitAspect::javaHome(k) == changedTo,
             "the kit kept the JDK it was set up with, so its build runs with another JDK than "
             "the one androiddeployqt is given");
    QVERIFY2(k->isSticky(JavaKitAspect::id()),
             "the kit page offers to edit a JDK that the next update writes over");

    // A JDK that is not on the machine is nothing to send a kit to: the
    // toolchain exports none for one either.
    AndroidConfig::setOpenJDKLocation(FilePath::fromString(directory.path()) / "jdk-removed");
    AndroidConfigurations::updateAutomaticKitList();
    QVERIFY2(JavaKitAspect::javaHome(k).isEmpty(),
             "the kit was sent to a JDK that is not on the machine");
    QVERIFY2(!k->isSticky(JavaKitAspect::id()),
             "the kit page keeps the JDK field locked although nothing writes it any more");

    // Neither is a configuration with no JDK in it.
    AndroidConfig::setOpenJDKLocation(configured);
    AndroidConfigurations::updateAutomaticKitList();
    QCOMPARE(JavaKitAspect::javaHome(k), configured);
    QVERIFY(k->isSticky(JavaKitAspect::id()));
    AndroidConfig::setOpenJDKLocation({});
    AndroidConfigurations::updateAutomaticKitList();
    QVERIFY(JavaKitAspect::javaHome(k).isEmpty());
    QVERIFY(!k->isSticky(JavaKitAspect::id()));
}

void AndroidConfigurationsTest::testAJdkTakenOutOfTheListTakesTheSettingAndTheKitsAlong()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath configured = makeFakeJdk(directory, "jdk-configured");
    const FilePath theOther = makeFakeJdk(directory, "jdk-the-other");
    QVERIFY(!configured.isEmpty());
    QVERIFY(!theOther.isEmpty());

    QTRY_VERIFY_WITH_TIMEOUT(JdkManager::jdksWereDetected(), 60000);

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();

    Kit *k = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkRemovedTestKit");
        k->setDetectionSource({DetectionSource::FromSdk, "AndroidJdkTest"});
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(k);
    const QScopeGuard cleanup([k, savedJdk, savedJdks, savedList] {
        KitManager::deregisterKit(k);
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });

    AndroidConfig::setOpenJDKLocation(configured);
    AndroidConfig::registerConfiguredJdk();
    const Jdk entered = JdkManager::jdkForJavaHome(configured);
    QVERIFY(entered.id.isValid());

    const Jdk fallBackOn = JdkManager::registerJavaHome(theOther, DetectionSource::Manual);
    QVERIFY(fallBackOn.id.isValid());
    JdkManager::setJdks(JdkManager::jdks(), fallBackOn.id);

    AndroidConfigurations::updateAutomaticKitList();
    QCOMPARE(JavaKitAspect::javaHome(k), configured);

    const QList<Jdk> withoutIt = Utils::filtered(JdkManager::jdks(), [entered](const Jdk &jdk) {
        return jdk.id != entered.id;
    });
    JdkManager::setJdks(withoutIt, fallBackOn.id);

    QCOMPARE(AndroidConfig::openJDKLocation(), theOther);
    QCOMPARE(JavaKitAspect::javaHome(k), theOther);
}

void AndroidConfigurationsTest::testAJdkThatMovesTakesTheSettingAndTheKitsWithIt()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath configured = makeFakeJdk(directory, "jdk-17.0.8");
    const FilePath movedTo = makeFakeJdk(directory, "jdk-17.0.12");
    const FilePath theDefault = makeFakeJdk(directory, "jdk-the-default");
    QVERIFY(!configured.isEmpty());
    QVERIFY(!movedTo.isEmpty());
    QVERIFY(!theDefault.isEmpty());

    QTRY_VERIFY_WITH_TIMEOUT(JdkManager::jdksWereDetected(), 60000);

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();

    Kit *k = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkMovedTestKit");
        k->setDetectionSource({DetectionSource::FromSdk, "AndroidJdkTest"});
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(k);
    const QScopeGuard cleanup([k, savedJdk, savedJdks, savedList] {
        KitManager::deregisterKit(k);
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });

    const Jdk entered = JdkManager::registerJavaHome(configured, DetectionSource::Manual);
    QVERIFY(entered.id.isValid());
    const Jdk fallBackOn = JdkManager::registerJavaHome(theDefault, DetectionSource::Manual);
    QVERIFY(fallBackOn.id.isValid());
    JdkManager::setJdks(JdkManager::jdks(), fallBackOn.id);

    AndroidConfig::setOpenJDKLocation(configured);
    AndroidConfigurations::updateAutomaticKitList();
    QCOMPARE(JavaKitAspect::javaHome(k), configured);

    const QList<Jdk> moved = Utils::transform(JdkManager::jdks(), [entered, movedTo](Jdk jdk) {
        if (jdk.id == entered.id)
            jdk.javaHome = movedTo;
        return jdk;
    });
    JdkManager::setJdks(moved, fallBackOn.id);

    QCOMPARE(AndroidConfig::openJDKLocation(), movedTo);
    QCOMPARE(JavaKitAspect::javaHome(k), movedTo);
}

// A kit of the user's own is theirs: the kit page lets them edit its JDK - it
// makes a sticky field read-only for a detected kit alone - so this plugin
// writes none into it and takes back what it wrote into the kit it was cloned
// from.
void AndroidConfigurationsTest::testAnAndroidKitOfTheUserIsLeftWithItsOwnJdk()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath configured = makeFakeJdk(directory, "jdk-configured");
    const FilePath ofTheUser = makeFakeJdk(directory, "jdk-of-the-user");
    QVERIFY(!configured.isEmpty());
    QVERIFY(!ofTheUser.isEmpty());

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();
    AndroidConfig::setOpenJDKLocation(configured);

    Kit *detected = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkDetectedTestKit");
        k->setDetectionSource({DetectionSource::FromSdk, "AndroidJdkTest"});
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(detected);
    AndroidConfigurations::updateAutomaticKitList();

    // What Kit::clone() leaves behind: the data and the sticky flags of the
    // kit it came from, and nothing detected about it any more.
    Kit *clone = KitManager::registerKit([detected](Kit *k) {
        k->copyFrom(detected);
        k->setUnexpandedDisplayName("AndroidJdkCloneTestKit");
        k->setDetectionSource(DetectionSource::Manual);
    });
    QVERIFY(clone);
    const QScopeGuard cleanup([detected, clone, savedJdk, savedJdks, savedList] {
        KitManager::deregisterKits({detected, clone});
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });
    QCOMPARE(JavaKitAspect::javaHome(clone), configured);

    AndroidConfigurations::updateAutomaticKitList();
    QVERIFY2(JavaKitAspect::javaHome(clone).isEmpty(),
             "the clone keeps the JDK of the day it was made, which its build then uses over "
             "the one the toolchain exports");
    QVERIFY2(!clone->isSticky(JavaKitAspect::id()),
             "the JDK field of the clone is locked although the kit page lets the user edit it "
             "all the same");
    QCOMPARE(JavaKitAspect::javaHome(detected), configured);

    // A kit put together by hand is asked about by nothing here, so what the
    // user names in it is what it builds with. The default JDK of the machine
    // is no answer for it either: what the setting names reaches such a kit
    // through AndroidToolchain, which exports it as it is at the time, and a
    // JDK written into the kit would be exported over that one.
    // The looking at the machine is done on another thread, and until it has
    // come back no kit is given a JDK at all - which would have what follows
    // hold without having asked anything.
    QTRY_VERIFY_WITH_TIMEOUT(JdkManager::jdksWereDetected(), 60000);
    const Jdk defaultJdk = JdkManager::registerJavaHome(configured, DetectionSource::Manual);
    QVERIFY(defaultJdk.id.isValid());
    JdkManager::setJdks(JdkManager::jdks(), defaultJdk.id);

    Kit *ofTheirOwn = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkManualTestKit");
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(ofTheirOwn);
    const QScopeGuard cleanupOfTheirOwn([ofTheirOwn] { KitManager::deregisterKit(ofTheirOwn); });
    QVERIFY2(JavaKitAspect::javaHome(ofTheirOwn).isEmpty(),
             "a kit of the user's own was given a JDK, which nothing then keeps up to date for "
             "it and which its build uses over the one the toolchain exports");
    QVERIFY(ofTheirOwn->value(Constants::ANDROID_KIT_JDK).isNull());

    JavaKitAspect::setJavaHome(ofTheirOwn, ofTheUser);
    AndroidConfigurations::updateAutomaticKitList();
    QCOMPARE(JavaKitAspect::javaHome(ofTheirOwn), ofTheUser);

    // Even where this plugin wrote the kit before: what the user typed over it
    // is theirs, and only the lock goes.
    JavaKitAspect::setJavaHome(clone, configured);
    const QVariant written = clone->value(JavaKitAspect::id());
    JavaKitAspect::setJavaHome(clone, ofTheUser);
    clone->setSticky(JavaKitAspect::id(), true);
    clone->setValueSilently(Constants::ANDROID_KIT_JDK, written);
    AndroidConfigurations::updateAutomaticKitList();
    QCOMPARE(JavaKitAspect::javaHome(clone), ofTheUser);
    QVERIFY(!clone->isSticky(JavaKitAspect::id()));
}

// JavaKitAspect is the Java plugin's, and an installer or another plugin
// can name and lock a JDK of its own in a kit that is none of this plugin's
// business. Going over every kit is for finding the ones it wrote
// to, not for speaking about the rest.
void AndroidConfigurationsTest::testTheJdkOfAKitOfAnotherPluginIsLeftAlone()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath configured = makeFakeJdk(directory, "jdk-configured");
    const FilePath ofTheOther = makeFakeJdk(directory, "jdk-of-another-plugin");
    QVERIFY(!configured.isEmpty());
    QVERIFY(!ofTheOther.isEmpty());

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();
    AndroidConfig::setOpenJDKLocation(configured);

    Kit *k = KitManager::registerKit([ofTheOther](Kit *k) {
        k->setUnexpandedDisplayName("AnotherPluginJdkTestKit");
        k->setDetectionSource({DetectionSource::FromSdk, "AnotherPlugin"});
        RunDeviceTypeKitAspect::setDeviceTypeId(k, ProjectExplorer::Constants::DESKTOP_DEVICE_TYPE);
        JavaKitAspect::setJavaHome(k, ofTheOther);
        k->setSticky(JavaKitAspect::id(), true);
    });
    QVERIFY(k);
    const QScopeGuard cleanup([k, savedJdk, savedJdks, savedList] {
        KitManager::deregisterKit(k);
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });

    AndroidConfigurations::updateAutomaticKitList();
    QCOMPARE(JavaKitAspect::javaHome(k), ofTheOther);
    QVERIFY2(k->isSticky(JavaKitAspect::id()),
             "a lock another plugin put on the JDK field of its kit was taken off by this one");
}

// The JDK of the kit is the one answer to which JDK the build uses: what
// JAVA_HOME carries into CMake and Gradle, and what androiddeployqt is told
// of, are the same one, so that one half of a build cannot be on another JDK
// than the other.
void AndroidConfigurationsTest::testTheBuildAndAndroiddeployqtGetTheSameJdk()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath configured = makeFakeJdk(directory, "jdk-configured");
    const FilePath ofTheUser = makeFakeJdk(directory, "jdk-of-the-user");
    QVERIFY(!configured.isEmpty());
    QVERIFY(!ofTheUser.isEmpty());

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();
    AndroidConfig::setOpenJDKLocation(configured);

    Kit *detected = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkDeployTestKit");
        k->setDetectionSource({DetectionSource::FromSdk, "AndroidJdkTest"});
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(detected);
    Kit *ofTheirOwn = KitManager::registerKit([](Kit *k) {
        k->setUnexpandedDisplayName("AndroidJdkDeployManualTestKit");
        RunDeviceTypeKitAspect::setDeviceTypeId(k, Constants::ANDROID_DEVICE_TYPE);
    });
    QVERIFY(ofTheirOwn);
    const QScopeGuard cleanup([detected, ofTheirOwn, savedJdk, savedJdks, savedList] {
        KitManager::deregisterKits({detected, ofTheirOwn});
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });
    AndroidConfigurations::updateAutomaticKitList();
    JavaKitAspect::setJavaHome(ofTheirOwn, ofTheUser);

    for (Kit *k : {detected, ofTheirOwn}) {
        const FilePath named = JavaKitAspect::javaHome(k);
        QVERIFY(!named.isEmpty());
        QCOMPARE(FilePath::fromUserInput(k->buildEnvironment().value("JAVA_HOME")), named);
        QVERIFY2(javaHomeForBuild(k->buildEnvironment(), k) == named,
                 "androiddeployqt is told of another JDK than the one the build runs with, so "
                 "Gradle runs on one JDK while the configure step ran on another");
    }

    // The environment of the kit has the last word on JAVA_HOME, so what it
    // names is what androiddeployqt is told of as well.
    EnvironmentChanges changes;
    changes.setItemsFromUser({{"JAVA_HOME", ofTheUser.toUserOutput()}});
    EnvironmentKitAspect::setBuildEnvChanges(detected, changes);
    QCOMPARE(FilePath::fromUserInput(detected->buildEnvironment().value("JAVA_HOME")), ofTheUser);
    QVERIFY2(javaHomeForBuild(detected->buildEnvironment(), detected) == ofTheUser,
             "androiddeployqt was told of the JDK of the kit although the environment of that "
             "kit sends the rest of the build to another one");

    // Where nothing names one, the settings answer, which is also what
    // AndroidToolchain exports into the build.
    ofTheirOwn->removeKey(JavaKitAspect::id());
    Environment withoutJavaHome = ofTheirOwn->buildEnvironment();
    withoutJavaHome.unset(Constants::JAVA_HOME_ENV_VAR);
    QCOMPARE(javaHomeForBuild(withoutJavaHome, ofTheirOwn), configured);
}

void AndroidConfigurationsTest::testASettingThatNamesItsJdkByALinkKeepsIt()
{
    if (HostOsInfo::isWindowsHost())
        QSKIP("a directory symlink needs a privilege that the test does not have on Windows");

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath javaHome = makeFakeJdk(directory, "jdk-configured");
    QVERIFY(!javaHome.isEmpty());
    const FilePath byAnotherName = FilePath::fromString(directory.path()) / "jdk-link";
    QVERIFY(javaHome.createSymLink(byAnotherName));

    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const TheJdkList savedList = theJdkList();
    const QScopeGuard cleanup([savedJdk, savedList] {
        putTheSettingBack(savedJdk);
        putTheJdkListBack(savedList);
    });

    const Jdk entered = JdkManager::registerJavaHome(byAnotherName, DetectionSource::Manual);
    QVERIFY(entered.id.isValid());
    AndroidConfig::setOpenJDKLocation(javaHome);

    const Jdk shown = AndroidConfig::jdkOfTheSettings();
    QCOMPARE(shown.id, entered.id);
    QCOMPARE(shown.javaHome, byAnotherName);
}

void AndroidConfigurationsTest::testTheEnvironmentIsFollowedBeforeAndroidStudio()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const FilePath ofTheEnvironment = makeFakeJdk(directory, "jdk-of-the-environment");
    const FilePath ofAndroidStudio = makeFakeJdk(directory, "jbr");
    QVERIFY(!ofTheEnvironment.isEmpty());
    QVERIFY(!ofAndroidStudio.isEmpty());
    // JAVA_HOME is only taken to name a JDK with a release file.
    QVERIFY(ofTheEnvironment.pathAppended("release").writeFileContents("JAVA_VERSION=\"21\"\n"));

    const Environment savedEnvironment = Environment::systemEnvironment();
    const FilePath savedJdk = AndroidConfig::openJDKLocation();
    const QHash<Kit *, JdkOfAKit> savedJdks = theJdksOfTheKits();
    const TheJdkList savedList = theJdkList();
    const QScopeGuard cleanup([savedEnvironment, savedJdk, savedJdks, savedList] {
        Environment::setSystemEnvironment(savedEnvironment);
        putTheSettingBack(savedJdk);
        putTheJdksOfTheKitsBack(savedJdks);
        putTheJdkListBack(savedList);
    });

    Environment environment = savedEnvironment;
    environment.set(Constants::JAVA_HOME_ENV_VAR, ofTheEnvironment.nativePath());
    Environment::setSystemEnvironment(environment);

    const Jdk entered = JdkManager::registerJavaHome(ofTheEnvironment, DetectionSource::Manual);
    QVERIFY(entered.id.isValid());
    QVERIFY(JdkManager::registerJavaHome(ofAndroidStudio, DetectionSource::Manual).id.isValid());
    JdkManager::setJdks(JdkManager::jdks(), Id());

    QCOMPARE(AndroidConfig::defaultJdkLocationImpl({ofAndroidStudio}), ofTheEnvironment);
}

QObject *createAndroidConfigurationsTest()
{
    return new AndroidConfigurationsTest;
}

#endif // WITH_TESTS

void setupAndroidConfigurations()
{
    static AndroidConfigurations theAndroidConfigurations;
}

} // namespace Android::Internal

#include "androidconfigurations.moc"
