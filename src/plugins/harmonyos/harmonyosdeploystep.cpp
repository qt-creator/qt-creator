// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyosdeploystep.h"

#include "harmonyosconstants.h"
#include "harmonyosdebugsupport.h"
#include "harmonyosdevice.h"
#include "harmonyospackager.h"
#include "harmonyosrunconfiguration.h"
#include "harmonyossdk.h"
#include "harmonyossettings.h"
#include "harmonyostr.h"

#include <cmakeprojectmanager/cmakekitaspect.h>

#include <projectexplorer/abstractprocessstep.h>
#include <coreplugin/icore.h>
#include <coreplugin/secretaspect.h>
#include <qtsupport/qtkitaspect.h>
#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/buildstep.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/devicesupport/devicekitaspects.h>
#include <projectexplorer/kit.h>
#include <projectexplorer/processparameters.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/task.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/commandline.h>
#include <utils/elfreader.h>
#include <utils/qtcprocess.h>
#include <utils/environment.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/outputformatter.h>
#include <utils/qtcassert.h>
#include <utils/store.h>
#include <utils/stringutils.h>
#include <utils/temporaryfile.h>

#include <QtTaskTree/QBarrier>

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPointer>
#include <QRegularExpression>

using namespace ProjectExplorer;
using namespace Utils;

#ifdef WITH_TESTS
#include "harmonyosconfigurations.h"

#include <cmakeprojectmanager/cmakeconfigitem.h>

#include <QCoreApplication>
#include <QTemporaryDir>
#include <QTest>
#endif

namespace HarmonyOs::Internal {

// Signing values keyed by the QT_HARMONYOS_SIGNING_* environment variable name.
using SigningConfig = QMap<QString, QString>;

// Returns the balanced {...} object at or after "from", honouring string
// literals so that braces inside strings do not end the object.
static QString balancedBraces(const QString &text, qsizetype from)
{
    const qsizetype open = text.indexOf('{', from);
    if (open < 0)
        return {};
    int depth = 0;
    bool inString = false;
    for (qsizetype i = open; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (inString) {
            if (c == '\\')
                ++i; // Skip the escaped character.
            else if (c == '"')
                inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}' && --depth == 0) {
            return text.mid(open, i - open + 1);
        }
    }
    return {};
}

// The signing material configured in Preferences > SDKs > HarmonyOS, for projects that
// were not set up with DevEco's automatic signing. Empty unless all of it is present.
static SigningConfig signingConfigFromSettings(const Environment &env)
{
    const FilePath certificate = settings().signingCertificate();
    const FilePath profile = settings().signingProfile();
    const FilePath keystore = settings().signingKeystore();
    const QString alias = settings().signingKeyAlias();
    if (certificate.isEmpty() || profile.isEmpty() || keystore.isEmpty() || alias.isEmpty())
        return {};

    SigningConfig config;
    config.insert(Constants::SIGNING_CERT_PATH_ENV_VAR, certificate.nativePath());
    config.insert(Constants::SIGNING_PROFILE_ENV_VAR, profile.nativePath());
    config.insert(Constants::SIGNING_STORE_FILE_ENV_VAR, keystore.nativePath());
    config.insert(Constants::SIGNING_KEY_ALIAS_ENV_VAR, alias);
    for (const char *var : {Constants::SIGNING_PLAIN_KEY_PASSWORD_ENV_VAR,
                            Constants::SIGNING_PLAIN_STORE_PASSWORD_ENV_VAR}) {
        if (const QString fromEnv = env.value(QLatin1String(var)); !fromEnv.isEmpty())
            config.insert(QLatin1String(var), fromEnv);
    }
    return config;
}

// The password from the preferences wins over the one in the environment. Empty when
// neither has one.
static QString signingPassword(const QString &stored, const SigningConfig &config,
                               const char *envVar)
{
    return !stored.isEmpty() ? stored : config.value(QLatin1String(envVar));
}

class SigningPasswords
{
public:
    QString key;
    QString store;
    QStringList errors;
};

// Reads both passwords, from the keychain if they are not known yet.
static QtTaskTree::ExecutableItem signingPasswordsTask(
    const Core::SecretAspect &keyAspect, const Core::SecretAspect &storeAspect,
    const QtTaskTree::Storage<SigningPasswords> &storage)
{
    using namespace QtTaskTree;

    const auto onSetup = [&keyAspect, &storeAspect, storage](QBarrier &barrier) {
        barrier.setLimit(2);
        SigningPasswords *passwords = storage.activeStorage();
        const QPointer<QBarrier> guard(&barrier);
        const auto request = [passwords, guard](const Core::SecretAspect &aspect,
                                                QString *password) {
            aspect.requestValue([passwords, guard, password](const Result<QString> &value) {
                if (!guard)
                    return;
                if (value)
                    *password = *value;
                else
                    passwords->errors.append(value.error());
                guard->advance();
            });
        };
        // A secret that is already known is passed on right away, and the barrier
        // only counts what arrives after it is started.
        QMetaObject::invokeMethod(&barrier, [&keyAspect, &storeAspect, passwords, request] {
            request(keyAspect, &passwords->key);
            request(storeAspect, &passwords->store);
        }, Qt::QueuedConnection);
    };
    return QBarrierTask(onSetup);
}

// The profile is a PKCS#7 file whose signed content is plain JSON, so this reads it
// without touching the signature.
class ProvisioningProfile
{
public:
    QString bundleName;
    QStringList allowedAcls;
    // Unix seconds, zero where the profile does not say.
    qint64 notBefore = 0;
    qint64 notAfter = 0;
    // Only "udid" can be compared against what the device reports.
    QString deviceIdType;
    QStringList deviceIds;
};

// The signature around the JSON can hold stray braces, so the content is the first
// balanced object that parses into something a profile would say.
static QJsonObject signedContent(const QString &text)
{
    for (qsizetype at = text.indexOf('{'); at >= 0; at = text.indexOf('{', at + 1)) {
        const QString object = balancedBraces(text, at);
        if (object.isEmpty())
            continue;
        const QJsonObject json = QJsonDocument::fromJson(object.toUtf8()).object();
        if (json.contains("bundle-info"))
            return json;
    }
    return {};
}

static ProvisioningProfile readProvisioningProfile(const FilePath &profile)
{
    ProvisioningProfile result;
    const Result<QByteArray> contents = profile.fileContents();
    if (!contents)
        return result;

    const QJsonObject json = signedContent(QString::fromLatin1(*contents));
    result.bundleName = json.value("bundle-info").toObject().value("bundle-name").toString();
    for (const QJsonValue &acl : json.value("acls").toObject().value("allowed-acls").toArray())
        result.allowedAcls.append(acl.toString());

    const QJsonObject validity = json.value("validity").toObject();
    result.notBefore = validity.value("not-before").toInteger();
    result.notAfter = validity.value("not-after").toInteger();

    const QJsonObject debugInfo = json.value("debug-info").toObject();
    result.deviceIdType = debugInfo.value("device-id-type").toString();
    for (const QJsonValue &id : debugInfo.value("device-ids").toArray())
        result.deviceIds.append(id.toString());
    return result;
}

// hap-sign-tool signs whatever the profile says and it is the device that refuses,
// with a message about neither the validity window nor the device it is for. Both can
// be seen from here, so both are said here. Not fatal: the device decides, and a host
// clock that is off should not stop a deploy.
static Tasks provisioningProblems(const ProvisioningProfile &profile, const QString &udid)
{
    const auto dateText = [](qint64 seconds) {
        return QLocale::system().toString(QDateTime::fromSecsSinceEpoch(seconds),
                                          QLocale::ShortFormat);
    };
    const qint64 now = QDateTime::currentSecsSinceEpoch();

    Tasks tasks;
    if (profile.notAfter > 0 && profile.notAfter < now) {
        DeploymentTask task(Task::Error, Tr::tr("The provisioning profile expired on %1.")
                                             .arg(dateText(profile.notAfter)));
        task.setDetails({Tr::tr("A device installs a package only while the profile it was "
                                "signed with is valid. Get a new profile from the developer "
                                "account the old one came from.")});
        tasks.append(task);
    } else if (profile.notBefore > now) {
        DeploymentTask task(Task::Error, Tr::tr("The provisioning profile is valid from %1 on.")
                                             .arg(dateText(profile.notBefore)));
        task.setDetails({Tr::tr("Either the profile is not the one to use yet, or this "
                                "computer's clock is wrong.")});
        tasks.append(task);
    }

    if (!udid.isEmpty() && profile.deviceIdType == "udid" && !profile.deviceIds.isEmpty()
        && !profile.deviceIds.contains(udid, Qt::CaseInsensitive)) {
        DeploymentTask task(Task::Error,
                            Tr::tr("The provisioning profile is not for this device."));
        task.setDetails({Tr::tr("A debug profile installs only on the devices it lists under "
                                "\"device-ids\". Register this device with the developer "
                                "account and get a profile that has its UDID, which is %1.")
                             .arg(udid)});
        tasks.append(task);
    }
    return tasks;
}

// What a debug provisioning profile lists a device by. Empty when no device answers.
static QString deviceUdid(const QString &serial)
{
    const FilePath hdc = Sdk::hdcCommand(settings().sdkLocation());
    if (hdc.isEmpty())
        return {};

    CommandLine cmd{hdc};
    if (!serial.isEmpty())
        cmd.addArgs({"-t", serial});
    cmd.addArgs({"shell", "bm", "get", "--udid"});

    Process process;
    process.setCommand(cmd);
    Sdk::setupHdcProcess(process);
    process.runBlocking(std::chrono::seconds(5));

    // "udid of current device is :" and the UDID on the line below it.
    static const QRegularExpression re("\\b([0-9A-Fa-f]{64})\\b");
    const QRegularExpressionMatch match = re.match(process.cleanedStdOut());
    return match.hasMatch() ? match.captured(1) : QString();
}

// The permissions Qt asks for that a device only grants when the profile allows them.
// Falls back to the one Qt is known to ask for when the SDK cannot be read.
static QStringList aclPermissions(const FilePath &sdkRoot)
{
    const QStringList restricted = Sdk::restrictedPermissions(sdkRoot);
    return restricted.isEmpty() ? QStringList{"ohos.permission.READ_PASTEBOARD"} : restricted;
}

// A device refuses to install a package that asks for a permission the provisioning
// profile does not allow.
static Result<QStringList> dropPermissions(const FilePath &moduleJson, const QStringList &names)
{
    const Result<QByteArray> contents = moduleJson.fileContents();
    if (!contents)
        return ResultError(contents.error());

    QString text = QString::fromUtf8(*contents);
    QStringList dropped;
    for (const QString &name : names) {
        const qsizetype at = text.indexOf('"' + name + '"');
        if (at < 0)
            continue;
        // The permission sits in an object of its own, which is what has to go.
        qsizetype start = text.lastIndexOf('{', at);
        if (start < 0)
            continue;
        const QString object = balancedBraces(text, start);
        if (object.isEmpty())
            continue;
        qsizetype end = start + object.size();
        while (end < text.size() && (text.at(end) == ',' || text.at(end).isSpace()))
            ++end;
        text.remove(start, end - start);
        dropped.append(name);
    }
    if (dropped.isEmpty())
        return dropped;
    if (const Result<qint64> written = moduleJson.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return dropped;
}

static Result<> addPermission(const FilePath &moduleJson, const QString &name)
{
    const Result<QByteArray> contents = moduleJson.fileContents();
    if (!contents)
        return ResultError(contents.error());

    QString text = QString::fromUtf8(*contents);
    if (text.contains('"' + name + '"'))
        return ResultOk;

    static const QRegularExpression re("\"requestPermissions\"\\s*:\\s*\\[");
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch())
        return ResultError(Tr::tr("No permission list in \"%1\".").arg(moduleJson.toUserOutput()));

    text.insert(match.capturedEnd(), "\n        { \"name\": \"" + name + "\" },");
    if (const Result<qint64> written = moduleJson.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return ResultOk;
}

static Result<> declareLaunchScheme(const FilePath &moduleJson, const QString &scheme)
{
    const Result<QByteArray> contents = moduleJson.fileContents();
    if (!contents)
        return ResultError(contents.error());

    QString text = QString::fromUtf8(*contents);
    if (text.contains("\"" + scheme + "\""))
        return ResultOk;

    static const QRegularExpression re("\"skills\"\\s*:\\s*\\[");
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch())
        return ResultError(Tr::tr("No skill list in \"%1\".").arg(moduleJson.toUserOutput()));

    text.insert(match.capturedEnd(),
                "\n          {\n"
                "            \"actions\": [\"ohos.want.action.viewData\"],\n"
                "            \"entities\": [\"entity.system.browsable\"],\n"
                "            \"uris\": [{ \"scheme\": \"" + scheme + "\" }]\n"
                "          },");
    if (const Result<qint64> written = moduleJson.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return ResultOk;
}

// The channel is a socket on the device's own loopback. No run scheme: the host starts the
// package by name, and two packages with the scheme make the device ask which one to open.
static Result<> prepareHostRunnerManifest(const FilePath &moduleJson)
{
    return addPermission(moduleJson, "ohos.permission.INTERNET");
}

// A native package is only unpacked on the device when the module declares it.
static Result<> declareHnpPackage(const FilePath &moduleJson, const QString &fileName)
{
    const Result<QByteArray> contents = moduleJson.fileContents();
    if (!contents)
        return ResultError(contents.error());

    QString text = QString::fromUtf8(*contents);
    if (text.contains("\"hnpPackages\""))
        return ResultOk;

    static const QRegularExpression re("\"module\"\\s*:\\s*\\{");
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch())
        return ResultError(Tr::tr("No module object in \"%1\".").arg(moduleJson.toUserOutput()));

    text.insert(match.capturedEnd(),
                "\n    \"hnpPackages\": [\n"
                "      { \"package\": \"" + fileName + "\", \"type\": \"private\" }\n"
                "    ],");
    if (const Result<qint64> written = moduleJson.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return ResultOk;
}

// The generated project asks for the SDK version Qt was built against, which is not
// necessarily the one that is installed, and hvigor refuses what its SDK manager cannot find.
static Result<QString> setSdkVersion(const FilePath &buildProfile, const QString &version)
{
    const Result<QByteArray> contents = buildProfile.fileContents();
    if (!contents)
        return ResultError(contents.error());

    static const QRegularExpression re("(\"compatibleSdkVersion\"\\s*:\\s*\")([^\"]*)(\")");
    QString text = QString::fromUtf8(*contents);
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch())
        return ResultError(Tr::tr("No SDK version in \"%1\".").arg(buildProfile.toUserOutput()));
    const QString previous = match.captured(2);
    if (previous == version)
        return previous;

    text.replace(match.capturedStart(), match.capturedLength(),
                 match.captured(1) + version + match.captured(3));
    if (const Result<qint64> written = buildProfile.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return previous;
}

// A package started from the device's home screen gets its arguments from nowhere else: a
// run passes them in the Want, but nothing does when the user taps the icon. The ability
// stage the template generates is where they belong. Returns what it carried before.
static Result<QStringList> setLaunchArguments(const FilePath &abilityStage,
                                              const QStringList &arguments)
{
    const Result<QByteArray> contents = abilityStage.fileContents();
    if (!contents)
        return ResultError(contents.error());

    static const QRegularExpression re(
        "( *)(?:private|public)( static appArgs\\?: Array<string>)(;|\\s*=\\s*\\[.*?\\];)\n",
        QRegularExpression::DotMatchesEverythingOption);
    QString text = QString::fromUtf8(*contents);
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch()) {
        return ResultError(Tr::tr("No argument list in \"%1\".")
                               .arg(abilityStage.toUserOutput()));
    }

    static const QRegularExpression quoted("\"([^\"]*)\"");
    QStringList previous;
    QRegularExpressionMatchIterator it = quoted.globalMatch(match.captured(3));
    while (it.hasNext())
        previous.append(it.next().captured(1));
    if (previous == arguments)
        return previous;

    const QString indent = match.captured(1);
    QString block = indent + "public" + match.captured(2) + " = [\n";
    for (const QString &argument : arguments)
        block += indent + "  \"" + argument + "\",\n";
    block += indent + "];\n";
    text.replace(match.capturedStart(), match.capturedLength(), block);
    if (const Result<qint64> written = abilityStage.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return previous;
}

// The platform hands a run's arguments to the application in the Want, but ignores them
// once the package carries its own, and a package that is started from the home screen
// needs its own. So the ability, which is where the Want arrives, appends them.
static Result<> forwardWantArguments(const FilePath &ability)
{
    const Result<QByteArray> contents = ability.fileContents();
    if (!contents)
        return ResultError(contents.error());

    QString text = QString::fromUtf8(*contents);
    static const QRegularExpression re(
        "( *)(QAbilityStage\\.initQtAppContextIfNeeded\\([^;]*;)\n");
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch()) {
        return ResultError(Tr::tr("No application context setup in \"%1\".")
                               .arg(ability.toUserOutput()));
    }
    if (text.contains("io.qt.appArgsJson"))
        return ResultOk;

    const QString indent = match.captured(1);
    const QString block
        = indent + "const qtcArgs: string = want.parameters?.['io.qt.appArgsJson'] as string;\n"
        + indent + "if (qtcArgs) {\n"
        + indent + "  QAbilityStage.appArgs = (QAbilityStage.appArgs ?? [])\n"
        + indent + "    .concat(JSON.parse(qtcArgs) as Array<string>);\n"
        + indent + "}\n"
        + match.captured(0);
    text.replace(match.capturedStart(), match.capturedLength(), block);
    if (const Result<qint64> written = ability.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return ResultOk;
}

static Result<QString> setBundleName(const FilePath &appJson, const QString &bundleName)
{
    const Result<QByteArray> contents = appJson.fileContents();
    if (!contents)
        return ResultError(contents.error());

    static const QRegularExpression re("(\"bundleName\"\\s*:\\s*\")([^\"]*)(\")");
    QString text = QString::fromUtf8(*contents);
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch())
        return ResultError(Tr::tr("No bundle name in \"%1\".").arg(appJson.toUserOutput()));
    const QString previous = match.captured(2);
    if (previous == bundleName)
        return previous;

    text.replace(match.capturedStart(), match.capturedLength(),
                 match.captured(1) + bundleName + match.captured(3));
    if (const Result<qint64> written = appJson.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return previous;
}

// What the template dlopens and calls main() on. Retargeting it is what turns a package
// into a runner: the same package, the same bundle name and signature, but what it starts
// is the library that maps whatever the channel offers. Returns what it named before.
static Result<QString> setApplicationLibrary(const FilePath &constants, const QString &fileName)
{
    const Result<QByteArray> contents = constants.fileContents();
    if (!contents)
        return ResultError(contents.error());

    static const QRegularExpression re("(APP_LIBRARY_NAME\\s*=\\s*')([^']*)(')");
    QString text = QString::fromUtf8(*contents);
    const QRegularExpressionMatch match = re.match(text);
    if (!match.hasMatch()) {
        return ResultError(Tr::tr("No application library name in \"%1\".")
                               .arg(constants.toUserOutput()));
    }
    const QString previous = match.captured(2);
    if (previous == fileName)
        return previous;

    text.replace(match.capturedStart(), match.capturedLength(),
                 match.captured(1) + fileName + match.captured(3));
    if (const Result<qint64> written = constants.writeFileContents(text.toUtf8()); !written)
        return ResultError(written.error());
    return previous;
}

// Takes out of a package's libraries what harmonydeployqt put there of Qt: its libraries,
// its platform plugin, and the other plugins, which are all that it puts into a directory
// there. What they need of the platform stays, as the device may not have it.
static Result<> dropPackagedQt(const FilePath &libraries)
{
    FilePaths files = libraries.dirEntries(FileFilter({"libQt6*", "libqohos.so"},
                                                      DirFilterFlag::Files));
    for (const FilePath &file : std::as_const(files)) {
        if (const Result<> removed = file.removeFile(); !removed)
            return removed;
    }
    const FilePaths plugins
        = libraries.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
    for (const FilePath &directory : plugins) {
        if (const Result<> removed = directory.removeRecursively(); !removed)
            return removed;
    }
    return ResultOk;
}

bool isThisDeviceDeployment(const BuildConfiguration *bc)
{
    const DeployConfiguration *const deploy = bc->activeDeployConfiguration();
    return HostOsInfo::isHarmonyHost() && deploy
           && deploy->id() == Constants::HARMONYOS_THIS_DEVICE_DEPLOY_CONFIG_ID;
}

static Result<uint> applicationOwnerId(uint owner)
{
    constexpr uint failedLookup = 0;
    constexpr uint unknownOwner = uint(-2);
    constexpr uint firstApplicationOwner = 10000;
    if (owner == failedLookup || owner == unknownOwner)
        return ResultError(Tr::tr("Cannot tell which user owns Qt Creator's files."));
    if (owner < firstApplicationOwner) {
        return ResultError(Tr::tr("Qt Creator must run as a HarmonyOS application, but its "
                                  "files belong to system user %1.").arg(owner));
    }
    return owner;
}

Result<uint> directoryOwnerId(const FilePath &directory)
{
    return applicationOwnerId(directory.ownerId());
}

static bool requireThisDeviceDeployment(BuildStep *step, const BuildConfiguration *bc)
{
    if (isThisDeviceDeployment(bc)
        && step->stepList()->projectConfiguration() == bc->activeDeployConfiguration()) {
        return true;
    }
    emit step->addOutput(selectThisDeviceDeployment(), BuildStep::OutputFormat::ErrorMessage);
    return false;
}

static bool isPlainExecutableBuild(const BuildConfiguration *bc)
{
    if (!isThisDeviceDeployment(bc))
        return false;
    const QString buildKey = bc->activeBuildKey();
    return isPlainExecutable(applicationLibrary(bc->buildDirectory(), buildKey),
                             bc->buildSystem()->buildTarget(buildKey).targetFilePath);
}

class PackagingStep : public AbstractProcessStep
{
protected:
    using AbstractProcessStep::AbstractProcessStep;

    virtual bool initPackaging(BuildConfiguration *bc) = 0;
    virtual QtTaskTree::GroupItem packagingRecipe() = 0;
    virtual void reportPlainExecutable() {}

private:
    bool init() final
    {
        if (!AbstractProcessStep::init())
            return false;
        BuildConfiguration *const bc = buildConfiguration();
        QTC_ASSERT(bc, return false);
        m_isPlainExecutable = isPlainExecutableBuild(bc);
        if (m_isPlainExecutable) {
            reportPlainExecutable();
            return true;
        }
        return initPackaging(bc);
    }

    QtTaskTree::GroupItem runRecipe() final
    {
        return m_isPlainExecutable ? QtTaskTree::Group {} : packagingRecipe();
    }

    bool m_isPlainExecutable = false;
};

static FilePath installedPackagesDir()
{
    return Core::ICore::userResourcePath("harmonyos/installed-packages");
}

static FilePath packageDir(const BuildConfiguration *bc)
{
    if (isThisDeviceDeployment(bc)) {
        return installedPackagesDir().pathAppended(
            QString::fromLatin1(sha256Hex(bc->buildDirectory().path().toUtf8())));
    }
    return bc->buildDirectory().pathAppended("harmonyos-package");
}

static FilePath buildDirectoryRecord(const FilePath &packages)
{
    return packages.pathAppended("build-dir");
}

// The directories are named by a hash of the build directory, so the one that records a
// build directory that is gone is the only sign that nothing will use it again.
static Result<> removeStalePackageDirs(const FilePath &root)
{
    const FilePaths directories
        = root.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
    for (const FilePath &packages : directories) {
        const Result<QByteArray> recorded = buildDirectoryRecord(packages).fileContents();
        if (!recorded || FilePath::fromString(QString::fromUtf8(*recorded)).exists())
            continue;
        if (const Result<> removed = packages.removeRecursively(); !removed)
            return removed;
    }
    return ResultOk;
}

static FilePath unsignedPackagePath(const BuildConfiguration *bc, const QString &buildKey)
{
    return packageDir(bc).pathAppended(buildKey + "-unsigned.hap");
}

static FilePath signedPackagePath(const BuildConfiguration *bc, const QString &buildKey)
{
    return packageDir(bc).pathAppended(buildKey + ".hap");
}

static FilePath packageWorkDir(const FilePath &signedPackage)
{
    return signedPackage.parentDir().pathAppended("on-device")
        .pathAppended(signedPackage.fileName().chopped(QByteArray(".hap").size()));
}

static Result<> writeOwnerOnlyFile(const FilePath &file, const QByteArray &contents)
{
    if (const Result<qint64> written = file.writeFileContents(contents); !written)
        return ResultError(written.error());
    return file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
}

static FilePath installedRunNote(const FilePath &hap)
{
    return hap.stringAppended(".installed");
}

static FilePath packageRunInfo(const FilePath &hap)
{
    return hap.stringAppended(".run-info");
}

static FilePath packageDebugInfo(const FilePath &hap)
{
    return hap.stringAppended(".debug-info");
}

static FilePath installedDebugNote(const FilePath &hap)
{
    return hap.stringAppended(".debug-installed");
}

static FilePath debugServerSource(const FilePath &toolchain)
{
    const FilePath server = toolchain.pathAppended("bin/lldb-server");
    return server.isFile() ? server : FilePath();
}

static FilePath packagedDebugServer(const PackageLayout &layout)
{
    return layout.architectureLibraries().pathAppended(Constants::HARMONYOS_PACKAGED_DEBUG_SERVER);
}

static QString packagedDebugServerEntry(const PackageLayout &layout)
{
    return packagedDebugServer(layout).relativeChildPath(layout.work).path();
}

Result<InstalledRunInfo> installedRunInfo(const BuildConfiguration *bc)
{
    const FilePath hap = signedPackagePath(bc, bc->activeBuildKey());
    if (!hap.exists())
        return ResultError(Tr::tr("Deploy the application before running it."));
    const FilePath note = installedRunNote(hap);
    if (!note.exists()) {
        return ResultError(Tr::tr("The installed application cannot report to Qt Creator. "
                                  "Deploy it with Qt tools that support starting an "
                                  "installed application."));
    }
    const Result<QByteArray> contents = note.fileContents();
    if (!contents)
        return ResultError(contents.error());
    const std::optional<InstalledRunInfo> info = parseInstalledRunInfo(*contents);
    if (!info) {
        return ResultError(Tr::tr("The launch information of the installed application is "
                                  "not valid. Deploy the application again."));
    }
    return *info;
}

class PackagedDebugPieces
{
public:
    QString bundleName;
    bool debugServer = false;
    bool waitLibrary = false;
    bool applicationWaits = false;
};

static PackagedDebugPieces packagedDebugPieces(
    const PackageLayout &layout, const QString &bundleName, const QString &applicationLibrary)
{
    const QString waitLibrary = QLatin1String(Constants::HARMONYOS_WAIT_LIBRARY);
    const FilePath libraries = layout.architectureLibraries();
    PackagedDebugPieces pieces;
    pieces.bundleName = bundleName;
    pieces.debugServer = packagedDebugServer(layout).isFile()
                         && declaresExecutableBinary(
                             layout.resourceOutput().pathAppended("module.json"),
                             packagedDebugServerEntry(layout));
    pieces.waitLibrary = libraries.pathAppended(waitLibrary).isFile();
    pieces.applicationWaits = ElfReader(libraries.pathAppended(applicationLibrary))
                                  .neededLibraries()
                                  .contains(waitLibrary);
    return pieces;
}

static Result<> writePackagedDebugPieces(const FilePath &note, const PackagedDebugPieces &pieces)
{
    const QJsonObject object{{"bundleName", pieces.bundleName},
                             {"debugServer", pieces.debugServer},
                             {"waitLibrary", pieces.waitLibrary},
                             {"applicationWaits", pieces.applicationWaits}};
    return writeOwnerOnlyFile(note, QJsonDocument(object).toJson(QJsonDocument::Compact));
}

static std::optional<PackagedDebugPieces> readPackagedDebugPieces(const FilePath &note)
{
    const Result<QByteArray> contents = note.fileContents();
    if (!contents)
        return {};
    const QJsonDocument document = QJsonDocument::fromJson(*contents);
    if (!document.isObject())
        return {};
    const QJsonObject object = document.object();
    PackagedDebugPieces pieces;
    pieces.bundleName = object.value("bundleName").toString();
    pieces.debugServer = object.value("debugServer").toBool();
    pieces.waitLibrary = object.value("waitLibrary").toBool();
    pieces.applicationWaits = object.value("applicationWaits").toBool();
    return pieces;
}

static QString installedDebugProblem(const FilePath &toolchainServer,
                                     const std::optional<PackagedDebugPieces> &package)
{
    if (toolchainServer.isEmpty()) {
        return Tr::tr("The toolchain on this device has no debug server for installed "
                      "applications.");
    }
    if (!package || package->bundleName.isEmpty() || !package->debugServer
        || !package->waitLibrary) {
        return Tr::tr("The installed package has no debug server. Deploy it again.");
    }
    if (!package->applicationWaits) {
        return Tr::tr("The application does not load %1, so it cannot wait for the debugger. "
                      "Its build configuration was made before the kit linked that library: "
                      "add a new debug build configuration, build it, and deploy it again.")
            .arg(QLatin1String(Constants::HARMONYOS_WAIT_LIBRARY));
    }
    return {};
}

static std::optional<PackagedDebugPieces> installedDebugPieces(const FilePath &hap)
{
    return readPackagedDebugPieces(installedDebugNote(hap));
}

static Result<> noteInstalledPackage(const FilePath &hap, const QByteArray &runInfo,
                                     const QByteArray &debugInfo)
{
    for (const auto &[note, contents] : {std::pair(installedRunNote(hap), runInfo),
                                         std::pair(installedDebugNote(hap), debugInfo)}) {
        if (note.exists()) {
            if (const Result<> removed = note.removeFile(); !removed)
                return removed;
        }
        if (!contents.isEmpty()) {
            if (const Result<> written = writeOwnerOnlyFile(note, contents); !written)
                return written;
        }
    }
    return ResultOk;
}

Result<QString> checkInstalledDebugging(const BuildConfiguration *bc)
{
    const std::optional<PackagedDebugPieces> package
        = installedDebugPieces(signedPackagePath(bc, bc->activeBuildKey()));
    const QString problem
        = installedDebugProblem(debugServerSource(Sdk::deviceToolchainPath()), package);
    if (!problem.isEmpty())
        return ResultError(problem);
    return package->bundleName;
}

// harmonydeployqt generates into a directory beside the application target, which is the
// top of the build directory only when the application is the whole project. Qt Creator's
// own application lives in src/app, so the settings file is what says where to look.
static FilePath projectDir(const BuildConfiguration *bc)
{
    return generatedProjectDir(bc->buildDirectory(), bc->activeBuildKey());
}

static bool addTreeToHash(QCryptographicHash &hash, const FilePath &root)
{
    const FilePaths files = root.dirEntries(
        FileFilter({}, DirFilterFlag::Files | DirFilterFlag::Hidden,
                   DirIteratorFlag::Subdirectories));
    if (files.isEmpty())
        return false;

    QStringList relative;
    QHash<QString, FilePath> byName;
    for (const FilePath &file : files) {
        const QString name = file.relativePathFromDir(root);
        // hvigor builds into the first and caches into the second; the package holds
        // neither, and both change on every run.
        if (name.startsWith("build/") || name.startsWith(".cxx/"))
            continue;
        relative.append(name);
        byName.insert(name, file);
    }
    relative.sort();

    for (const QString &name : relative) {
        const Result<QByteArray> contents = byName.value(name).fileContents();
        if (!contents)
            return false;
        hash.addData(name.toUtf8());
        hash.addData(*contents);
    }
    return true;
}

static FilePath nativePackageStagingDir(const FilePath &project)
{
    return project.parentDir().pathAppended("harmonyos-hnp");
}

static FilePath stagingStamp(const FilePath &stagingDir)
{
    return stagingDir.pathAppended("server.stamp");
}

static FilePath nativePackageStamp(const FilePath &project)
{
    return stagingStamp(nativePackageStagingDir(project));
}

static FilePath debugPluginPath(const FilePath &project)
{
    return project.pathAppended("entry/libs/arm64-v8a/generic/libqtcdebug.so");
}

static bool debugServerPacked(const FilePath &project)
{
    const QByteArray state = nativePackageStamp(project).fileContents().value_or(QByteArray());
    for (const QByteArray &line : state.split('\n')) {
        const qsizetype hash = line.lastIndexOf(' ');
        if (hash > 0
            && FilePath::fromUserInput(QString::fromUtf8(line.left(hash))).fileName()
                   == "lldb-server") {
            return true;
        }
    }
    return false;
}

QString gateDebugServerProblem(const FilePath &deviceServer, const FilePath &project)
{
    const bool serverPacked = debugServerPacked(project);
    if (serverPacked && debugPluginPath(project).exists())
        return {};
    if (serverPacked) {
        return Tr::tr(
            "The package has no debug plugin, which this debug start needs. Deploy it "
            "again. If the deploy output says that the plugin cannot be built, fix "
            "that first.");
    }
    if (deviceServer.isEmpty()) {
        return Tr::tr(
            "The HarmonyOS SDK has no debug server for the device, which this debug "
            "start needs.");
    }
    return Tr::tr("The package was not deployed for this debug start. Deploy it again.");
}

// harmonydeployqt copies its template over the generated project instead of replacing it.
static Result<> dropDebugPlugin(const FilePath &project)
{
    const FilePath plugin = debugPluginPath(project);
    if (plugin.exists()) {
        if (const Result<> removed = plugin.removeFile(); !removed)
            return removed;
    }
    const FilePath generic = plugin.parentDir();
    const DirFilterFlags all = DirFilterFlag::AllEntries | DirFilterFlag::Hidden
                               | DirFilterFlag::NoDotAndDotDot;
    if (generic.isDir() && generic.dirEntries(all).isEmpty())
        return generic.removeRecursively();
    return ResultOk;
}

// Qt's make_hap target has the built package as its output. Left in place, it keeps the
// project from being generated again, and with it the manifest an earlier deploy changed.
static Result<> takeBuiltPackage(const FilePath &project, const FilePath &package)
{
    const FilePath built = project.pathAppended(
        "entry/build/default/outputs/default/entry-default-unsigned.hap");
    if (!built.exists())
        return ResultError(Tr::tr("The package \"%1\" was not built.").arg(built.toUserOutput()));
    package.parentDir().ensureWritableDir();
    package.removeFile();
    return built.renameFile(package);
}

struct DebugPieces
{
    bool server = false;
    bool plugin = false;
};

static DebugPieces debugPieces(
    BuildConfiguration::BuildType buildType,
    bool platformStart,
    bool runWithoutInstalling,
    bool hasNativePackageFiles)
{
    if (buildType != BuildConfiguration::Debug)
        return {};
    return {
        .server = !platformStart || runWithoutInstalling || hasNativePackageFiles,
        .plugin = !platformStart && !runWithoutInstalling};
}

// Not the .hap itself: repackaging the very same content yields different bytes every
// time, so the answer has to come from what goes in. Measured, the generated project is
// byte-stable across runs apart from hvigor's own scratch directories, which nothing is
// packaged from. The debug server is added to the package from a directory beside the
// generated project, so its staged content counts too - without it a package holding a
// different lldb-server looks unchanged, and the install is skipped. That directory can hold
// a whole toolchain, so it counts by the note of what it was staged from.
static QString packagedContentFingerprint(const FilePath &project)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!addTreeToHash(hash, project.pathAppended("entry")))
        return {};
    const FilePath note = nativePackageStamp(project);
    if (note.exists()) {
        const Result<QByteArray> staged = note.fileContents();
        if (!staged)
            return {};
        hash.addData(*staged);
    }
    return QString::fromLatin1(hash.result().toHex());
}

// Beside the signed package: what it was built from. hvigor and the signature cost seconds
// each, and in a run that only changed the application library the package does not change
// at all - with a runner in it, the library does not travel in the package.
static FilePath packageNote(const FilePath &hap)
{
    return hap.stringAppended(".packaged");
}

// The signature does not follow from the packaged content, so a changed certificate or
// profile has to invalidate the package as well.
static QString signingFingerprint()
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const FilePath &path : {settings().signingCertificate(), settings().signingProfile(),
                                 settings().signingKeystore()}) {
        hash.addData(path.path().toUtf8());
        hash.addData(path.lastModified().toString(Qt::ISODate).toUtf8());
    }
    hash.addData(settings().signingKeyAlias().toUtf8());
    return QString::fromLatin1(hash.result().toHex());
}

static QString packageNoteFor(const QString &content, const QString &signing)
{
    return "package=" + content + "\nsigning=" + signing + "\n";
}

static bool packageIsCurrent(const FilePath &hap, const QString &content, const QString &signing)
{
    if (content.isEmpty() || !hap.exists())
        return false;
    const Result<QByteArray> noted = packageNote(hap).fileContents();
    return noted && QString::fromUtf8(*noted) == packageNoteFor(content, signing);
}

static QSet<QString> deviceLibraries(const FilePath &sysroot)
{
    if (sysroot.isEmpty())
        return {};
    const FilePaths files = sysroot.pathAppended("usr/lib/aarch64-linux-ohos")
                                .dirEntries(FileFilter({"*.so", "*.so.*"},
                                                       DirFilterFlag::Files));
    QSet<QString> names;
    for (const FilePath &file : files)
        names.insert(file.fileName());
    return names;
}

class MissingLibrary
{
public:
    QString name;
    QString neededBy;
};

class LibraryWalk
{
public:
    QStringList added;
    QList<MissingLibrary> missing;
    QString error;
};

static LibraryWalk completeLibraries(const FilePath &libraries, const FilePaths &directories,
                                     const QSet<QString> &provided)
{
    LibraryWalk walk;
    const FilePaths staged = libraries.dirEntries(
        FileFilter({"*.so", "*.so.*"}, DirFilterFlag::Files, DirIteratorFlag::Subdirectories));

    QSet<QString> met = provided;
    for (const FilePath &file : staged) {
        if (file.parentDir() == libraries)
            met.insert(file.fileName());
    }

    FilePaths pending = staged;
    while (!pending.isEmpty()) {
        const FilePath binary = pending.takeFirst();
        for (const QString &name : ElfReader(binary).neededLibraries()) {
            if (met.contains(name))
                continue;
            met.insert(name);
            const FilePath found = findLibrary(name, directories);
            if (found.isEmpty()) {
                walk.missing.append({name, binary.fileName()});
                continue;
            }
            const FilePath target = libraries.pathAppended(name);
            if (const Result<> copied = found.copyFile(target); !copied) {
                walk.error = copied.error();
                return walk;
            }
            walk.added.append(name);
            pending.append(target);
        }
    }
    return walk;
}

// A device refuses to install a package that asks for a restricted permission its
// provisioning profile does not allow, so those are left out, and said so.
static bool dropUnallowedPermissions(
    BuildStep *step, const QStringList &restricted, const ProvisioningProfile &profile,
    const std::function<Result<QStringList>(const QStringList &)> &drop)
{
    const QStringList unwanted = Utils::filtered(restricted, [&profile](const QString &name) {
        return !profile.allowedAcls.contains(name);
    });
    if (unwanted.isEmpty())
        return true;
    const Result<QStringList> dropped = drop(unwanted);
    if (!dropped) {
        emit step->addOutput(dropped.error(), BuildStep::OutputFormat::ErrorMessage);
        return false;
    }
    if (!dropped->isEmpty()) {
        DeploymentTask task(Task::Warning,
                            Tr::tr("Dropped %1, which the provisioning profile does not allow.")
                                .arg(dropped->join(", ")));
        task.setDetails({Tr::tr("The device grants a restricted permission only to an "
                                "application whose profile lists it under \"allowed-acls\".")});
        emit step->addTask(task);
    }
    return true;
}

static FilePath deviceTool(const QString &name)
{
    return FilePath::fromString(Constants::HARMONYOS_NATIVE_PACKAGE_BIN).pathAppended(name);
}

static bool hasDeviceTool(BuildStep *step, const QString &name)
{
    if (deviceTool(name).isExecutableFile())
        return true;
    emit step->addOutput(Tr::tr("The toolchain on this device has no %1.").arg(name),
                         BuildStep::OutputFormat::ErrorMessage);
    return false;
}

// Checked when the step runs rather than in init(), which runs before the steps that
// build what is checked.
static bool hasBuilt(BuildStep *step, const FilePath &file)
{
    if (file.exists())
        return true;
    emit step->addOutput(Tr::tr("\"%1\" was not built.").arg(file.toUserOutput()),
                         BuildStep::OutputFormat::ErrorMessage);
    return false;
}

static Result<> stageFile(const FilePath &file, const FilePath &target)
{
    if (const Result<> created = target.parentDir().ensureWritableDir(); !created)
        return created;
    target.removeFile();
    return file.copyFile(target);
}

// What an installer prints is kept to judge its outcome by, since it may exit with
// success when it installed nothing.
static void captureOutput(BuildStep *step, Process &process, QString *output)
{
    output->clear();
    process.setStdOutCallback([step, output](const QString &text) {
        *output += text;
        emit step->addOutput(text, BuildStep::OutputFormat::Stdout, BuildStep::DontAppendNewline);
    });
}

static void reportLibraryWalk(BuildStep *step, const LibraryWalk &walk)
{
    if (!walk.added.isEmpty()) {
        emit step->addOutput(Tr::tr("Added %1, which the packaged binaries need.")
                                 .arg(walk.added.join(", ")),
                             BuildStep::OutputFormat::Stdout);
    }
    if (!walk.missing.isEmpty()) {
        QStringList names;
        QStringList details;
        for (const MissingLibrary &library : walk.missing) {
            names.append(library.name);
            details.append(Tr::tr("%1 is needed by %2.")
                               .arg(library.name, library.neededBy));
        }
        const QString summary = Tr::tr("Missing from the package: %1.").arg(names.join(", "));
        emit step->addOutput(summary + ' ' + details.join(' '),
                             BuildStep::OutputFormat::NormalMessage);
        DeploymentTask task(Task::Warning, summary);
        details.append(Tr::tr("The device does not provide them either, so whatever "
                              "needs them will fail to load. Name the prefix they are "
                              "installed under - the directory their \"lib\" is in - "
                              "in QT_ADDITIONAL_PACKAGES_PREFIX_PATH, and configure the "
                              "project again."));
        task.setDetails(details);
        emit step->addTask(task);
    }
}

static bool completePackagedLibraries(BuildStep *step, const FilePath &libraries,
                                      const FilePaths &directories, const QSet<QString> &provided)
{
    const LibraryWalk walk = completeLibraries(libraries, directories, provided);
    if (!walk.error.isEmpty()) {
        emit step->addOutput(walk.error, BuildStep::OutputFormat::ErrorMessage);
        return false;
    }
    reportLibraryWalk(step, walk);
    return true;
}

class PackageStaging
{
public:
    FilePath applicationLibrary;
    FilePaths otherFiles;
    FilePath waitLibrary;
    FilePaths directories;
    QSet<QString> provided;
    FilePath debugServer;
};

static Result<LibraryWalk> stagePackageLibraries(const PackageLayout &layout,
                                                 const PackageStaging &staging)
{
    const FilePath libraries = layout.architectureLibraries();
    for (const FilePath &file : FilePaths{staging.applicationLibrary} + staging.otherFiles) {
        if (const Result<> staged = stageFile(file, libraries.pathAppended(file.fileName()));
            !staged) {
            return ResultError(staged.error());
        }
    }
    const QString waitLibrary = QLatin1String(Constants::HARMONYOS_WAIT_LIBRARY);
    if (!staging.waitLibrary.isEmpty()) {
        if (const Result<> staged = stageFile(staging.waitLibrary,
                                              libraries.pathAppended(waitLibrary));
            !staged) {
            return ResultError(staged.error());
        }
    } else if (ElfReader(libraries.pathAppended(staging.applicationLibrary.fileName()))
                   .neededLibraries()
                   .contains(waitLibrary)) {
        return ResultError(Tr::tr("The application library needs %1 to start, which cannot be "
                                  "built with the toolchain on this device.")
                               .arg(waitLibrary));
    }

    const LibraryWalk walk = completeLibraries(libraries, staging.directories, staging.provided);
    if (!walk.error.isEmpty())
        return ResultError(walk.error);

    const QStringList names = Utils::transform(
        libraries.dirEntries(FileFilter({}, DirFilterFlag::Files)), &FilePath::fileName);
    const Result<QByteArray> info = packageContextInfo(layout, names);
    if (!info)
        return ResultError(info.error());
    if (const Result<qint64> written = layout.contextInfo().writeFileContents(*info); !written)
        return ResultError(written.error());

    if (!staging.debugServer.isEmpty()) {
        if (const Result<> staged = stageFile(staging.debugServer, packagedDebugServer(layout));
            !staged) {
            return ResultError(staged.error());
        }
    }
    return walk;
}

// What a native package is made of: the toolchain by the stamp its layout carries, which
// stands for hundreds of megabytes, and the other files by their content. Empty when there
// is nothing to pack.
static QByteArray nativePackageState(const FilePath &toolchain, const FilePaths &files)
{
    QByteArray state;
    if (!toolchain.isEmpty())
        state = toolchain.pathAppended("qtctools.stamp").fileContents().value_or("?");
    for (const FilePath &file : files) {
        const Result<QByteArray> contents = file.fileContents();
        state += '\n' + file.toFSPathString().toUtf8() + ' '
                 + (contents ? QCryptographicHash::hash(*contents, QCryptographicHash::Sha256)
                                   .toHex()
                             : QByteArray("?"));
    }
    return state;
}

static Result<> stageNativePackageFiles(const FilePaths &files, const FilePath &binDir)
{
    if (const Result<> created = binDir.ensureWritableDir(); !created)
        return created;
    const QFile::Permissions permissions = QFile::ReadOwner | QFile::WriteOwner
                                           | QFile::ExeOwner | QFile::ReadGroup
                                           | QFile::ExeGroup | QFile::ReadOther
                                           | QFile::ExeOther;
    for (const FilePath &file : files) {
        if (!file.isFile()) {
            return ResultError(Tr::tr("\"%1\" is not a file, so it cannot go into the "
                                      "native package.").arg(file.toUserOutput()));
        }
        const FilePath target = binDir.pathAppended(file.fileName());
        target.removeFile();
        if (const Result<> copied = file.copyFile(target); !copied)
            return copied;
        if (const Result<> set = target.setPermissions(permissions); !set)
            return set;
    }
    return ResultOk;
}

struct StagedNativePackage
{
    FilePath source; // Empty when the package packed earlier is still current.
    QByteArray state; // Empty when there is nothing to pack.
};

// Lays out what the native package is made of, which with a toolchain in it means copying
// hundreds of megabytes, so it runs off the GUI thread. A package made of the very same
// parts is used again.
static Result<StagedNativePackage> stageNativePackage(const std::function<bool()> &isCanceled,
                                                      const FilePath &deviceSdk,
                                                      const FilePaths &contents,
                                                      const FilePath &stagingDir,
                                                      const FilePath &packed)
{
    const FilePath cache = stagingDir.pathAppended("toolchain");
    FilePath toolchain;
    if (deviceSdk.isEmpty()) {
        if (cache.exists() && !cache.removeRecursively())
            return ResultError(Tr::tr("Cannot remove \"%1\".").arg(cache.toUserOutput()));
    } else {
        const Result<FilePath> tree = Sdk::deviceToolchainPackage(deviceSdk, cache, isCanceled);
        if (!tree)
            return ResultError(tree.error());
        toolchain = *tree;
    }

    const QByteArray state = nativePackageState(toolchain, contents);
    const FilePath note = stagingStamp(stagingDir);
    if (!state.isEmpty() && packed.exists()
        && note.fileContents().value_or(QByteArray()) == state) {
        return StagedNativePackage{{}, state};
    }
    const FilePath source = stagingDir.pathAppended("server");
    note.removeFile();
    if (source.exists() && !source.removeRecursively())
        return ResultError(Tr::tr("Cannot replace \"%1\".").arg(source.toUserOutput()));
    if (state.isEmpty())
        return StagedNativePackage{};

    if (!toolchain.isEmpty()) {
        // File by file, so that a cancel is seen between them.
        const Result<FileUtils::CopyResult> copied = FileUtils::copyRecursively(
            toolchain, source,
            [&isCanceled](const FilePath &from,
                          const FilePath &to) -> Result<FileUtils::CopyResult> {
                if (isCanceled())
                    return FileUtils::CopyResult::Canceled;
                if (const Result<> done = from.copyFile(to); !done)
                    return ResultError(done.error());
                return FileUtils::CopyResult::Done;
            });
        if (!copied)
            return ResultError(copied.error());
        if (*copied == FileUtils::CopyResult::Canceled)
            return ResultError(Tr::tr("Canceled."));
        // What tells the assembled tree apart from the SDK it came from is of no use on
        // the device.
        source.pathAppended("qtctools.stamp").removeFile();
    }
    if (isCanceled())
        return ResultError(Tr::tr("Canceled."));
    if (const Result<> staged = stageNativePackageFiles(contents, source.pathAppended("bin"));
        !staged) {
        return ResultError(staged.error());
    }
    return StagedNativePackage{source, state};
}

// Builds the .hap via the Qt-generated CMake "<target>_make_hap" target.
class MakeHapStep final : public AbstractProcessStep
{
public:
    MakeHapStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        setDisplayName(Tr::tr("Build HarmonyOS package (.hap)"));
        setSummaryUpdater([this] {
            const QString target = makeHapTarget();
            return QString("<b>" + Tr::tr("Build HarmonyOS package:") + "</b> "
                           + (target.isEmpty() ? Tr::tr("(no target)") : target));
        });
    }

private:
    QString makeHapTarget() const
    {
        const QString buildKey = buildConfiguration()->activeBuildKey();
        return buildKey.isEmpty() ? QString() : buildKey + "_make_hap";
    }

    bool init() final
    {
        if (!AbstractProcessStep::init())
            return false;

        BuildConfiguration *const bc = buildConfiguration();
        QTC_ASSERT(bc, return false);

        const FilePath cmake = CMakeProjectManager::CMakeKitAspect::cmakeExecutable(kit());
        if (cmake.isEmpty()) {
            emit addOutput(Tr::tr("No CMake tool is set in the kit."), OutputFormat::ErrorMessage);
            return false;
        }

        const QString target = makeHapTarget();
        if (target.isEmpty()) {
            emit addOutput(Tr::tr("No active build target."), OutputFormat::ErrorMessage);
            return false;
        }

        const FilePath buildDir = bc->buildDirectory();
        processParameters()->setCommandLine(
            {cmake, {"--build", buildDir.path(), "--target", target}});
        processParameters()->setWorkingDirectory(buildDir);

        // Generate the project and stop there: the two steps that follow do the
        // packaging and signing harmonydeployqt would delegate to hvigor.
        Environment env = bc->environment();
        env.unset(Constants::HVIGOR_ENV_VAR);
        // Signing inputs would make harmonydeployqt insist on a complete set for hvigor.
        for (const char *var : {Constants::SIGNING_CERT_PATH_ENV_VAR,
                                Constants::SIGNING_PROFILE_ENV_VAR,
                                Constants::SIGNING_STORE_FILE_ENV_VAR,
                                Constants::SIGNING_KEY_ALIAS_ENV_VAR,
                                Constants::SIGNING_KEY_PASSWORD_ENV_VAR,
                                Constants::SIGNING_STORE_PASSWORD_ENV_VAR,
                                Constants::SIGNING_PLAIN_KEY_PASSWORD_ENV_VAR,
                                Constants::SIGNING_PLAIN_STORE_PASSWORD_ENV_VAR,
                                Constants::SIGNING_ALG_ENV_VAR}) {
            env.unset(QLatin1String(var));
        }
        processParameters()->setEnvironment(env);
        return true;
    }

    void setupOutputFormatter(OutputFormatter *formatter) final
    {
        formatter->addLineParsers(kit()->createOutputParsers());
        AbstractProcessStep::setupOutputFormatter(formatter);
    }

};

class MakeHapStepFactory final : public BuildStepFactory
{
public:
    MakeHapStepFactory()
    {
        registerStep<MakeHapStep>(Constants::HARMONYOS_MAKE_HAP_STEP_ID);
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
        setSupportedDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
        setRepeatable(false);
        setDisplayName(Tr::tr("Build HarmonyOS package (.hap)"));
    }
};


class PackageHapStep final : public AbstractProcessStep
{
public:
    PackageHapStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        setDisplayName(Tr::tr("Package HarmonyOS application with hvigor"));
        setSummaryUpdater(
            [] { return QString("<b>" + Tr::tr("Package application with hvigor") + "</b>"); });

    }

private:
    bool init() final
    {
        if (!AbstractProcessStep::init())
            return false;

        BuildConfiguration *const bc = buildConfiguration();
        QTC_ASSERT(bc, return false);

        const FilePath hvigor = Sdk::hvigorCommand(settings().sdkLocation());
        if (hvigor.isEmpty()) {
            emit addOutput(Tr::tr("hvigor was not found in the HarmonyOS SDK."),
                           OutputFormat::ErrorMessage);
            return false;
        }

        m_buildKey = bc->activeBuildKey();
        m_project = projectDir(bc);
        m_package = unsignedPackagePath(bc, m_buildKey);
        m_serial.clear();
        if (const auto device = std::dynamic_pointer_cast<const HarmonyOsDevice>(
                RunDeviceKitAspect::device(kit()))) {
            m_serial = device->serialNumber();
        }

        processParameters()->setCommandLine({hvigor, {"assembleHap", "--no-daemon"}});
        processParameters()->setWorkingDirectory(m_project);
        return true;
    }

    // The plugin that starts the server is built here rather than shipped: it has to match
    // the Qt it is loaded into, and everything needed for that comes from the kit.
    bool buildDebugPlugin(const FilePath &generic)
    {
        BuildConfiguration *const bc = buildConfiguration();
        QtSupport::QtVersion *const qt = QtSupport::QtKitAspect::qtVersion(bc->kit());
        const FilePath sdk = settings().sdkLocation();
        const FilePath compiler = Sdk::clangCompiler(sdk, true);
        const FilePath sysroot = Sdk::sysrootPath(sdk);
        const FilePath source = Core::ICore::resourcePath("harmonyos/qtcdebugplugin.cpp");
        if (!qt || compiler.isEmpty() || sysroot.isEmpty() || !source.exists()) {
            emit addOutput(Tr::tr("Cannot build the debug plugin; the package will not be "
                                  "debuggable."), OutputFormat::Stdout);
            return true;
        }

        const FilePath work = bc->buildDirectory().pathAppended("harmonyos-debug-plugin");
        if (const Result<> created = work.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        const FilePath plugin = work.pathAppended("libqtcdebug.so");
        if (plugin.exists() && plugin.lastModified() > source.lastModified())
            return copyDebugPlugin(plugin, generic);

        const QStringList includes = {"-I" + source.parentDir().path(),
                                      "-I" + qt->headerPath().path(),
                                      "-I" + qt->headerPath().pathAppended("QtCore").path(),
                                      "-I" + qt->headerPath().pathAppended("QtGui").path()};

        // moc resolves the plugin interface id from the Qt headers, so it needs them too.
        const FilePath mocOutput = work.pathAppended("qtcdebugplugin.moc");
        Process moc;
        moc.setCommand({qt->hostLibexecPath().pathAppended("moc"),
                        QStringList(includes) << source.path() << "-o" << mocOutput.path()});
        moc.runBlocking();
        if (!mocOutput.exists()) {
            emit addOutput(Tr::tr("Running moc for the debug plugin failed: %1")
                               .arg(moc.allOutput()), OutputFormat::ErrorMessage);
            return false;
        }

        Process compile;
        compile.setCommand({compiler, QStringList{"--target=aarch64-linux-ohos",
                                                  "--sysroot=" + sysroot.path(),
                                                  "-fPIC", "-shared", "-std=c++17",
                                                  QString("-DQTC_SERVER_PATH=\"%1\"")
                                                      .arg(Constants::HARMONYOS_DEBUG_SERVER_PATH)}
                                          << includes << "-I" + work.path()
                                          << "-L" + qt->libraryPath().path()
                                          << "-lQt6Core" << "-lQt6Gui"
                                          << source.path() << "-o" << plugin.path()});
        compile.runBlocking();
        if (!plugin.exists()) {
            emit addOutput(Tr::tr("Building the debug plugin failed: %1")
                               .arg(compile.allOutput()), OutputFormat::ErrorMessage);
            return false;
        }
        return copyDebugPlugin(plugin, generic);
    }

    bool copyDebugPlugin(const FilePath &plugin, const FilePath &generic)
    {
        if (const Result<> created = generic.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        const FilePath target = generic.pathAppended(plugin.fileName());
        target.removeFile();
        if (const Result<> copied = plugin.copyFile(target); !copied) {
            emit addOutput(copied.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    // The kit links a debug build against this, so it has to be beside the application's
    // own library for the loader to find it. A build whose kit did not carry the flag has
    // no dependency on it, and the copy then does no harm.
    bool shipWaitLibrary(const FilePath &libraries)
    {
        const FilePath library = Sdk::waitLibrary(settings().sdkLocation());
        if (library.isEmpty()) {
            emit addOutput(Tr::tr("Cannot build the library that holds an application at "
                                  "startup; debugging will only be able to attach to an "
                                  "application that already runs."), OutputFormat::Stdout);
            return true;
        }
        if (const Result<> created = libraries.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        const FilePath target = libraries.pathAppended(library.fileName());
        target.removeFile();
        if (const Result<> copied = library.copyFile(target); !copied) {
            emit addOutput(copied.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    // Takes the place of the package's Qt, which it drops, so that one package runs an
    // application built against any Qt. Without it the package keeps its Qt, and runs only
    // what was built against that one.
    bool shipShimLibrary(const FilePath &libraries)
    {
        const FilePath library = Sdk::shimLibrary(settings().sdkLocation());
        if (library.isEmpty()) {
            emit addOutput(Tr::tr("Cannot build the library that stands in for the Qt of the "
                                  "runner package; the package keeps its Qt."),
                           OutputFormat::Stdout);
            return true;
        }
        if (const Result<> dropped = dropPackagedQt(libraries); !dropped) {
            emit addOutput(dropped.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> copied = library.copyFile(libraries.pathAppended(library.fileName()));
            !copied) {
            emit addOutput(copied.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    // Takes the application's place in the package. The application library is dropped from
    // it in return: nothing loads it any more, and leaving it out is what keeps the package
    // identical across edits, so it is installed once instead of once per run.
    bool shipRunnerLibrary(const FilePath &libraries)
    {
        const FilePath library = Sdk::runnerLibrary(settings().sdkLocation());
        if (library.isEmpty()) {
            emit addOutput(Tr::tr("Cannot build the runner library; the application will be "
                                  "installed as usual."), OutputFormat::Stdout);
            return true;
        }
        if (const Result<> created = libraries.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        const FilePath target = libraries.pathAppended(library.fileName());
        target.removeFile();
        if (const Result<> copied = library.copyFile(target); !copied) {
            emit addOutput(copied.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (!shipShimLibrary(libraries))
            return false;

        const FilePath constants = m_project.pathAppended(
            "entry/src/main/ets/common/QtAppConstants.ets");
        const Result<QString> previous = setApplicationLibrary(constants, library.fileName());
        if (!previous) {
            emit addOutput(previous.error(), OutputFormat::ErrorMessage);
            return false;
        }
        // Which library to leave out does not follow from what the constant said before:
        // the generated project is copied over on every run, so a second run would find the
        // runner named there already. harmonydeployqt's own settings say it instead.
        const FilePath application
            = applicationLibrary(buildConfiguration()->buildDirectory(), m_buildKey);
        const QString name = !application.isEmpty() ? application.fileName() : *previous;
        if (name != library.fileName() && !name.isEmpty())
            libraries.pathAppended(name).removeFile();

        const Result<> prepared = prepareHostRunnerManifest(
            m_project.pathAppended("entry/src/main/module.json5"));
        if (!prepared) {
            emit addOutput(prepared.error(), OutputFormat::ErrorMessage);
            return false;
        }
        emit addOutput(Tr::tr("Packaging a runner: the application is handed over at every "
                              "run instead of being installed."), OutputFormat::Stdout);
        return true;
    }

    // What the project needs in the package that harmonydeployqt knows nothing about: whole
    // directories that belong in the package as resource files. An application built for a
    // desktop finds them next to itself; in a HAP there is no "next to itself", so they go
    // where a HAP keeps resources and the application is told the path.
    bool shipResourceDirectories(const FilePaths &directories)
    {
        if (directories.isEmpty())
            return true;
        const FilePath resources = m_project.pathAppended(
            "entry/src/main/resources/resfile");
        if (const Result<> created = resources.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        for (const FilePath &directory : directories) {
            if (!directory.isDir()) {
                emit addOutput(Tr::tr("\"%1\" is not a directory; it was not packaged.")
                                   .arg(directory.toUserOutput()), OutputFormat::Stdout);
                continue;
            }
            const FilePath target = resources.pathAppended(directory.fileName());
            if (target.exists() && !target.removeRecursively()) {
                emit addOutput(Tr::tr("Cannot replace \"%1\".").arg(target.toUserOutput()),
                               OutputFormat::ErrorMessage);
                return false;
            }
            if (const Result<> copied = directory.copyRecursively(target); !copied) {
                emit addOutput(copied.error(), OutputFormat::ErrorMessage);
                return false;
            }
        }
        return true;
    }

    bool completeStagedLibraries()
    {
        const QSet<QString> provided = deviceLibraries(Sdk::sysrootPath(settings().sdkLocation()));
        if (provided.isEmpty()) {
            emit addOutput(Tr::tr("No sysroot in the HarmonyOS SDK; the libraries the "
                                  "package needs were not checked."), OutputFormat::Stdout);
            return true;
        }
        const FilePaths directories = packagedLibraryDirectories(
            deploymentSettings(buildConfiguration()->buildDirectory(), m_buildKey));
        return completePackagedLibraries(this, m_project.pathAppended("entry/libs/arm64-v8a"),
                                         directories, provided);
    }

    // Qt's project templates are copied from its source tree, which in an in-source build
    // holds CMake's own files as well. hvigor takes exception to them: with them present it
    // deletes the generated project mid-run and then reports the files it deleted as missing.
    void dropCMakeLeftovers()
    {
        const QStringList leftovers = {"CMakeFiles", "cmake_install.cmake", "CTestTestfile.cmake"};
        for (const QString &name : leftovers) {
            const FilePath path = m_project.pathAppended(name);
            if (!path.exists())
                continue;
            const Result<> removed = path.isDir() ? path.removeRecursively() : path.removeFile();
            if (!removed)
                emit addOutput(removed.error(), OutputFormat::Stdout);
        }
    }

    // Nothing can be launched under a debugger on the device, so an application debugged
    // through its own library starts the server itself, and both it and the plugin that
    // starts it travel in the package.
    bool shipDebugPlugin()
    {
        if (!buildDebugPlugin(debugPluginPath(m_project).parentDir()))
            return false;

        const FilePath moduleJson = m_project.pathAppended("entry/src/main/module.json5");
        // The server listens on a socket for the debugger on the other side of the forward.
        if (const Result<> added = addPermission(moduleJson, "ohos.permission.INTERNET"); !added) {
            emit addOutput(added.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    // The compiler that a Qt Creator running on the device builds with is laid out at the
    // root of the native package, whose "bin" is the directory the other files are staged
    // into as well, so that the driver finds its own installation next to itself.
    QtTaskTree::SetupResult setupStaging(Async<Result<StagedNativePackage>> &task)
    {
        m_nativePackage.clear();
        m_packSource.clear();
        m_packState.clear();
        const HarmonyOsExtras extras
            = harmonyOsExtras(buildConfiguration()->buildDirectory(), m_buildKey);
        m_debugPieces = debugPieces(
            buildConfiguration()->buildType(),
            usesPlatformDebugStart(kit()),
            isRunWithoutInstalling(),
            !extras.nativePackageFiles.isEmpty());
        FilePaths contents = extras.nativePackageFiles;
        if (m_debugPieces.server) {
            const FilePath server = Sdk::lldbServerForDevice(settings().sdkLocation());
            if (server.isEmpty()) {
                emit addOutput(Tr::tr("No debug server in the HarmonyOS SDK; the package "
                                      "will not be debuggable."), OutputFormat::Stdout);
            } else {
                contents.append(server);
            }
        }
        FilePath deviceSdk;
        if (extras.deviceToolchain) {
            deviceSdk = settings().deviceSdkLocation();
            if (deviceSdk.isEmpty()) {
                emit addOutput(Tr::tr("No device-hosted SDK is set in Preferences > SDKs > "
                                      "HarmonyOS; this Qt Creator will run on the device but "
                                      "not build there."), OutputFormat::Stdout);
            }
        }
        task.setConcurrentCallData(
            [deviceSdk, contents, staging = stagingDir(), packed = nativePackagePath()](
                QPromise<Result<StagedNativePackage>> &promise) {
                const Result<StagedNativePackage> staged = stageNativePackage(
                    [&promise] { return promise.isCanceled(); }, deviceSdk, contents, staging,
                    packed);
                if (!promise.isCanceled())
                    promise.addResult(staged);
            });
        // A cancel waits for the copying, which stops at the next file, so that a deploy
        // started right after it does not work on the same tree.
        task.setFutureSynchronizer(nullptr);
        return QtTaskTree::SetupResult::Continue;
    }

    bool finishStaging(const Async<Result<StagedNativePackage>> &task)
    {
        if (!task.isResultAvailable())
            return false;
        const Result<StagedNativePackage> staged = task.result();
        if (!staged) {
            emit addOutput(staged.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (staged->state.isEmpty())
            return true;
        m_packSource = staged->source;
        m_packState = staged->state;
        m_nativePackage = nativePackagePath();
        return true;
    }

    // With the device toolchain in it, this deflates hundreds of megabytes.
    QtTaskTree::SetupResult setupPacking(Process &pack)
    {
        if (m_packageIsCurrent || m_packSource.isEmpty())
            return QtTaskTree::SetupResult::StopWithSuccess;
        const FilePath hnpcli = Sdk::hnpcliCommand(settings().sdkLocation());
        if (hnpcli.isEmpty()) {
            emit addOutput(
                Tr::tr(
                    "Cannot find \"hnpcli\" in the HarmonyOS SDK to pack the "
                    "native package."),
                OutputFormat::ErrorMessage);
            return QtTaskTree::SetupResult::StopWithError;
        }
        const FilePath packed = nativePackagePath();
        const FilePath target = packed.parentDir();
        packed.removeFile();
        if (const Result<> created = target.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return QtTaskTree::SetupResult::StopWithError;
        }
        pack.setCommand({hnpcli, {"pack", "-i", m_packSource.nativePath(),
                                  "-o", target.nativePath(),
                                  "-n", Constants::HARMONYOS_NATIVE_PACKAGE,
                                  "-v", Constants::HARMONYOS_NATIVE_PACKAGE_VERSION}});
        emit addOutput(Tr::tr("Packing the native package."), OutputFormat::NormalMessage);
        return QtTaskTree::SetupResult::Continue;
    }

    // Only a package that was packed completely is taken again by a later deploy.
    bool finishPacking(const Process &pack)
    {
        const FilePath packed = nativePackagePath();
        if (pack.result() != ProcessResult::FinishedWithSuccess || !packed.exists()) {
            packed.removeFile();
            emit addOutput(Tr::tr("Packing the native package failed: %1")
                               .arg(pack.verboseExitMessage()), OutputFormat::ErrorMessage);
            return false;
        }
        const FilePath note = stagingStamp(stagingDir());
        if (const Result<qint64> written = note.writeFileContents(m_packState); !written) {
            emit addOutput(written.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    // Puts the packed native package into the package hvigor built, which leaves it out.
    // Signing refuses a native package the manifest does not describe.
    QtTaskTree::SetupResult setupAddingNativePackage(Process &add)
    {
        if (m_packageIsCurrent || m_nativePackage.isEmpty())
            return QtTaskTree::SetupResult::StopWithSuccess;

        BuildConfiguration * const bc = buildConfiguration();
        QTC_ASSERT(bc, return QtTaskTree::SetupResult::StopWithError);
        const FilePath jar = bc->environment().searchInPath("jar");
        if (jar.isEmpty()) {
            emit addOutput(
                Tr::tr(
                    "Cannot find \"jar\" to add the native package to the "
                    "application package. The package will not contain the "
                    "files required for the application to execute."),
                OutputFormat::ErrorMessage);
            return QtTaskTree::SetupResult::StopWithError;
        }
        add.setCommand({jar, {"u0f", m_package.nativePath(), hnpDirectory().section('/', 0, 0)}});
        add.setWorkingDirectory(stagingDir().pathAppended("package"));
        return QtTaskTree::SetupResult::Continue;
    }

    bool finishAddingNativePackage(const Process &add)
    {
        if (add.result() != ProcessResult::FinishedWithSuccess) {
            emit addOutput(
                Tr::tr("Adding the native package to the application package failed: %1")
                    .arg(add.allOutput()),
                OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    FilePath stagingDir() const { return nativePackageStagingDir(m_project); }

    static QString hnpDirectory() { return "hnp/arm64-v8a"; }

    FilePath nativePackagePath() const
    {
        return stagingDir().pathAppended("package").pathAppended(hnpDirectory())
            .pathAppended(QString(Constants::HARMONYOS_NATIVE_PACKAGE) + ".hnp");
    }

    // hvigor reuses the libraries of a previous run, which then lacks whatever was staged
    // since, so its output goes before packaging.
    void dropStaleModuleOutput()
    {
        const FilePath output = m_project.pathAppended("entry/build");
        if (!output.exists())
            return;
        if (const Result<> removed = output.removeRecursively(); !removed)
            emit addOutput(removed.error(), OutputFormat::Stdout);
    }

    bool keepPackage()
    {
        if (const Result<> taken = takeBuiltPackage(m_project, m_package); !taken) {
            emit addOutput(taken.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    QtTaskTree::GroupItem runRecipe() final
    {
        using namespace QtTaskTree;

        const auto onSetup = [this](Process &process) {
            m_packageIsCurrent = false;
            dropCMakeLeftovers();
            if (m_debugPieces.plugin) {
                if (!shipDebugPlugin())
                    return SetupResult::StopWithError;
            } else if (const Result<> dropped = dropDebugPlugin(m_project); !dropped) {
                emit addOutput(dropped.error(), OutputFormat::ErrorMessage);
                return SetupResult::StopWithError;
            }
            if (buildConfiguration()->buildType() == BuildConfiguration::Debug
                && !shipWaitLibrary(m_project.pathAppended("entry/libs/arm64-v8a"))) {
                return SetupResult::StopWithError;
            }
            if (isRunWithoutInstalling()
                && !shipRunnerLibrary(m_project.pathAppended("entry/libs/arm64-v8a"))) {
                return SetupResult::StopWithError;
            }
            const HarmonyOsExtras extras
                = harmonyOsExtras(buildConfiguration()->buildDirectory(), m_buildKey);
            if (!shipResourceDirectories(extras.resourceDirectories))
                return SetupResult::StopWithError;
            if (!m_nativePackage.isEmpty()) {
                const Result<> declared = declareHnpPackage(
                    m_project.pathAppended("entry/src/main/module.json5"),
                    m_nativePackage.fileName());
                if (!declared) {
                    emit addOutput(declared.error(), OutputFormat::ErrorMessage);
                    return SetupResult::StopWithError;
                }
            }
            if (!extras.launchArguments.isEmpty()) {
                const Result<QStringList> before = setLaunchArguments(
                    m_project.pathAppended(
                        "entry/src/main/ets/qabilitystage/QAbilityStage.ets"),
                    extras.launchArguments);
                if (!before) {
                    emit addOutput(before.error(), OutputFormat::ErrorMessage);
                    return SetupResult::StopWithError;
                }
                if (*before != extras.launchArguments) {
                    emit addOutput(Tr::tr("The application is started with %1.")
                                       .arg(extras.launchArguments.join(' ')),
                                   OutputFormat::Stdout);
                }
                const Result<> forwarded = forwardWantArguments(
                    m_project.pathAppended("entry/src/main/ets/qability/QAbility.ets"));
                if (!forwarded) {
                    emit addOutput(forwarded.error(), OutputFormat::ErrorMessage);
                    return SetupResult::StopWithError;
                }
            }
            // A want cannot name an ability in another bundle, so a package that is to be
            // reached from outside says which implicit ones it answers.
            for (const QString &scheme : extras.launchSchemes) {
                const Result<> declared = declareLaunchScheme(
                    m_project.pathAppended("entry/src/main/module.json5"), scheme);
                if (!declared) {
                    emit addOutput(declared.error(), OutputFormat::ErrorMessage);
                    return SetupResult::StopWithError;
                }
            }
            if (!completeStagedLibraries())
                return SetupResult::StopWithError;

            dropStaleModuleOutput();
            const ProvisioningProfile profile
                = readProvisioningProfile(settings().signingProfile());

            // The device is only asked when there is something to compare, since that
            // costs a round trip.
            const QString udid = profile.deviceIds.isEmpty() ? QString()
                                                             : deviceUdid(m_serial);
            for (const Task &task : provisioningProblems(profile, udid))
                emit addTask(task);

            // A package can only be installed under the bundle name its profile is for.
            if (!profile.bundleName.isEmpty()) {
                const FilePath appJson = m_project.pathAppended("AppScope/app.json5");
                const Result<QString> replaced = setBundleName(appJson, profile.bundleName);
                if (!replaced) {
                    emit addOutput(replaced.error(), OutputFormat::ErrorMessage);
                    return SetupResult::StopWithError;
                }
                if (*replaced != profile.bundleName) {
                    emit addOutput(Tr::tr("Packaging as \"%1\", which is the bundle name the "
                                          "provisioning profile is for.").arg(profile.bundleName),
                                   OutputFormat::Stdout);
                }
            }

            const QString sdkVersion = Sdk::sdkVersion(settings().sdkLocation());
            if (!sdkVersion.isEmpty()) {
                const Result<QString> previous
                    = setSdkVersion(m_project.pathAppended("build-profile.json5"), sdkVersion);
                if (!previous) {
                    emit addOutput(previous.error(), OutputFormat::ErrorMessage);
                    return SetupResult::StopWithError;
                }
                if (*previous != sdkVersion) {
                    emit addOutput(Tr::tr("Packaging against SDK %1, which is the one that is "
                                          "installed.").arg(sdkVersion), OutputFormat::Stdout);
                }
            }

            const FilePath moduleJson = m_project.pathAppended("entry/src/main/module.json5");
            const auto drop = [moduleJson](const QStringList &names) {
                return dropPermissions(moduleJson, names);
            };
            if (!dropUnallowedPermissions(this, aclPermissions(settings().sdkLocation()), profile,
                                          drop)) {
                return SetupResult::StopWithError;
            }

            // Everything above patches the generated project, so what goes into the package
            // is only settled now.
            const FilePath signedPackage = signedPackagePath(buildConfiguration(), m_buildKey);
            if (packageIsCurrent(signedPackage, packagedContentFingerprint(m_project),
                                 signingFingerprint())) {
                emit addOutput(Tr::tr("The package is already built from this content, so it "
                                      "was not packaged again."), OutputFormat::NormalMessage);
                m_packageIsCurrent = true;
                return SetupResult::StopWithSuccess;
            }

            if (!setupProcess(process))
                return SetupResult::StopWithError;
            return SetupResult::Continue;
        };
        const auto onDone = [this](const Process &process) {
            if (!handleProcessDone(process))
                return false;
            return keepPackage();
        };
        return Group {
            AsyncTask<Result<StagedNativePackage>>(
                [this](Async<Result<StagedNativePackage>> &task) { return setupStaging(task); },
                [this](const Async<Result<StagedNativePackage>> &task) {
                    return finishStaging(task);
                }),
            ProcessTask(onSetup, onDone),
            ProcessTask([this](Process &pack) { return setupPacking(pack); },
                        [this](const Process &pack) { return finishPacking(pack); }),
            ProcessTask([this](Process &add) { return setupAddingNativePackage(add); },
                        [this](const Process &add) { return finishAddingNativePackage(add); })
        };
    }

    void setupOutputFormatter(OutputFormatter *formatter) final
    {
        formatter->addLineParsers(kit()->createOutputParsers());
        AbstractProcessStep::setupOutputFormatter(formatter);
    }

    QString m_buildKey;
    QString m_serial;
    FilePath m_project;
    FilePath m_package;
    FilePath m_nativePackage;
    FilePath m_packSource;
    QByteArray m_packState;
    DebugPieces m_debugPieces;
    bool m_packageIsCurrent = false;
};

class PackageHapStepFactory final : public BuildStepFactory
{
public:
    PackageHapStepFactory()
    {
        registerStep<PackageHapStep>(Constants::HARMONYOS_PACKAGE_HAP_STEP_ID);
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
        setSupportedDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
        setRepeatable(false);
        setDisplayName(Tr::tr("Package HarmonyOS application with hvigor"));
    }
};

static QStringList hapSignArguments(const SigningConfig &config, const QString &keyPassword,
                                    const QString &storePassword, const FilePath &input,
                                    const FilePath &output)
{
    return {"sign-app",
            "-mode", "localSign",
            "-signAlg", config.value(Constants::SIGNING_ALG_ENV_VAR, "SHA256withECDSA"),
            "-signCode", "1",
            "-keyAlias", config.value(Constants::SIGNING_KEY_ALIAS_ENV_VAR),
            "-keyPwd", keyPassword,
            "-keystorePwd", storePassword,
            "-keystoreFile", config.value(Constants::SIGNING_STORE_FILE_ENV_VAR),
            "-appCertFile", config.value(Constants::SIGNING_CERT_PATH_ENV_VAR),
            "-profileFile", config.value(Constants::SIGNING_PROFILE_ENV_VAR),
            "-inFile", input.nativePath(),
            "-outFile", output.nativePath()};
}

// Unlike hvigor, hap-sign-tool takes the signing material as it is issued.
class SignHapStep final : public PackagingStep
{
public:
    SignHapStep(BuildStepList *bsl, Id id)
        : PackagingStep(bsl, id)
    {
        setDisplayName(Tr::tr("Sign HarmonyOS package"));
        setSummaryUpdater(
            [] { return QString("<b>" + Tr::tr("Sign package with hap-sign-tool") + "</b>"); });
    }

private:
    bool initPackaging(BuildConfiguration *bc) final
    {
        const SigningConfig config = signingConfigFromSettings(bc->environment());
        if (config.isEmpty()) {
            emit addOutput(Tr::tr("No HarmonyOS signing material is configured. The package "
                                  "cannot be installed on a device. Set it up in "
                                  "Preferences > SDKs > HarmonyOS."),
                           OutputFormat::ErrorMessage);
            return false;
        }

        if (!findSigner())
            return false;

        const QString buildKey = bc->activeBuildKey();
        m_project = projectDir(bc);
        m_unsignedPackage = unsignedPackagePath(bc, buildKey);
        m_signedPackage = signedPackagePath(bc, buildKey);
        m_config = config;

        // The passwords are filled in once they are read from the keychain.
        processParameters()->setCommandLine({m_signer, signArguments({}, {})});
        processParameters()->setWorkingDirectory(packageDir(bc));

        // The step prints the command line it starts, and these two are secrets.
        setupProcessParameters(&m_concealedParams);
        m_concealedParams.setWorkingDirectory(packageDir(bc));
        m_concealedParams.setCommandLine({m_signer, signArguments("******", "******")});
        setDisplayedParameters(&m_concealedParams);
        return true;
    }

    bool findSigner()
    {
        if (HostOsInfo::isHarmonyHost()) {
            const QString signer = "hap-sign-tool";
            m_signer = deviceTool(signer);
            m_signerArguments.clear();
            return hasDeviceTool(this, signer);
        }
        const FilePath jar = Sdk::hapSignToolJar(settings().sdkLocation());
        if (jar.isEmpty()) {
            emit addOutput(Tr::tr("hap-sign-tool.jar was not found in the HarmonyOS SDK."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        m_signer = buildConfiguration()->environment().searchInPath("java");
        if (m_signer.isEmpty()) {
            emit addOutput(Tr::tr("No Java runtime was found; hap-sign-tool needs one."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        m_signerArguments = {"-jar", jar.nativePath()};
        return true;
    }

    QStringList signArguments(const QString &keyPassword, const QString &storePassword) const
    {
        return m_signerArguments
               + hapSignArguments(m_config, keyPassword, storePassword, m_unsignedPackage,
                                  m_signedPackage);
    }

    QtTaskTree::GroupItem packagingRecipe() final
    {
        using namespace QtTaskTree;

        const auto onSigningSetup = [this] {
            m_content = packagedContentFingerprint(m_project);
            m_signing = signingFingerprint();
            // The step before this one leaves the package alone when it is already the
            // right one, and then there is nothing to sign either.
            if (packageIsCurrent(m_signedPackage, m_content, m_signing))
                return SetupResult::StopWithSuccess;

            if (!hasBuilt(this, m_unsignedPackage))
                return SetupResult::StopWithError;
            return SetupResult::Continue;
        };
        const Storage<SigningPasswords> passwords;
        const auto onPasswordsDone = [this, passwords] {
            const QString keyPassword = signingPassword(
                passwords->key, m_config, Constants::SIGNING_PLAIN_KEY_PASSWORD_ENV_VAR);
            const QString storePassword = signingPassword(
                passwords->store, m_config, Constants::SIGNING_PLAIN_STORE_PASSWORD_ENV_VAR);
            if (keyPassword.isEmpty() || storePassword.isEmpty()) {
                emit addOutput(Tr::tr("The HarmonyOS signing passwords are not available. Enter "
                                      "them in Preferences > SDKs > HarmonyOS, or pass them in "
                                      "the environment as %1 and %2.")
                                   .arg(QLatin1String(
                                            Constants::SIGNING_PLAIN_KEY_PASSWORD_ENV_VAR),
                                        QLatin1String(
                                            Constants::SIGNING_PLAIN_STORE_PASSWORD_ENV_VAR)),
                               OutputFormat::ErrorMessage);
                for (const QString &error : std::as_const(passwords->errors)) {
                    emit addOutput(Tr::tr("Reading the keychain failed: %1").arg(error),
                                   OutputFormat::ErrorMessage);
                }
                return false;
            }
            processParameters()->setCommandLine(
                {m_signer, signArguments(keyPassword, storePassword)});
            return true;
        };
        const auto onSetup = [this](Process &process) {
            m_signedPackage.removeFile();
            packageNote(m_signedPackage).removeFile();
            return setupProcess(process) ? SetupResult::Continue : SetupResult::StopWithError;
        };
        const auto onDone = [this](const Process &process) {
            // hap-sign-tool reports its failures on stdout and exits successfully.
            if (!m_signedPackage.exists()) {
                emit addOutput(Tr::tr("Signing the package failed."), OutputFormat::ErrorMessage);
                return false;
            }
            if (!handleProcessDone(process))
                return false;
            if (!m_content.isEmpty()) {
                const QByteArray note = packageNoteFor(m_content, m_signing).toUtf8();
                if (const Result<qint64> written
                        = packageNote(m_signedPackage).writeFileContents(note); !written) {
                    emit addOutput(written.error(), OutputFormat::Stdout);
                }
            }
            return true;
        };
        return Group {
            passwords,
            onGroupSetup(onSigningSetup),
            signingPasswordsTask(settings().signingKeyPassword, settings().signingStorePassword,
                                 passwords),
            QSyncTask(onPasswordsDone),
            ProcessTask(onSetup, onDone)
        };
    }

    void setupOutputFormatter(OutputFormatter *formatter) final
    {
        formatter->addLineParsers(kit()->createOutputParsers());
        AbstractProcessStep::setupOutputFormatter(formatter);
    }

    FilePath m_project;
    FilePath m_unsignedPackage;
    FilePath m_signedPackage;
    FilePath m_signer;
    QStringList m_signerArguments;
    SigningConfig m_config;
    QString m_content;
    QString m_signing;
    ProcessParameters m_concealedParams;
};

class SignHapStepFactory final : public BuildStepFactory
{
public:
    SignHapStepFactory()
    {
        registerStep<SignHapStep>(Constants::HARMONYOS_SIGN_HAP_STEP_ID);
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
        if (HostOsInfo::isHarmonyHost()) {
            setSupportedDeviceTypes(
                {Constants::HARMONYOS_DEVICE_TYPE, Constants::HARMONYOS_BUILD_DEVICE_TYPE});
        } else {
            setSupportedDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
        }
        setRepeatable(false);
        setDisplayName(Tr::tr("Sign HarmonyOS package"));
    }
};

// What the deploy has to know to leave the device alone: the package it installed
// there last time, and whether that is still what the device has. The device
// identifies a package by its bundle name only - the hash fields of "bm dump" are
// empty here - so the note is kept beside the package, and the device's own update
// time is what catches a package that arrived from somewhere else.

static QString forceInstallLabel()
{
    return Tr::tr("Install even when the device already has this package");
}

static FilePath installNote(const FilePath &hap)
{
    return hap.stringAppended(".installed");
}

// The note is three fields; all of them have to still hold for the package on the
// device to be the one this step put there.
static bool noteHolds(const QByteArray &note, const QString &serial, const QString &fingerprint,
                      const QString &updated)
{
    if (fingerprint.isEmpty() || updated.isEmpty())
        return false;

    QHash<QString, QString> was;
    for (const QString &line : QString::fromUtf8(note).split('\n', Qt::SkipEmptyParts)) {
        const qsizetype at = line.indexOf('=');
        if (at > 0)
            was.insert(line.left(at), line.mid(at + 1));
    }
    return was.value("serial") == serial && was.value("package") == fingerprint
           && was.value("updated") == updated;
}

// Empty when the device does not have the bundle at all, which is an answer too.
static QString installedUpdateTime(const QString &serial, const QString &bundle)
{
    const FilePath hdc = Sdk::hdcCommand(settings().sdkLocation());
    if (hdc.isEmpty() || bundle.isEmpty())
        return {};

    CommandLine cmd{hdc};
    if (!serial.isEmpty())
        cmd.addArgs({"-t", serial});
    cmd.addArgs({"shell", "bm", "dump", "-n", bundle});

    Process process;
    process.setCommand(cmd);
    Sdk::setupHdcProcess(process);
    process.runBlocking(std::chrono::seconds(5));

    static const QRegularExpression re("\"updateTime\"\\s*:\\s*(\\d+)");
    const QRegularExpressionMatch match = re.match(process.cleanedStdOut());
    return match.hasMatch() ? match.captured(1) : QString();
}

// Installs the built .hap onto the connected device with hdc.
class InstallHapStep final : public AbstractProcessStep
{
public:
    InstallHapStep(BuildStepList *bsl, Id id)
        : AbstractProcessStep(bsl, id)
    {
        setDisplayName(Tr::tr("Install HarmonyOS package with hdc"));
        setSummaryUpdater(
            [] { return QString("<b>" + Tr::tr("Install .hap on device with hdc") + "</b>"); });

        m_force.setSettingsKey("HarmonyOs.InstallHapStep.AlwaysInstall");
        m_force.setLabel(forceInstallLabel(), BoolAspect::LabelPlacement::AtCheckBox);
        m_force.setValue(false);
    }

private:
    bool init() final
    {
        if (!AbstractProcessStep::init())
            return false;

        BuildConfiguration *const bc = buildConfiguration();
        QTC_ASSERT(bc, return false);

        const FilePath hdc = Sdk::hdcCommand(settings().sdkLocation());
        if (hdc.isEmpty()) {
            emit addOutput(Tr::tr("hdc was not found in the HarmonyOS SDK."),
                           OutputFormat::ErrorMessage);
            return false;
        }

        const QString buildKey = bc->activeBuildKey();
        if (buildKey.isEmpty()) {
            emit addOutput(Tr::tr("No active build target."), OutputFormat::ErrorMessage);
            return false;
        }

        m_hap = signedPackagePath(bc, buildKey);
        m_project = projectDir(bc);
        m_bundle = bundleName(bc->buildDirectory(), bc->activeBuildKey());
        m_serial.clear();
        if (const auto device = std::dynamic_pointer_cast<const HarmonyOsDevice>(
                RunDeviceKitAspect::device(kit()))) {
            m_serial = device->serialNumber();
        }

        // Target the run device explicitly so the right one is used when several
        // are connected.
        CommandLine cmd{hdc};
        if (!m_serial.isEmpty())
            cmd.addArgs({"-t", m_serial});
        cmd.addArgs({"install", m_hap.nativePath()});
        processParameters()->setCommandLine(cmd);
        processParameters()->setEnvironment(Sdk::hdcEnvironment());
        processParameters()->setWorkingDirectory(Sdk::hdcWorkingDirectory());
        return true;
    }

    void setupOutputFormatter(OutputFormatter *formatter) final
    {
        formatter->addLineParsers(kit()->createOutputParsers());
        AbstractProcessStep::setupOutputFormatter(formatter);
    }

    QtTaskTree::GroupItem runRecipe() final
    {
        using namespace QtTaskTree;

        const auto onSetup = [this](Process &process) {
            if (!hasBuilt(this, m_hap))
                return SetupResult::StopWithError;
            m_fingerprint = packagedContentFingerprint(m_project);
            if (!m_force() && deviceHasThisPackage()) {
                emit addOutput(Tr::tr("The device already has this package, so it was not "
                                      "installed again. \"%1\" installs it regardless.")
                                   .arg(forceInstallLabel()),
                               OutputFormat::NormalMessage);
                return SetupResult::StopWithSuccess;
            }
            if (!setupProcess(process))
                return SetupResult::StopWithError;
            captureOutput(this, process, &m_output);
            return SetupResult::Continue;
        };
        const auto onDone = [this](const Process &process) {
            // hdc exits successfully even when it did not install anything, so the
            // outcome has to be read off its output. It reports a package it could
            // not read with "[Fail]" and one the device rejected with "msg:error:".
            if (m_output.contains("[Fail]") || m_output.contains("msg:error:")) {
                emit addOutput(Tr::tr("Installing the package on the device failed."),
                               OutputFormat::ErrorMessage);
                return false;
            }
            if (!handleProcessDone(process))
                return false;
            noteTheInstall();
            return true;
        };
        return ProcessTask(onSetup, onDone);
    }

    // Only what this step installed, on this device, and still untouched there. The
    // device is asked last, being the only part that costs a round trip.
    bool deviceHasThisPackage()
    {
        const Result<QByteArray> noted = installNote(m_hap).fileContents();
        if (!noted || m_fingerprint.isEmpty())
            return false;
        return noteHolds(*noted, m_serial, m_fingerprint,
                         installedUpdateTime(m_serial, m_bundle));
    }

    void noteTheInstall()
    {
        const QString updated = installedUpdateTime(m_serial, m_bundle);
        if (m_fingerprint.isEmpty() || updated.isEmpty()) {
            // Nothing to compare against next time, so let that run install again.
            installNote(m_hap).removeFile();
            return;
        }
        const QString note = "serial=" + m_serial + "\npackage=" + m_fingerprint
                             + "\nupdated=" + updated + "\n";
        if (const Result<qint64> written = installNote(m_hap).writeFileContents(note.toUtf8());
            !written) {
            emit addOutput(written.error(), OutputFormat::Stdout);
        }
    }

    FilePath m_hap;
    FilePath m_project;
    QString m_output;
    QString m_serial;
    QString m_bundle;
    QString m_fingerprint;
    BoolAspect m_force{this};
};

class InstallHapStepFactory final : public BuildStepFactory
{
public:
    InstallHapStepFactory()
    {
        registerStep<InstallHapStep>(Constants::HARMONYOS_INSTALL_HAP_STEP_ID);
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
        setSupportedDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
        setRepeatable(false);
        setDisplayName(Tr::tr("Install HarmonyOS package with hdc"));
    }
};

static Result<> stageQmlModules(const FilePath &qmlResources, const QList<QmlModule> &modules)
{
    for (const QmlModule &module : modules) {
        if (!isInside(module.relativePath)) {
            return ResultError(Tr::tr("The QML module in \"%1\" has no place in the package.")
                                   .arg(module.directory.toUserOutput()));
        }
        const FilePath target = qmlResources.pathAppended(module.relativePath);
        if (const Result<> created = target.ensureWritableDir(); !created)
            return created;
        const FilePaths files = module.directory.dirEntries(
            FileFilter({"qmldir", "*.qml", "*.js", "*.mjs", "*.qmltypes"}, DirFilterFlag::Files));
        for (const FilePath &file : files) {
            if (file.isSymLink()) {
                return ResultError(Tr::tr("\"%1\" is a link, which a package cannot carry.")
                                       .arg(file.toUserOutput()));
            }
            if (const Result<> copied = file.copyFile(target.pathAppended(file.fileName()));
                !copied) {
                return copied;
            }
        }
    }
    return ResultOk;
}

class PackageOnDeviceStep final : public PackagingStep
{
public:
    PackageOnDeviceStep(BuildStepList *bsl, Id id)
        : PackagingStep(bsl, id)
    {
        setDisplayName(Tr::tr("Package HarmonyOS application on this device"));
        setSummaryUpdater([] {
            return QString("<b>" + Tr::tr("Package application on this device") + "</b>");
        });
    }

private:
    void reportPlainExecutable() final
    {
        emit addOutput(Tr::tr("A plain executable runs without a package; nothing to "
                              "package or install."),
                       OutputFormat::NormalMessage);
    }

    bool initPackaging(BuildConfiguration *bc) final
    {
        if (!requireThisDeviceDeployment(this, bc))
            return false;

        if (bc->buildType() != BuildConfiguration::Debug) {
            emit addOutput(Tr::tr("Only debug builds can be packaged on the device, since the "
                                  "application template that comes with the Qt tools is "
                                  "one for a debug build."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        const QtSupport::QtVersion *const qt = QtSupport::QtKitAspect::qtVersion(kit());
        if (!qt) {
            emit addOutput(Tr::tr("No Qt version is set in the kit."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        const Result<PackageTemplate> packageTemplate = readPackageTemplate(qt->prefix());
        if (!packageTemplate) {
            emit addOutput(packageTemplate.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> matches = checkApiLevel(*packageTemplate, Sdk::deviceToolchainPath());
            !matches) {
            emit addOutput(matches.error(), OutputFormat::ErrorMessage);
            return false;
        }
        for (const QString &tool : QStringList{"es2abc", "restool", "ohos_packing_tool"}) {
            if (!hasDeviceTool(this, tool))
                return false;
        }

        m_buildKey = bc->activeBuildKey();
        if (m_buildKey.isEmpty()) {
            emit addOutput(Tr::tr("No active build target."), OutputFormat::ErrorMessage);
            return false;
        }
        m_buildDirectory = bc->buildDirectory();
        m_settings = deploymentSettings(bc->buildDirectory(), m_buildKey);
        m_library = applicationLibrary(bc->buildDirectory(), m_buildKey);
        if (const Result<> ready = checkApplicationLibrary(m_library); !ready) {
            emit addOutput(ready.error(), OutputFormat::ErrorMessage);
            return false;
        }
        m_platformPlugin = platformPlugin(m_settings);
        if (m_platformPlugin.isEmpty()) {
            emit addOutput(Tr::tr("The Qt of the kit has no HarmonyOS platform plugin."),
                           OutputFormat::ErrorMessage);
            return false;
        }

        // A package can only be installed under the bundle name its profile is for, and
        // without a project that harmonydeployqt generated there is no other one.
        const FilePath profile = settings().signingProfile();
        if (!profile.isReadableFile()) {
            emit addOutput(Tr::tr("Packaging on the device takes the bundle name from the "
                                  "provisioning profile, and none is set in the HarmonyOS "
                                  "preferences, or it cannot be read."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        m_profile = readProvisioningProfile(profile);
        m_names.bundleName = m_profile.bundleName;
        m_names.libraryName = m_library.fileName();
        m_names.applicationName = m_buildKey;
        if (const Result<> valid = checkPackageNames(m_names); !valid) {
            emit addOutput(valid.error(), OutputFormat::ErrorMessage);
            return false;
        }
        m_template = *packageTemplate;
        m_unsignedPackage = unsignedPackagePath(bc, m_buildKey);
        m_signedPackage = signedPackagePath(bc, m_buildKey);
        m_work = packageWorkDir(m_signedPackage);
        m_extras = harmonyOsExtras(bc->buildDirectory(), m_buildKey);
        m_debugServer = debugServerSource(Sdk::deviceToolchainPath());
        return true;
    }

    void reportUnpackagedExtras()
    {
        QStringList unpackaged;
        if (!m_extras.resourceDirectories.isEmpty())
            unpackaged.append(Tr::tr("resource directories"));
        if (!m_extras.nativePackageFiles.isEmpty())
            unpackaged.append(Tr::tr("native package files"));
        if (!m_extras.launchSchemes.isEmpty())
            unpackaged.append(Tr::tr("launch schemes"));
        if (unpackaged.isEmpty())
            return;
        emit addTask(DeploymentTask(
            Task::Warning,
            Tr::tr("The project sets %1, which packaging on the device leaves out.")
                .arg(unpackaged.join(", "))));
    }

    // Every file the next steps write is removed, so that none of an earlier run is
    // signed or installed in place of this one.
    bool removeEarlierOutput()
    {
        for (const FilePath &file :
             {m_unsignedPackage, m_signedPackage, packageNote(m_signedPackage),
              packageRunInfo(m_signedPackage), packageDebugInfo(m_signedPackage)}) {
            if (!file.exists())
                continue;
            if (const Result<> removed = file.removeFile(); !removed) {
                emit addOutput(removed.error(), OutputFormat::ErrorMessage);
                return false;
            }
        }
        return removeWorkDir();
    }

    bool removeWorkDir()
    {
        if (!m_work.exists())
            return true;
        if (const Result<> removed = m_work.removeRecursively(); !removed) {
            emit addOutput(removed.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    bool notePackagedDebugPieces()
    {
        const PackagedDebugPieces pieces
            = packagedDebugPieces(PackageLayout(m_work), m_names.bundleName, m_names.libraryName);
        if (const Result<> written
            = writePackagedDebugPieces(packageDebugInfo(m_signedPackage), pieces);
            !written) {
            emit addOutput(written.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    bool keepTrackOfPackageDirs(const FilePath &packages)
    {
        const Result<qint64> recorded = buildDirectoryRecord(packages).writeFileContents(
            m_buildDirectory.path().toUtf8());
        if (!recorded) {
            emit addOutput(recorded.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> removed = removeStalePackageDirs(installedPackagesDir()); !removed) {
            emit addOutput(removed.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    bool prepare()
    {
        const PackageLayout layout(m_work);
        const Result<QStringList> toAdd = permissionsToAdd(m_settings, m_template);
        if (!toAdd) {
            emit addOutput(toAdd.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (!toAdd->isEmpty()) {
            emit addOutput(Tr::tr("Adding the permissions %1, which the system grants every "
                                  "application.")
                               .arg(toAdd->join(", ")),
                           OutputFormat::NormalMessage);
        }
        // The template is checked before anything is removed, and its copy again, since the
        // template may change while it is copied.
        if (const Result<> linkless = checkNoLinks(m_template.directory); !linkless) {
            emit addOutput(linkless.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (!removeEarlierOutput())
            return false;
        const FilePath packages = m_signedPackage.parentDir();
        if (const Result<> created = packages.ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> restricted = packages.setPermissions(
                QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            !restricted) {
            emit addOutput(restricted.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (!keepTrackOfPackageDirs(packages))
            return false;
        if (const Result<> copied = m_template.directory.copyRecursively(m_work); !copied) {
            emit addOutput(copied.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> linkless = checkNoLinks(m_work); !linkless) {
            emit addOutput(linkless.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> substituted = substitutePlaceholders(m_work, m_template, m_names);
            !substituted) {
            emit addOutput(substituted.error(), OutputFormat::ErrorMessage);
            return false;
        }
        reportUnpackagedExtras();
        for (const Task &task : provisioningProblems(m_profile, {}))
            emit addTask(task);
        if (const Result<> added = addRequestedPermissions(m_work.pathAppended("module.json"),
                                                           *toAdd);
            !added) {
            emit addOutput(added.error(), OutputFormat::ErrorMessage);
            return false;
        }
        const auto drop = [moduleJson = m_work.pathAppended("module.json")](
                              const QStringList &names) {
            return dropRequestedPermissions(moduleJson, names);
        };
        if (!dropUnallowedPermissions(this, m_template.restrictedPermissions, m_profile, drop))
            return false;
        if (!declareDebugServer(layout))
            return false;
        if (m_template.installedRun) {
            const Result<uint> callerUid = directoryOwnerId(m_work);
            if (!callerUid) {
                emit addOutput(callerUid.error(), OutputFormat::ErrorMessage);
                return false;
            }
            const QByteArray key = randomHex(installedRunKeyBytes);
            const Result<> enabled = enableInstalledRun(layout, *m_template.installedRun,
                                                        packageRunScheme(m_names.bundleName), key,
                                                        *callerUid);
            if (!enabled) {
                emit addOutput(enabled.error(), OutputFormat::ErrorMessage);
                return false;
            }
            const Result<> saved = writeOwnerOnlyFile(
                packageRunInfo(m_signedPackage),
                installedRunInfoContents(m_names.bundleName, key));
            if (!saved) {
                emit addOutput(saved.error(), OutputFormat::ErrorMessage);
                return false;
            }
        }
        emit addOutput(Tr::tr("Packaging %1 as %2.").arg(m_names.libraryName,
                                                         m_names.bundleName),
                       OutputFormat::NormalMessage);
        if (const Result<qint64> written = layout.resourceConfig().writeFileContents(
                resourceConfig(layout, m_names.bundleName));
            !written) {
            emit addOutput(written.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> created = layout.resourceIds().ensureWritableDir(); !created) {
            emit addOutput(created.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return stageLibraries(layout);
    }

    bool stageLibraries(const PackageLayout &layout)
    {
        const Result<QList<QmlModule>> modules = qmlModules(m_settings);
        if (!modules) {
            emit addOutput(modules.error(), OutputFormat::ErrorMessage);
            return false;
        }
        if (const Result<> staged = stageQmlModules(layout.qmlResources(), *modules); !staged) {
            emit addOutput(staged.error(), OutputFormat::ErrorMessage);
            return false;
        }
        PackageStaging staging;
        staging.applicationLibrary = m_library;
        staging.otherFiles = {m_platformPlugin};
        for (const QmlModule &module : *modules) {
            if (!module.plugin.isEmpty())
                staging.otherFiles.append(module.plugin);
        }
        staging.waitLibrary = Sdk::waitLibrary(Sdk::deviceToolchainPath());
        staging.directories = packagedLibraryDirectories(m_settings)
                              + FilePaths{Sdk::deviceToolchainPath().pathAppended(
                                  "lib/aarch64-linux-ohos")};
        staging.provided = deviceLibraries(Sdk::sysrootPath(Sdk::deviceToolchainPath()));
        staging.debugServer = m_debugServer;
        if (staging.provided.isEmpty()) {
            emit addOutput(Tr::tr("The toolchain on this device has no sysroot libraries, "
                                  "which tell what the device provides."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        const Result<LibraryWalk> walk = stagePackageLibraries(layout, staging);
        if (!walk) {
            emit addOutput(walk.error(), OutputFormat::ErrorMessage);
            return false;
        }
        reportLibraryWalk(this, *walk);
        if (staging.waitLibrary.isEmpty()) {
            emit addOutput(Tr::tr("Cannot build %1, so the application cannot be held for a "
                                  "debugger.")
                               .arg(QLatin1String(Constants::HARMONYOS_WAIT_LIBRARY)),
                           OutputFormat::NormalMessage);
        }
        return true;
    }

    bool declareDebugServer(const PackageLayout &layout)
    {
        if (m_debugServer.isEmpty()) {
            emit addOutput(Tr::tr("The toolchain on this device has no debug server, so the "
                                  "package cannot be debugged."),
                           OutputFormat::NormalMessage);
            return true;
        }
        const Result<> declared = declareExecutableBinary(
            m_work.pathAppended("module.json"), packagedDebugServerEntry(layout));
        if (!declared) {
            emit addOutput(declared.error(), OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    bool checkDebugServerDeclared(const PackageLayout &layout)
    {
        const FilePath moduleJson = layout.resourceOutput().pathAppended("module.json");
        if (m_debugServer.isEmpty()
            || declaresExecutableBinary(moduleJson, packagedDebugServerEntry(layout))) {
            return true;
        }
        emit addOutput(Tr::tr("\"%1\" does not declare the debug server as an executable "
                              "binary, so the installed package could not start it.")
                           .arg(moduleJson.toUserOutput()),
                       OutputFormat::ErrorMessage);
        return false;
    }

    QtTaskTree::GroupItem toolTask(const CommandLine &command, const FilePath &workingDirectory)
    {
        using namespace QtTaskTree;

        const auto onSetup = [this, command, workingDirectory](Process &process) {
            processParameters()->setCommandLine(command);
            processParameters()->setWorkingDirectory(workingDirectory);
            return setupProcess(process) ? SetupResult::Continue : SetupResult::StopWithError;
        };
        const auto onDone = [this](const Process &process) { return handleProcessDone(process); };
        return ProcessTask(onSetup, onDone);
    }

    QtTaskTree::GroupItem packagingRecipe() final
    {
        using namespace QtTaskTree;

        const PackageLayout layout(m_work);
        const auto wasWritten = [this](const FilePath &file) {
            return [this, file] { return hasBuilt(this, file); };
        };
        return Group {
            QSyncTask([this] { return prepare(); }),
            toolTask(es2abcCommand(deviceTool("es2abc"), layout, m_template.apiVersion),
                     layout.records()),
            QSyncTask(wasWritten(layout.compiledRecords())),
            toolTask(restoolCommand(deviceTool("restool"), layout), m_work),
            QSyncTask(wasWritten(layout.resourceOutput().pathAppended("module.json"))),
            QSyncTask([this, layout] { return checkDebugServerDeclared(layout); }),
            toolTask(packCommand(deviceTool("ohos_packing_tool"), layout, m_unsignedPackage),
                     m_work),
            QSyncTask(wasWritten(m_unsignedPackage)),
            QSyncTask([this] { return notePackagedDebugPieces() && removeWorkDir(); })
        };
    }

    void setupOutputFormatter(OutputFormatter *formatter) final
    {
        formatter->addLineParsers(kit()->createOutputParsers());
        AbstractProcessStep::setupOutputFormatter(formatter);
    }

    QString m_buildKey;
    FilePath m_buildDirectory;
    FilePath m_settings;
    FilePath m_library;
    FilePath m_platformPlugin;
    FilePath m_work;
    FilePath m_unsignedPackage;
    FilePath m_signedPackage;
    PackageTemplate m_template;
    PackageNames m_names;
    ProvisioningProfile m_profile;
    HarmonyOsExtras m_extras;
    FilePath m_debugServer;
};

class PackageOnDeviceStepFactory final : public BuildStepFactory
{
public:
    PackageOnDeviceStepFactory()
    {
        registerStep<PackageOnDeviceStep>(Constants::HARMONYOS_PACKAGE_ON_DEVICE_STEP_ID);
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
        setSupportedConfiguration(Constants::HARMONYOS_THIS_DEVICE_DEPLOY_CONFIG_ID);
        setSupportedDeviceType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
        setRepeatable(false);
        setDisplayName(Tr::tr("Package HarmonyOS application on this device"));
    }
};

class InstallOnDeviceStep final : public PackagingStep
{
public:
    InstallOnDeviceStep(BuildStepList *bsl, Id id)
        : PackagingStep(bsl, id)
    {
        setDisplayName(Tr::tr("Install HarmonyOS package on this device"));
        setSummaryUpdater([] {
            return QString("<b>" + Tr::tr("Install .hap on this device with bm") + "</b>");
        });
    }

private:
    bool initPackaging(BuildConfiguration *bc) final
    {
        if (!requireThisDeviceDeployment(this, bc))
            return false;
        const QString buildKey = bc->activeBuildKey();
        if (buildKey.isEmpty()) {
            emit addOutput(Tr::tr("No active build target."), OutputFormat::ErrorMessage);
            return false;
        }
        m_hap = signedPackagePath(bc, buildKey);
        processParameters()->setWorkingDirectory(packageDir(bc));
        return true;
    }

    bool readPackageInfo()
    {
        m_output.clear();
        m_runInfo.clear();
        m_debugInfo = packageDebugInfo(m_hap).fileContents().value_or(QByteArray());
        const FilePath runInfo = packageRunInfo(m_hap);
        if (!runInfo.exists())
            return true;
        const Result<QByteArray> contents = runInfo.fileContents();
        if (!contents || !parseInstalledRunInfo(*contents)) {
            emit addOutput(Tr::tr("The package has invalid launch information."),
                           OutputFormat::ErrorMessage);
            return false;
        }
        m_runInfo = *contents;
        return true;
    }

    // In the sandbox of development tools, bm refuses with 9568269 a package in the private
    // storage of the application, but takes one in the user's folders.
    QtTaskTree::SetupResult setupStagingCopy(Async<Result<>> &task)
    {
        m_installPackage = m_hap;
        const FilePath root = FilePath::fromString("/storage/Users/currentUser");
        Result<std::unique_ptr<TemporaryFilePath>> staging = TemporaryFilePath::create(
            root / ".qtcreator-install-XXXXXX", true);
        if (!staging) {
            emit addOutput(Tr::tr("Cannot create a folder in the user's folders to install "
                                  "from (%1). Installing from the package folder of Qt "
                                  "Creator.").arg(staging.error()),
                           OutputFormat::NormalMessage);
            return QtTaskTree::SetupResult::StopWithSuccess;
        }
        m_staging = std::move(*staging);
        m_installPackage = m_staging->filePath().pathAppended(m_hap.fileName());
        task.setConcurrentCallData(
            [hap = m_hap, target = m_installPackage](QPromise<Result<>> &promise) {
                promise.addResult(hap.copyFile(target));
            });
        // A cancel waits for the copy, so that the folder is not removed under it.
        task.setFutureSynchronizer(nullptr);
        return QtTaskTree::SetupResult::Continue;
    }

    bool finishStagingCopy(const Async<Result<>> &task)
    {
        if (!task.isResultAvailable())
            return false;
        const Result<> copied = task.result();
        if (!copied) {
            emit addOutput(Tr::tr("Cannot copy the package to the folder to install from: %1")
                               .arg(copied.error()),
                           OutputFormat::ErrorMessage);
            return false;
        }
        return true;
    }

    void removeStaging()
    {
        if (!m_staging)
            return;
        const Result<> removed = m_staging->filePath().removeRecursively();
        m_staging.reset();
        if (!removed) {
            emit addOutput(Tr::tr("Cannot remove the folder with the copy of the package: %1")
                               .arg(removed.error()),
                           OutputFormat::ErrorMessage);
        }
    }

    QtTaskTree::GroupItem packagingRecipe() final
    {
        using namespace QtTaskTree;

        const auto onSetup = [this](Process &process) {
            processParameters()->setCommandLine(
                {FilePath::fromString(Constants::HARMONYOS_BUNDLE_MANAGER),
                 {"install", "-p", m_installPackage.nativePath()}});
            if (!setupProcess(process))
                return SetupResult::StopWithError;
            captureOutput(this, process, &m_output);
            return SetupResult::Continue;
        };
        const auto onDone = [this](const Process &process) {
            if (!handleProcessDone(process))
                return false;
            if (!m_output.contains("install bundle successfully")) {
                emit addOutput(Tr::tr("Installing the package on this device failed."),
                               OutputFormat::ErrorMessage);
                return false;
            }
            if (const Result<> noted = noteInstalledPackage(m_hap, m_runInfo, m_debugInfo);
                !noted) {
                emit addOutput(noted.error(), OutputFormat::ErrorMessage);
                return false;
            }
            return true;
        };
        return Group {
            QSyncTask([this] { return hasBuilt(this, m_hap) && readPackageInfo(); }),
            AsyncTask<Result<>>(
                [this](Async<Result<>> &task) { return setupStagingCopy(task); },
                [this](const Async<Result<>> &task) { return finishStagingCopy(task); }),
            ProcessTask(onSetup, onDone),
            onGroupDone([this] { removeStaging(); })
        };
    }

    FilePath m_hap;
    FilePath m_installPackage;
    std::unique_ptr<TemporaryFilePath> m_staging;
    QString m_output;
    QByteArray m_runInfo;
    QByteArray m_debugInfo;
};

class InstallOnDeviceStepFactory final : public BuildStepFactory
{
public:
    InstallOnDeviceStepFactory()
    {
        registerStep<InstallOnDeviceStep>(Constants::HARMONYOS_INSTALL_ON_DEVICE_STEP_ID);
        setSupportedStepList(ProjectExplorer::Constants::BUILDSTEPS_DEPLOY);
        setSupportedConfiguration(Constants::HARMONYOS_THIS_DEVICE_DEPLOY_CONFIG_ID);
        setSupportedDeviceType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
        setRepeatable(false);
        setDisplayName(Tr::tr("Install HarmonyOS package on this device"));
    }
};

class HarmonyOsDeployConfigurationFactory final : public DeployConfigurationFactory
{
public:
    HarmonyOsDeployConfigurationFactory()
    {
        setConfigBaseId(Constants::HARMONYOS_DEPLOY_CONFIG_ID);
        addSupportedTargetDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
        setDefaultDisplayName(Tr::tr("Deploy to HarmonyOS device"));
        addInitialStep(Constants::HARMONYOS_MAKE_HAP_STEP_ID);
        addInitialStep(Constants::HARMONYOS_PACKAGE_HAP_STEP_ID);
        addInitialStep(Constants::HARMONYOS_SIGN_HAP_STEP_ID);
        addInitialStep(Constants::HARMONYOS_INSTALL_HAP_STEP_ID);
    }
};

class ThisDeviceDeployConfigurationFactory final : public DeployConfigurationFactory
{
public:
    ThisDeviceDeployConfigurationFactory()
    {
        setConfigBaseId(Constants::HARMONYOS_THIS_DEVICE_DEPLOY_CONFIG_ID);
        addSupportedTargetDeviceType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
        setDefaultDisplayName(thisDeviceDeploymentName());
        addInitialStep(Constants::HARMONYOS_PACKAGE_ON_DEVICE_STEP_ID);
        addInitialStep(Constants::HARMONYOS_SIGN_HAP_STEP_ID);
        addInitialStep(Constants::HARMONYOS_INSTALL_ON_DEVICE_STEP_ID);
    }
};

void setupHarmonyOsDeployStep()
{
    static MakeHapStepFactory theMakeHapStepFactory;
    static PackageHapStepFactory thePackageHapStepFactory;
    static SignHapStepFactory theSignHapStepFactory;
    static InstallHapStepFactory theInstallHapStepFactory;
    if (HostOsInfo::isHarmonyHost()) {
        static PackageOnDeviceStepFactory thePackageOnDeviceStepFactory;
        static InstallOnDeviceStepFactory theInstallOnDeviceStepFactory;
    }
}

void setupHarmonyOsDeployConfiguration()
{
    static HarmonyOsDeployConfigurationFactory theHarmonyOsDeployConfigurationFactory;
    if (HostOsInfo::isHarmonyHost()) {
        static ThisDeviceDeployConfigurationFactory theThisDeviceDeployConfigurationFactory;
    }
}

#ifdef WITH_TESTS

class HarmonyOsManifestTest final : public QObject
{
    Q_OBJECT

private slots:
    void testApplicationOwnerId()
    {
        const Result<uint> failed = applicationOwnerId(0);
        QVERIFY(!failed);
        QVERIFY(!failed.error().contains("user 0"));
        QVERIFY(!applicationOwnerId(1));
        QVERIFY(!applicationOwnerId(9999));
        QVERIFY(!applicationOwnerId(uint(-2)));
        QCOMPARE(*applicationOwnerId(10000), 10000u);
        QCOMPARE(*applicationOwnerId(20010042), 20010042u);
    }

    void testPackageWorkDirPerTarget()
    {
        const FilePath packages = FilePath::fromString("/packages");
        const FilePath first = packageWorkDir(packages.pathAppended("first.hap"));
        const FilePath second = packageWorkDir(packages.pathAppended("second.hap"));
        QCOMPARE(first, packages.pathAppended("on-device/first"));
        QCOMPARE(second, packages.pathAppended("on-device/second"));
    }

    void testRemovesStalePackageDirs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath buildDirectory = root.pathAppended("build");
        QVERIFY(buildDirectory.ensureWritableDir());
        const FilePath live = root.pathAppended("packages/live");
        const FilePath stale = root.pathAppended("packages/stale");
        const FilePath unrecorded = root.pathAppended("packages/unrecorded");
        for (const FilePath &packages : {live, stale, unrecorded})
            QVERIFY(packages.pathAppended("on-device/a").ensureWritableDir());
        QVERIFY(buildDirectoryRecord(live).writeFileContents(buildDirectory.path().toUtf8()));
        QVERIFY(buildDirectoryRecord(stale).writeFileContents(
            root.pathAppended("removed").path().toUtf8()));

        QVERIFY(removeStalePackageDirs(root.pathAppended("packages")));
        QVERIFY(live.exists());
        QVERIFY(!stale.exists());
        QVERIFY(unrecorded.exists());
    }

    void testDeclareHnpPackage()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(manifest()));

        QVERIFY(declareHnpPackage(moduleJson, "qtctools.hnp"));
        const QString once = text(moduleJson);
        QVERIFY(once.contains("\"hnpPackages\""));
        QVERIFY(once.contains("\"package\": \"qtctools.hnp\""));
        QVERIFY(once.contains("\"type\": \"private\""));

        QVERIFY(declareHnpPackage(moduleJson, "qtctools.hnp"));
        QCOMPARE(text(moduleJson).count("hnpPackages"), 1);
    }

    void testDeclareLaunchScheme()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(abilityManifest()));

        QVERIFY(declareLaunchScheme(moduleJson, "exampleapp"));
        const QString once = text(moduleJson);
        QVERIFY(once.contains("\"scheme\": \"exampleapp\""));
        QVERIFY(once.contains("ohos.want.action.viewData"));
        // In the skill list of the ability that is launched, and beside what was there.
        QVERIFY(once.indexOf("exampleapp") > once.indexOf("\"skills\""));
        QVERIFY(once.indexOf("exampleapp") < once.indexOf("entity.system.home"));

        QVERIFY(declareLaunchScheme(moduleJson, "exampleapp"));
        QCOMPARE(text(moduleJson).count("exampleapp"), 1);
    }

    void testDeclareLaunchSchemeWithoutSkills()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(manifest()));

        QVERIFY(!declareLaunchScheme(moduleJson, "exampleapp"));
    }

    void testRunnerManifest()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(abilityManifest()));
        const FilePath expected = FilePath::fromString(dir.filePath("expected.json5"));
        QVERIFY(expected.writeFileContents(abilityManifest()));
        QVERIFY(addPermission(expected, "ohos.permission.INTERNET"));

        QVERIFY(prepareHostRunnerManifest(moduleJson));
        QCOMPARE(text(moduleJson), text(expected));
    }

    void testSetLaunchArguments()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath stage = FilePath::fromString(dir.filePath("QAbilityStage.ets"));
        const QByteArray declaration =
            "export default class QAbilityStage extends AbilityStage {\n"
            "\n"
            "  private static appArgs?: Array<string>;\n"
            "\n"
            "  private static setupQtApplicationCalled: boolean = false;\n"
            "}\n";
        QVERIFY(stage.writeFileContents(declaration));

        const Result<QStringList> first
            = setLaunchArguments(stage, {"-load", "HarmonyOS", "-pluginpath", "/data/x"});
        QVERIFY(first);
        QVERIFY(first->isEmpty());
        // Public, because the ability has to reach it to add what a run passes.
        QVERIFY(text(stage).contains("  public static appArgs?: Array<string> = [\n"
                                     "    \"-load\",\n"
                                     "    \"HarmonyOS\",\n"
                                     "    \"-pluginpath\",\n"
                                     "    \"/data/x\",\n"
                                     "  ];\n"));
        QVERIFY(!text(stage).contains("private static appArgs"));
        QVERIFY(text(stage).contains("setupQtApplicationCalled"));

        // A second run replaces what the first wrote instead of adding to it.
        const Result<QStringList> second = setLaunchArguments(stage, {"-load", "Other"});
        QVERIFY(second);
        QCOMPARE(*second, QStringList({"-load", "HarmonyOS", "-pluginpath", "/data/x"}));
        QCOMPARE(text(stage).count("appArgs"), 1);
        QVERIFY(!text(stage).contains("HarmonyOS"));

        QVERIFY(!setLaunchArguments(
            FilePath::fromString(dir.filePath("nothing.ets")), {"-load"}));
    }

    void testForwardWantArguments()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath ability = FilePath::fromString(dir.filePath("QAbility.ets"));
        const QByteArray onCreate =
            "export default class QAbility extends UIAbility {\n"
            "\n"
            "  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam) {\n"
            "    QAbilityStage.initQtAppContextIfNeeded(this.context.getApplicationContext());\n"
            "    qpa.handleAbilityOnCreate(this, want, launchParam);\n"
            "  }\n"
            "}\n";
        QVERIFY(ability.writeFileContents(onCreate));

        QVERIFY(forwardWantArguments(ability));
        const QString once = text(ability);
        QVERIFY(once.contains("want.parameters?.['io.qt.appArgsJson']"));
        QVERIFY(once.contains("QAbilityStage.appArgs = (QAbilityStage.appArgs ?? [])"));
        // The arguments have to be there before the context is set up, which is what
        // hands them over.
        QVERIFY(once.indexOf("io.qt.appArgsJson") < once.indexOf("initQtAppContextIfNeeded"));
        QVERIFY(once.contains("handleAbilityOnCreate"));

        QVERIFY(forwardWantArguments(ability));
        QCOMPARE(text(ability).count("io.qt.appArgsJson"), 1);

        QVERIFY(!forwardWantArguments(FilePath::fromString(dir.filePath("nothing.ets"))));
        const FilePath other = FilePath::fromString(dir.filePath("other.ets"));
        QVERIFY(other.writeFileContents("class X {}\n"));
        QVERIFY(!forwardWantArguments(other));
    }

    void testAddPermission()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(manifest()));

        QVERIFY(addPermission(moduleJson, "ohos.permission.INTERNET"));
        QCOMPARE(text(moduleJson).count("ohos.permission.INTERNET"), 1);
        QVERIFY(text(moduleJson).contains("ohos.permission.STORE_PERSISTENT_DATA"));

        QVERIFY(addPermission(moduleJson, "ohos.permission.INTERNET"));
        QCOMPARE(text(moduleJson).count("ohos.permission.INTERNET"), 1);
    }

    void testReadProvisioningProfile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath profile = FilePath::fromString(dir.filePath("profile.p7b"));
        // As in a real profile: DER bytes with a stray brace ahead of the JSON.
        const QByteArray udid(64, 'A');
        // Every raw string here has an even number of quotes in it, because moc
        // does not read R"(...)" as raw and loses the class over an odd one.
        const QByteArray blob = QByteArray("0\x82\x0f{\x06\x09*\x86H")
            + QByteArray(
                  R"({"version-name":"2.0.0","bundle-info":{"bundle-name":"Qt.Greatest.App"},)"
                  R"("validity":{"not-before":1786517983,"not-after":1818053383},)"
                  R"("type":"debug","debug-info":{"device-id-type":"udid",)"
                  R"("device-ids":["UDID"]},)"
                  R"("acls":{"allowed-acls":["ohos.permission.READ_PASTEBOARD"]}})")
                  .replace("UDID", udid);
        QVERIFY(profile.writeFileContents(blob));

        const ProvisioningProfile read = readProvisioningProfile(profile);
        QCOMPARE(read.bundleName, QString("Qt.Greatest.App"));
        QCOMPARE(read.allowedAcls, QStringList{"ohos.permission.READ_PASTEBOARD"});
        QCOMPARE(read.notBefore, qint64(1786517983));
        QCOMPARE(read.notAfter, qint64(1818053383));
        QCOMPARE(read.deviceIdType, QString("udid"));
        QCOMPARE(read.deviceIds.size(), 1);
        QCOMPARE(read.deviceIds.first(), QString::fromLatin1(udid));
    }

    // Each of these would otherwise reach the user as a device message about
    // something else entirely.
    void testProvisioningProblems()
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QString udid(64, 'a');

        ProvisioningProfile valid;
        valid.notBefore = now - 3600;
        valid.notAfter = now + 3600;
        valid.deviceIdType = "udid";
        valid.deviceIds = {udid};
        QVERIFY(provisioningProblems(valid, udid).isEmpty());
        // Upper case in the profile, lower case from the device, same device.
        QVERIFY(provisioningProblems(valid, udid.toUpper()).isEmpty());
        // Nothing to compare against is not a problem to report.
        QVERIFY(provisioningProblems(valid, {}).isEmpty());
        QVERIFY(provisioningProblems({}, udid).isEmpty());

        ProvisioningProfile expired = valid;
        expired.notAfter = now - 60;
        QCOMPARE(provisioningProblems(expired, udid).size(), 1);

        ProvisioningProfile future = valid;
        future.notBefore = now + 60;
        QCOMPARE(provisioningProblems(future, udid).size(), 1);

        QCOMPARE(provisioningProblems(valid, QString(64, 'b')).size(), 1);
        // A profile that lists devices some other way cannot be compared at all.
        ProvisioningProfile otherKind = valid;
        otherKind.deviceIdType = "sn";
        QVERIFY(provisioningProblems(otherKind, QString(64, 'b')).isEmpty());
    }

    void testSigningPassword()
    {
        const char *var = Constants::SIGNING_PLAIN_KEY_PASSWORD_ENV_VAR;
        const SigningConfig fromEnvironment{{QLatin1String(var), "environment"}};

        QCOMPARE(signingPassword("stored", fromEnvironment, var), "stored");
        QCOMPARE(signingPassword({}, fromEnvironment, var), "environment");
        QCOMPARE(signingPassword("stored", {}, var), "stored");
        QVERIFY(signingPassword({}, {}, var).isEmpty());
        QVERIFY(signingPassword({}, fromEnvironment,
                                Constants::SIGNING_PLAIN_STORE_PASSWORD_ENV_VAR).isEmpty());
    }

    void testSignArguments()
    {
        const SigningConfig config{
            {QLatin1String(Constants::SIGNING_KEY_ALIAS_ENV_VAR), "alias"},
            {QLatin1String(Constants::SIGNING_STORE_FILE_ENV_VAR), "/keys/store.p12"},
            {QLatin1String(Constants::SIGNING_CERT_PATH_ENV_VAR), "/keys/app.cer"},
            {QLatin1String(Constants::SIGNING_PROFILE_ENV_VAR), "/keys/app.p7b"}};

        const FilePath input = FilePath::fromString("/out/a-unsigned.hap");
        const FilePath output = FilePath::fromString("/out/a.hap");
        QCOMPARE(hapSignArguments(config, "keypw", "storepw", input, output),
                 QStringList({"sign-app", "-mode", "localSign", "-signAlg", "SHA256withECDSA",
                              "-signCode", "1", "-keyAlias", "alias", "-keyPwd", "keypw",
                              "-keystorePwd", "storepw", "-keystoreFile", "/keys/store.p12",
                              "-appCertFile", "/keys/app.cer", "-profileFile", "/keys/app.p7b",
                              "-inFile", input.nativePath(), "-outFile", output.nativePath()}));
    }

    void testOnDeviceStepsAreForHarmonyHostsOnly()
    {
        const auto isRegistered = [](const char *id) {
            return Utils::anyOf(BuildStepFactory::allBuildStepFactories(),
                                [id](const BuildStepFactory *factory) {
                                    return factory->stepId() == Id::fromString(QString::fromLatin1(id));
                                });
        };

        QVERIFY(isRegistered(Constants::HARMONYOS_MAKE_HAP_STEP_ID));
        QVERIFY(isRegistered(Constants::HARMONYOS_PACKAGE_HAP_STEP_ID));
        QVERIFY(isRegistered(Constants::HARMONYOS_SIGN_HAP_STEP_ID));
        QVERIFY(isRegistered(Constants::HARMONYOS_INSTALL_HAP_STEP_ID));
        QCOMPARE(isRegistered(Constants::HARMONYOS_PACKAGE_ON_DEVICE_STEP_ID),
                 HostOsInfo::isHarmonyHost());
        QCOMPARE(isRegistered(Constants::HARMONYOS_INSTALL_ON_DEVICE_STEP_ID),
                 HostOsInfo::isHarmonyHost());
    }

    void testSigningPasswordsKnownUpFront()
    {
        using namespace QtTaskTree;

        Core::SecretAspect keyAspect;
        Core::SecretAspect storeAspect;
        keyAspect.setValue("key");
        storeAspect.setValue("store");
        const Storage<SigningPasswords> storage;
        SigningPasswords result;
        // Bounds the test if the barrier misses the answers and never finishes.
        const DoneWith done = QTaskTree::runBlocking(
            Group{storage,
                  signingPasswordsTask(keyAspect, storeAspect, storage)
                      .withTimeout(std::chrono::seconds(10)),
                  onGroupDone([storage, &result] { result = *storage; })});
        QCOMPARE(done, DoneWith::Success);
        QCOMPARE(result.key, "key");
        QCOMPARE(result.store, "store");
        QVERIFY(result.errors.isEmpty());
    }

    void testDebugPluginSourceIsShipped()
    {
        const FilePath source = Core::ICore::resourcePath("harmonyos/qtcdebugplugin.cpp");
        QVERIFY2(source.exists(), qPrintable(source.toUserOutput()));
        const Result<QByteArray> contents = source.fileContents();
        QVERIFY(contents);
        QVERIFY(contents->contains("QGenericPluginFactoryInterface_iid"));
        QVERIFY(contents->contains("lldb-server"));
        QVERIFY(Core::ICore::resourcePath("harmonyos/qtcdebug.json").exists());
    }

    // What comes back is what the deploy step reports as the permissions to have the
    // profile allow, so a name that goes missing here takes the diagnostic with it.
    void testDropPermissions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(manifest()));

        const Result<QStringList> dropped = dropPermissions(
            moduleJson, {"ohos.permission.STORE_PERSISTENT_DATA", "ohos.permission.CAMERA"});
        QVERIFY(dropped);
        QCOMPARE(*dropped, QStringList{"ohos.permission.STORE_PERSISTENT_DATA"});
        QVERIFY(!text(moduleJson).contains("ohos.permission.STORE_PERSISTENT_DATA"));
        // The entry beside it, and the manifest around it, have to survive.
        QVERIFY(text(moduleJson).contains("ohos.permission.FILE_ACCESS_PERSIST"));
        QVERIFY(text(moduleJson).contains("\"mainElement\": \"QAbility\""));
    }

    void testInstallNote()
    {
        const QByteArray note = "serial=1.2.3.4:5\npackage=abc123\nupdated=1788191262345\n";
        QVERIFY(noteHolds(note, "1.2.3.4:5", "abc123", "1788191262345"));
        // Another device, another build, and a package that was replaced behind our back.
        QVERIFY(!noteHolds(note, "9.9.9.9:9", "abc123", "1788191262345"));
        QVERIFY(!noteHolds(note, "1.2.3.4:5", "def456", "1788191262345"));
        QVERIFY(!noteHolds(note, "1.2.3.4:5", "abc123", "1788191262999"));
        // No package on the device at all, which is what an empty update time means.
        QVERIFY(!noteHolds(note, "1.2.3.4:5", "abc123", ""));
        QVERIFY(!noteHolds("", "1.2.3.4:5", "abc123", "1788191262345"));
    }

    void testSetApplicationLibrary()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath constants = FilePath::fromString(dir.filePath("QtAppConstants.ets"));
        QVERIFY(constants.writeFileContents(
            "export const APP_LIBRARY_NAME = 'libhostutorial.so';\n"
            "export const LOG_DOMAIN = 0x0000;\n"));

        const Result<QString> previous = setApplicationLibrary(constants, "libqtcrunner.so");
        QVERIFY(previous);
        QCOMPARE(*previous, QString("libhostutorial.so"));
        const Result<QByteArray> contents = constants.fileContents();
        QVERIFY(contents);
        QVERIFY(contents->contains("APP_LIBRARY_NAME = 'libqtcrunner.so'"));
        QVERIFY(contents->contains("LOG_DOMAIN"));

        // Idempotent, and it still reports what is there.
        const Result<QString> again = setApplicationLibrary(constants, "libqtcrunner.so");
        QVERIFY(again);
        QCOMPARE(*again, QString("libqtcrunner.so"));

        const FilePath other = FilePath::fromString(dir.filePath("Other.ets"));
        QVERIFY(other.writeFileContents("export const LOG_TAG = 'nothing here';\n"));
        QVERIFY(!setApplicationLibrary(other, "libqtcrunner.so"));
    }

    void testDropPackagedQt()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath libraries = FilePath::fromString(dir.path());
        const QStringList packaged = {"libQt6Core.so", "libQt6Widgets.so", "libqohos.so",
                                      "libicuuc.so", "libc++_shared.so", "libqtcrunner.so",
                                      "styles/libqohosstyle.so", "generic/libqtcdebug.so"};
        for (const QString &name : packaged) {
            const FilePath file = libraries.pathAppended(name);
            QVERIFY(file.parentDir().ensureWritableDir());
            QVERIFY(file.writeFileContents("x"));
        }

        QVERIFY(dropPackagedQt(libraries));
        QStringList left;
        for (const FilePath &file : libraries.dirEntries(DirFilterFlag::AllEntries
                                                         | DirFilterFlag::NoDotAndDotDot)) {
            left.append(file.fileName());
        }
        left.sort();
        QCOMPARE(left, QStringList({"libc++_shared.so", "libicuuc.so", "libqtcrunner.so"}));
    }

    void testGeneratedProjectDir()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath build = FilePath::fromString(dir.path());

        // Nothing built yet: the guess is the top of the build directory.
        QCOMPARE(generatedProjectDir(build, "app"), build.pathAppended("harmonyos-build"));

        const FilePath example = build.pathAppended("_deps/lib-src/examples");
        QVERIFY(example.ensureWritableDir());
        const QString settingsName = "demo-harmony-deployment-settings.json";
        QVERIFY(example.pathAppended(settingsName).writeFileContents("{}"));
        QVERIFY(deploymentSettings(build, "demo").isEmpty());
        const FilePath built = build.pathAppended("_deps/lib-build/examples");
        QVERIFY(built.ensureWritableDir());
        QVERIFY(built.pathAppended(settingsName).writeFileContents("{}"));
        QCOMPARE(deploymentSettings(build, "demo"), built.pathAppended(settingsName));

        // An application in a subdirectory - Qt Creator's own is in src/app - is where
        // harmonydeployqt was told to generate.
        const FilePath nested = build.pathAppended("src/app");
        QVERIFY(nested.ensureWritableDir());
        QVERIFY(nested.pathAppended("app-harmony-deployment-settings.json")
                    .writeFileContents("{}"));
        QCOMPARE(generatedProjectDir(build, "app"), nested.pathAppended("harmonyos-build"));
        // Another target's settings are not this target's.
        QCOMPARE(generatedProjectDir(build, "other"), build.pathAppended("harmonyos-build"));

        // Newer Qt versions name the directory, which is per target by default.
        const FilePath perTarget = nested.pathAppended("harmonyos-build-app");
        QVERIFY(nested.pathAppended("app-harmony-deployment-settings.json")
                    .writeFileContents(QString(R"({ "harmonyos-build-directory": "%1" })")
                                           .arg(perTarget.path())
                                           .toUtf8()));
        QCOMPARE(generatedProjectDir(build, "app"), perTarget);
    }

    void testHarmonyOsExtras()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath build = FilePath::fromString(dir.path());
        QVERIFY(build.pathAppended("app-harmony-deployment-settings.json").writeFileContents("{}"));

        // A project that declares nothing gets nothing.
        QVERIFY(harmonyOsExtras(build, "app").resourceDirectories.isEmpty());
        QVERIFY(harmonyOsExtras(build, "app").launchArguments.isEmpty());
        // The device toolchain is hundreds of megabytes, so it is only there on request.
        QVERIFY(build.pathAppended("app-harmonyos-extras.json").writeFileContents("{}"));
        QVERIFY(!harmonyOsExtras(build, "app").deviceToolchain);

        QVERIFY(build.pathAppended("app-harmonyos-extras.json").writeFileContents(
            R"({ "resource-directories": ["/tmp/share/app"],
                 "native-package-files": ["/tmp/bin/ssh", "/tmp/lib/libcrypto.so.3"],
                 "launch-arguments": ["-resourcepath", "/data/x"],
                 "launch-schemes": ["exampleapp"], "device-toolchain": true })"));
        const HarmonyOsExtras extras = harmonyOsExtras(build, "app");
        QCOMPARE(extras.resourceDirectories.size(), 1);
        QCOMPARE(extras.resourceDirectories.first(), FilePath::fromString("/tmp/share/app"));
        QCOMPARE(extras.nativePackageFiles,
                 FilePaths({FilePath::fromString("/tmp/bin/ssh"),
                            FilePath::fromString("/tmp/lib/libcrypto.so.3")}));
        QCOMPARE(extras.launchArguments, QStringList({"-resourcepath", "/data/x"}));
        QCOMPARE(extras.launchSchemes, QStringList{"exampleapp"});
        QVERIFY(extras.deviceToolchain);
    }

    void testNativePackagePath()
    {
        QCOMPARE(QString(Constants::HARMONYOS_NATIVE_PACKAGE_BIN),
                 QString("/data/app/%1.org/%1_%2/bin")
                     .arg(QString(Constants::HARMONYOS_NATIVE_PACKAGE),
                          QString(Constants::HARMONYOS_NATIVE_PACKAGE_VERSION)));
        QCOMPARE(QString(Constants::HARMONYOS_DEBUG_SERVER_PATH),
                 QString(Constants::HARMONYOS_NATIVE_PACKAGE_BIN) + "/lldb-server");
    }

    void testHostCommandLine()
    {
        const CommandLine inferior{FilePath::fromString("/data/my app/hello"),
                                   "-x \"two words\" end", CommandLine::Raw};
        const CommandLine host = hostedCommandLine(inferior, 8124);
        QCOMPARE(host.executable(), FilePath::fromString(Constants::HARMONYOS_HOST_PATH));
        QCOMPARE(host.splitArguments(),
                 QStringList({"8124", "/data/my app/hello", "-x", "two words", "end"}));
    }

    void testStageNativePackageFiles()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath tools = root.pathAppended("tools");
        QVERIFY(tools.ensureWritableDir());
        const FilePath ssh = tools.pathAppended("ssh");
        QVERIFY(ssh.writeFileContents("not really a client"));
        QVERIFY(ssh.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                   | QFile::ReadGroup | QFile::ExeGroup));

        const FilePath binDir = root.pathAppended("staging/bin");
        QVERIFY(stageNativePackageFiles({ssh}, binDir));
        const FilePath staged = binDir.pathAppended("ssh");
        QVERIFY(staged.isFile());
        QCOMPARE(staged.fileContents().value_or(QByteArray()), QByteArray("not really a client"));
        const QFile::Permissions permissions = staged.permissions();
        QVERIFY(permissions & QFile::ReadOther);
        QVERIFY(permissions & QFile::ExeOther);

        QVERIFY(stageNativePackageFiles({ssh}, binDir));

        QVERIFY(!stageNativePackageFiles({tools.pathAppended("nothing")}, binDir));
        QVERIFY(!stageNativePackageFiles({tools}, binDir));
    }

    void testPackageNote()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath hap = FilePath::fromString(dir.filePath("entry.hap"));
        QVERIFY(hap.writeFileContents("not really a package"));

        // Nothing noted yet: the package has to be built.
        QVERIFY(!packageIsCurrent(hap, "content", "signing"));
        QVERIFY(packageNote(hap).writeFileContents(packageNoteFor("content", "signing").toUtf8()));
        QVERIFY(packageIsCurrent(hap, "content", "signing"));

        // Either half changing invalidates it: new content, or new signing material.
        QVERIFY(!packageIsCurrent(hap, "other", "signing"));
        QVERIFY(!packageIsCurrent(hap, "content", "other"));
        // A content hash that could not be computed is never current.
        QVERIFY(!packageIsCurrent(hap, {}, "signing"));
        // Nor is a package that is not there, however good the note.
        QVERIFY(hap.removeFile());
        QVERIFY(!packageIsCurrent(hap, "content", "signing"));
    }

    void testFingerprintCoversStagedServer()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath project = root.pathAppended("harmonyos-project");
        QVERIFY(project.pathAppended("entry").ensureWritableDir());
        QVERIFY(project.pathAppended("entry/module.json5").writeFileContents("{}"));
        const QString bare = packagedContentFingerprint(project);
        QVERIFY(!bare.isEmpty());

        const FilePath note = root.pathAppended("harmonyos-hnp/server.stamp");
        QVERIFY(note.parentDir().ensureWritableDir());
        QVERIFY(note.writeFileContents("one"));
        const QString withServer = packagedContentFingerprint(project);
        QVERIFY(withServer != bare);

        QVERIFY(note.writeFileContents("another"));
        QVERIFY(packagedContentFingerprint(project) != withServer);
    }

    void testDebugPieces_data()
    {
        QTest::addColumn<bool>("debug");
        QTest::addColumn<bool>("platformStart");
        QTest::addColumn<bool>("runWithoutInstalling");
        QTest::addColumn<bool>("nativePackageFiles");
        QTest::addColumn<bool>("server");
        QTest::addColumn<bool>("plugin");

        QTest::newRow("release") << false << false << false << false << false << false;
        QTest::newRow("release with all") << false << false << true << true << false << false;
        QTest::newRow("platform") << true << true << false << false << false << false;
        QTest::newRow("gate") << true << false << false << false << true << true;
        QTest::newRow("platform, runner") << true << true << true << false << true << false;
        QTest::newRow("platform, own files") << true << true << false << true << true << false;
        QTest::newRow("gate, runner") << true << false << true << false << true << false;
        QTest::newRow("gate, own files") << true << false << false << true << true << true;
    }

    void testDebugPieces()
    {
        QFETCH(bool, debug);
        QFETCH(bool, platformStart);
        QFETCH(bool, runWithoutInstalling);
        QFETCH(bool, nativePackageFiles);
        QFETCH(bool, server);
        QFETCH(bool, plugin);

        const DebugPieces pieces = debugPieces(
            debug ? BuildConfiguration::Debug : BuildConfiguration::Release,
            platformStart,
            runWithoutInstalling,
            nativePackageFiles);
        QCOMPARE(pieces.server, server);
        QCOMPARE(pieces.plugin, plugin);
    }

    void testDropDebugPlugin()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath project = FilePath::fromString(dir.path()).pathAppended("harmonyos-project");
        const FilePath plugin = debugPluginPath(project);
        const FilePath generic = plugin.parentDir();
        const FilePath libraries = generic.parentDir();

        QVERIFY(dropDebugPlugin(project));
        QVERIFY(!libraries.exists());

        QVERIFY(generic.ensureWritableDir());
        QVERIFY(plugin.writeFileContents("plugin"));
        const FilePath other = generic.pathAppended("libother.so");
        QVERIFY(other.writeFileContents("other"));
        QVERIFY(dropDebugPlugin(project));
        QVERIFY(!plugin.exists());
        QVERIFY(other.isFile());

        QVERIFY(other.removeFile());
        QVERIFY(plugin.writeFileContents("plugin"));
        QVERIFY(dropDebugPlugin(project));
        QVERIFY(!plugin.exists());
        QVERIFY(!generic.exists());
        QVERIFY(libraries.isDir());
    }

    void testDebugServerPacked_data()
    {
        QTest::addColumn<QString>("staged");
        QTest::addColumn<bool>("packed");

        QTest::newRow("nothing staged") << QString() << false;
        QTest::newRow("other files") << QString("qtchost") << false;
        QTest::newRow("server") << QString("lldb-server") << true;
        QTest::newRow("server and others") << QString("qtchost,lldb-server") << true;
    }

    void testDebugServerPacked()
    {
        QFETCH(QString, staged);
        QFETCH(bool, packed);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath project = root.pathAppended("harmonyos-project");
        FilePaths files;
        for (const QString &name : staged.split(',', Qt::SkipEmptyParts)) {
            const FilePath file = root.pathAppended("sdk/bin").pathAppended(name);
            QVERIFY(file.parentDir().ensureWritableDir());
            QVERIFY(file.writeFileContents(name.toUtf8()));
            files << file;
        }
        if (!files.isEmpty()) {
            const FilePath stamp = nativePackageStamp(project);
            QVERIFY(stamp.parentDir().ensureWritableDir());
            QVERIFY(stamp.writeFileContents(nativePackageState({}, files)));
        }
        QCOMPARE(debugServerPacked(project), packed);
    }

    void testGateDebugServerProblem_data()
    {
        QTest::addColumn<bool>("sdkServer");
        QTest::addColumn<bool>("packed");
        QTest::addColumn<bool>("plugin");
        QTest::addColumn<QString>("problem");

        QTest::newRow("packed") << true << true << true << QString();
        QTest::newRow("packed, no longer in the SDK") << false << true << true << QString();
        QTest::newRow("packed without the plugin")
            << true << true << false << QString("no debug plugin");
        QTest::newRow("packed without the plugin, no longer in the SDK")
            << false << true << false << QString("no debug plugin");
        QTest::newRow("not packed") << true << false << true << QString("Deploy it again");
        QTest::newRow("not in the SDK") << false << false << false << QString("HarmonyOS SDK");
    }

    void testGateDebugServerProblem()
    {
        QFETCH(bool, sdkServer);
        QFETCH(bool, packed);
        QFETCH(bool, plugin);
        QFETCH(QString, problem);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath project = root.pathAppended("harmonyos-project");
        const FilePath server = root.pathAppended("sdk/bin/lldb-server");
        QVERIFY(server.parentDir().ensureWritableDir());
        QVERIFY(server.writeFileContents("server"));
        if (packed) {
            const FilePath stamp = nativePackageStamp(project);
            QVERIFY(stamp.parentDir().ensureWritableDir());
            QVERIFY(stamp.writeFileContents(nativePackageState({}, {server})));
        }
        if (plugin) {
            QVERIFY(debugPluginPath(project).parentDir().ensureWritableDir());
            QVERIFY(debugPluginPath(project).writeFileContents("plugin"));
        }

        const QString message = gateDebugServerProblem(sdkServer ? server : FilePath(), project);
        if (problem.isEmpty())
            QVERIFY2(message.isEmpty(), qPrintable(message));
        else
            QVERIFY2(message.contains(problem), qPrintable(message));
    }

    void testTakeBuiltPackage()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath project = root.pathAppended("harmonyos-project");
        const FilePath built = project.pathAppended(
            "entry/build/default/outputs/default/entry-default-unsigned.hap");
        const FilePath package = root.pathAppended("harmonyos-package/app-unsigned.hap");

        QVERIFY(!takeBuiltPackage(project, package));

        QVERIFY(built.parentDir().ensureWritableDir());
        QVERIFY(built.writeFileContents("new"));
        QVERIFY(takeBuiltPackage(project, package));
        QCOMPARE(package.fileContents().value_or(QByteArray()), QByteArray("new"));
        QVERIFY(!built.exists());

        QVERIFY(built.writeFileContents("newer"));
        QVERIFY(takeBuiltPackage(project, package));
        QCOMPARE(package.fileContents().value_or(QByteArray()), QByteArray("newer"));
        QVERIFY(!built.exists());
    }

    void testNativePackageState()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        QVERIFY(nativePackageState({}, {}).isEmpty());

        const FilePath server = root.pathAppended("lldb-server");
        QVERIFY(server.writeFileContents("one"));
        const QByteArray one = nativePackageState({}, {server});
        QVERIFY(!one.isEmpty());
        QCOMPARE(nativePackageState({}, {server}), one);

        // Another server of the same size, as a rebuilt one is.
        QVERIFY(server.writeFileContents("two"));
        const QByteArray two = nativePackageState({}, {server});
        QVERIFY(two != one);

        // The toolchain counts by its stamp alone, not by what it holds.
        const FilePath toolchain = root.pathAppended("toolchain");
        QVERIFY(toolchain.pathAppended("bin").ensureWritableDir());
        QVERIFY(toolchain.pathAppended("qtctools.stamp").writeFileContents("1 sdk"));
        const QByteArray withToolchain = nativePackageState(toolchain, {server});
        QVERIFY(withToolchain != two);
        QVERIFY(toolchain.pathAppended("bin/clang").writeFileContents("clang"));
        QCOMPARE(nativePackageState(toolchain, {server}), withToolchain);
        QVERIFY(toolchain.pathAppended("qtctools.stamp").writeFileContents("1 other sdk"));
        QVERIFY(nativePackageState(toolchain, {server}) != withToolchain);
    }

    void testStageNativePackage()
    {
        const auto notCanceled = [] { return false; };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath staging = root.pathAppended("harmonyos-hnp");
        const FilePath packed = staging.pathAppended("package/qtctools.hnp");
        const FilePath server = root.pathAppended("lldb-server");
        QVERIFY(server.writeFileContents("one"));

        const Result<StagedNativePackage> first = stageNativePackage(notCanceled, {}, {server},
                                                                     staging, packed);
        QVERIFY(first);
        QCOMPARE(first->source, staging.pathAppended("server"));
        QVERIFY(first->source.pathAppended("bin/lldb-server").isFile());

        // What finishPacking() leaves behind.
        QVERIFY(packed.parentDir().ensureWritableDir());
        QVERIFY(packed.writeFileContents("hnp"));
        QVERIFY(staging.pathAppended("server.stamp").writeFileContents(first->state));
        const Result<StagedNativePackage> again = stageNativePackage(notCanceled, {}, {server},
                                                                     staging, packed);
        QVERIFY(again);
        QVERIFY(again->source.isEmpty());
        QCOMPARE(again->state, first->state);

        QVERIFY(server.writeFileContents("two"));
        const Result<StagedNativePackage> changed = stageNativePackage(notCanceled, {}, {server},
                                                                       staging, packed);
        QVERIFY(changed);
        QVERIFY(!changed->source.isEmpty());
        QVERIFY(!staging.pathAppended("server.stamp").exists());

        const Result<StagedNativePackage> none = stageNativePackage(notCanceled, {}, {}, staging,
                                                                    packed);
        QVERIFY(none);
        QVERIFY(none->state.isEmpty());
        QVERIFY(!staging.pathAppended("server").exists());
    }

    void testCancelStaging()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath sdk = root.pathAppended("sdk");
        QVERIFY(writeFakeDeviceSdk(sdk, Elf_EM_AARCH64));
        const FilePath staging = root.pathAppended("harmonyos-hnp");
        const FilePath packed = staging.pathAppended("package/qtctools.hnp");
        const FilePath server = root.pathAppended("lldb-server");
        QVERIFY(server.writeFileContents("one"));
        int checks = 0;
        const auto canceledSoon = [&checks] { return ++checks > 2; };
        const auto notCanceled = [] { return false; };

        // Stopped within one directory of the SDK, rather than only after all of it.
        QVERIFY(sdk.pathAppended("native/sysroot/usr/lib/libm.so").writeFileContents("libm"));
        const FilePath libs = staging.pathAppended("toolchain/sysroot/usr/lib");
        const auto stagedLibs = [libs] { return libs.dirEntries(DirFilterFlag::Files).size(); };
        QVERIFY(!stageNativePackage([stagedLibs] { return stagedLibs() > 0; }, sdk, {server},
                                    staging, packed));
        QCOMPARE(stagedLibs(), 1);

        // Stopped while the toolchain is laid out, which is then not taken as complete.
        QVERIFY(!stageNativePackage(canceledSoon, sdk, {server}, staging, packed));
        QVERIFY(!staging.pathAppended("toolchain/qtctools.stamp").exists());
        const Result<StagedNativePackage> first
            = stageNativePackage(notCanceled, sdk, {server}, staging, packed);
        QVERIFY(first);
        QVERIFY(first->source.pathAppended("bin/clang").isFile());

        // Stopped while the laid out toolchain is copied into what is packed.
        QVERIFY(server.writeFileContents("two"));
        checks = 0;
        QVERIFY(!stageNativePackage(canceledSoon, sdk, {server}, staging, packed));
        const Result<StagedNativePackage> second
            = stageNativePackage(notCanceled, sdk, {server}, staging, packed);
        QVERIFY(second);
        QVERIFY(second->source.pathAppended("bin/clang").isFile());
        QVERIFY(second->source.pathAppended("bin/lldb-server").isFile());
        QVERIFY(!second->source.pathAppended("qtctools.stamp").exists());
    }

    void testLibraryDirectories()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath settings = FilePath::fromString(dir.filePath("settings.json"));

        QVERIFY(settings.writeFileContents("{}"));
        QVERIFY(libraryDirectories(settings).isEmpty());

        QVERIFY(settings.writeFileContents(
            R"({ "qtLibsDirectory": "/qt/lib",
                 "extra-libs-dirs": ["/deps/lib", "/more/lib"] })"));
        QCOMPARE(libraryDirectories(settings),
                 FilePaths({FilePath::fromString("/qt/lib"), FilePath::fromString("/deps/lib"),
                            FilePath::fromString("/more/lib")}));

        QVERIFY(settings.writeFileContents(
            R"({ "qtLibsDirectory": "/qt/lib",
                 "extra-libs-dirs": ["/deps/lib", "/build/shapes"],
                 "project-libraries": ["/qt/lib/libQt6Core.so", "/build/shapes/libshapes.so",
                                       "", "libfoo.so",
                                       "/build/qml/Shapes/libshapesplugin.so"] })"));
        QCOMPARE(packagedLibraryDirectories(settings),
                 FilePaths({FilePath::fromString("/qt/lib"), FilePath::fromString("/build/shapes"),
                            FilePath::fromString("/build/qml/Shapes"),
                            FilePath::fromString("/deps/lib")}));
        QCOMPARE(libraryDirectories(settings),
                 FilePaths({FilePath::fromString("/qt/lib"), FilePath::fromString("/deps/lib"),
                            FilePath::fromString("/build/shapes")}));
    }

    void testFindLibrary()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath one = root.pathAppended("one");
        const FilePath two = root.pathAppended("two");
        QVERIFY(one.ensureWritableDir());
        QVERIFY(two.ensureWritableDir());
        QVERIFY(two.pathAppended("libfoo.so").writeFileContents("x"));

        QCOMPARE(findLibrary("libfoo.so", {one, two}), two.pathAppended("libfoo.so"));
        QVERIFY(findLibrary("libbar.so", {one, two}).isEmpty());

        QVERIFY(two.pathAppended("libicudata.so").writeFileContents("x"));
        QCOMPARE(findLibrary("libicudata.so.78", {one, two}),
                 two.pathAppended("libicudata.so"));
        QVERIFY(two.pathAppended("libicudata.so.78.1").writeFileContents("x"));
        QCOMPARE(findLibrary("libicudata.so.78", {one, two}),
                 two.pathAppended("libicudata.so.78.1"));
        QVERIFY(two.pathAppended("libicudata.so.78").writeFileContents("x"));
        QCOMPARE(findLibrary("libicudata.so.78", {one, two}),
                 two.pathAppended("libicudata.so.78"));
    }

    void testNeededLibraries()
    {
        const FilePath self = elfHostBinary();
        if (self.isEmpty())
            QSKIP("Not an ELF platform.");
        const QStringList needed = ElfReader(self).neededLibraries();
        QVERIFY(!needed.isEmpty());

        const Result<QByteArray> contents = self.fileContents();
        QVERIFY(contents);
        for (const QString &name : needed) {
            QVERIFY2(name.contains(".so"), qPrintable(name));
            QVERIFY2(contents->contains(name.toUtf8()), qPrintable(name));
        }
    }

    void testCompleteLibraries()
    {
        const FilePath self = elfHostBinary();
        if (self.isEmpty())
            QSKIP("Not an ELF platform.");
        const QStringList needed = ElfReader(self).neededLibraries();
        QVERIFY(!needed.isEmpty());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath libraries = root.pathAppended("libs");
        QVERIFY(libraries.pathAppended("plugins").ensureWritableDir());
        QVERIFY(self.copyFile(libraries.pathAppended("plugins/libstaged.so")));

        const QSet<QString> all(needed.begin(), needed.end());
        LibraryWalk walk = completeLibraries(libraries, {}, all);
        QVERIFY(walk.error.isEmpty());
        QVERIFY(walk.added.isEmpty());
        QVERIFY(walk.missing.isEmpty());

        QSet<QString> withoutFirst = all;
        withoutFirst.remove(needed.first());
        walk = completeLibraries(libraries, {}, withoutFirst);
        QCOMPARE(walk.missing.size(), 1);
        QCOMPARE(walk.missing.first().name, needed.first());
        QCOMPARE(walk.missing.first().neededBy, QString("libstaged.so"));

        const FilePath source = root.pathAppended("source");
        QVERIFY(source.ensureWritableDir());
        QVERIFY(source.pathAppended(needed.first()).writeFileContents("no library at all"));
        walk = completeLibraries(libraries, {source}, withoutFirst);
        QVERIFY(walk.missing.isEmpty());
        QCOMPARE(walk.added, QStringList(needed.first()));
        QVERIFY(libraries.pathAppended(needed.first()).isFile());

        walk = completeLibraries(libraries, {}, withoutFirst);
        QVERIFY(walk.added.isEmpty());
        QVERIFY(walk.missing.isEmpty());
    }

    void testQtLibraries()
    {
        const FilePath self = elfHostBinary();
        if (self.isEmpty())
            QSKIP("Not an ELF platform.");
        const QStringList needed = ElfReader(self).neededLibraries();
        QVERIFY(!needed.isEmpty());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath application = root.pathAppended("libapp.so");
        QVERIFY(self.copyFile(application));

        QVERIFY(qtLibraries(application, {}).files.isEmpty());
        QVERIFY(qtLibraries(application, {root}).files.isEmpty());

        const FilePath source = root.pathAppended("lib");
        QVERIFY(source.ensureWritableDir());
        for (const QString &name : needed)
            QVERIFY(self.copyFile(source.pathAppended(name)));

        // One of the copies asks for a name nothing else does, so it is only found if the
        // walk follows what the dependencies need in turn.
        const QString hidden = needed.first().left(3) + "0" + needed.first().mid(4);
        QVERIFY(!needed.contains(hidden));
        const Result<QByteArray> contents = self.fileContents();
        QVERIFY(contents);
        QByteArray from = needed.first().toUtf8();
        from.append('\0');
        QByteArray to = hidden.toUtf8();
        to.append('\0');
        QByteArray renamed = *contents;
        renamed.replace(from, to);
        QVERIFY(renamed != *contents);
        QVERIFY(source.pathAppended(needed.last()).writeFileContents(renamed));
        QVERIFY(self.copyFile(source.pathAppended(hidden)));

        QStringList expected = needed;
        expected.append(hidden);
        expected.sort();
        const QtLibraries all = qtLibraries(application, {source});
        QCOMPARE(Utils::transform(all.files, &QtLibrary::name), expected);
        QCOMPARE(all.tag.size(), 16);
        QCOMPARE(qtLibraries(application, {source}).tag, all.tag);

        // A plugin is a root of the same walk, and travels under the directory its kind
        // lives in, which is what tells the runner it is one.
        const FilePath plugins = root.pathAppended("plugins/platforms");
        QVERIFY(plugins.ensureWritableDir());
        const FilePath plugin = plugins.pathAppended("libqohos.so");
        QVERIFY(self.copyFile(plugin));
        const QtLibraries withPlugin = qtLibraries(application, {source}, {plugin});
        QCOMPARE(Utils::transform(withPlugin.files, &QtLibrary::name),
                 QStringList(expected) << "platforms/libqohos.so");
        QVERIFY(withPlugin.tag != all.tag);

        // A library found as the file behind its name still travels under the name.
        const FilePath behind = source.pathAppended(needed.last() + ".9");
        QVERIFY(source.pathAppended(needed.last()).renameFile(behind));
        QCOMPARE(Utils::transform(qtLibraries(application, {source}).files, &QtLibrary::name),
                 expected);
        QVERIFY(behind.renameFile(source.pathAppended(needed.last())));

        // The tag is about the files, not only about their names.
        QByteArray grown = *contents;
        grown.append("more");
        QVERIFY(source.pathAppended(hidden).writeFileContents(grown));
        QVERIFY(qtLibraries(application, {source}).tag != all.tag);
    }

    void testMissingLibraries()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath core = root.pathAppended("libQt6Core.so.6");
        const FilePath platform = root.pathAppended("libqohos.so");
        QVERIFY(core.writeFileContents("core"));
        QVERIFY(platform.writeFileContents("platform"));
        const QtLibraries qt{"tag", {{"libQt6Core.so.6", core},
                                     {"platforms/libqohos.so", platform}}};
        const auto names = [&qt](const QString &listing) {
            return Utils::transform(missingLibraries(qt, listing), &QtLibrary::name);
        };

        QCOMPARE(names({}), QStringList({"libQt6Core.so.6", "platforms/libqohos.so"}));
        // As the device's shell writes it, with the line ends hdc gives it.
        QCOMPARE(names("4 ./libQt6Core.so.6\r\n8 ./registered/platforms/libqohos.so\r\n"),
                 QStringList());
        // A transfer that broke off, and plugins that are not where they would be read from,
        // the second one where Qt would find it.
        QCOMPARE(names("2 ./libQt6Core.so.6\n8 ./libqohos.so\n8 ./platforms/libqohos.so\n"),
                 QStringList({"libQt6Core.so.6", "platforms/libqohos.so"}));
        QCOMPARE(names("/bin/sh: cd: no such directory\n4 ./libQt6Core.so.6\n"),
                 QStringList({"platforms/libqohos.so"}));
    }

    void testQtPlugins()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath settings = root.pathAppended("settings.json");
        QVERIFY(qtPlugins(settings).isEmpty());

        QVERIFY(settings.writeFileContents(QString(R"({ "qtPluginsDirectory": "%1" })")
                                               .arg(root.path()).toUtf8()));
        // The directory is only worth anything when the plugin is in it.
        QVERIFY(qtPlugins(settings).isEmpty());

        const FilePath platform = root.pathAppended("platforms/libqohos.so");
        QVERIFY(platform.parentDir().ensureWritableDir());
        QVERIFY(platform.writeFileContents("not an ELF file, but a file"));
        QCOMPARE(qtPlugins(settings), FilePaths{platform});

        // The QML plugins are the ones qmlimportscanner listed for the target, where they
        // exist.
        const FilePath appSettings = root.pathAppended("app-harmony-deployment-settings.json");
        QVERIFY(appSettings.writeFileContents(settings.fileContents().value_or(QByteArray())));
        const FilePath layouts = root.pathAppended("qml/QtQuick/Layouts/libqquicklayoutsplugin.so");
        QVERIFY(layouts.parentDir().ensureWritableDir());
        QVERIFY(layouts.writeFileContents("a plugin"));
        const FilePath imports = root.pathAppended(".qt/qml_imports/app_conf.cmake");
        QVERIFY(imports.parentDir().ensureWritableDir());
        QVERIFY(imports.writeFileContents(QString(
            "set(qml_import_scanner_imports_count 3)\n"
            "set(qml_import_scanner_import_0 \"NAME;QML;PATH;%1/qml/QML;TYPE;module;\")\n"
            "set(qml_import_scanner_import_1 \"NAME;QtQuick.Layouts;PATH;%1/qml/QtQuick/Layouts;"
            "PLUGIN;qquicklayoutsplugin;PLUGINISOPTIONAL;;TYPE;module;\")\n"
            "set(qml_import_scanner_import_2 \"NAME;QtQuick.Shapes;PATH;%1/qml/QtQuick/Shapes;"
            "PLUGIN;qmlshapesplugin;TYPE;module;\")\n").arg(root.path()).toUtf8()));
        QCOMPARE(qtPlugins(appSettings), FilePaths({platform, layouts}));
        QCOMPARE(qtPlugins(settings), FilePaths{platform});
    }

    void testQmlModules()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath appSettings = root.pathAppended("app-harmony-deployment-settings.json");
        QVERIFY(appSettings.writeFileContents("{}"));
        const Result<QList<QmlModule>> none = qmlModules(appSettings);
        if (!none)
            QFAIL(qPrintable(none.error()));
        QVERIFY(none->isEmpty());

        const FilePath layoutsPlugin
            = root.pathAppended("qt/QtQuick/Layouts/libqquicklayoutsplugin.so");
        QVERIFY(layoutsPlugin.parentDir().ensureWritableDir());
        QVERIFY(layoutsPlugin.writeFileContents("a plugin"));
        const FilePath imports = root.pathAppended(".qt/qml_imports/app_conf.cmake");
        QVERIFY(imports.parentDir().ensureWritableDir());
        QVERIFY(imports.writeFileContents(QString(
            "set(qml_import_scanner_import_0 \"NAME;QML;PATH;%1/qt/QML;RELATIVEPATH;QML;"
            "TYPE;module;\")\n"
            "set(qml_import_scanner_import_1 \"CLASSNAME;QtQuickLayoutsPlugin;COMPONENTS;"
            "%1/qt/QtQuick/Layouts/A.qml;%1/qt/QtQuick/Layouts/B.qml;LINKTARGET;"
            "Qt6::qquicklayoutsplugin;NAME;QtQuick.Layouts;PATH;%1/qt/QtQuick/Layouts;"
            "PLUGIN;qquicklayoutsplugin;PLUGINISOPTIONAL;;PREFER;:/qt-project.org/imports/"
            "QtQuick/Layouts/;RELATIVEPATH;QtQuick/Layouts;TYPE;module;VERSION;6.12;\")\n"
            "set(qml_import_scanner_import_2 \"NAME;Own.Module;PATH;%1/imported/Own/Module;"
            "RELATIVEPATH;Own/Module;TYPE;module;\")\n"
            "set(qml_import_scanner_import_3 \"NAME;Unplaced;PATH;%1/qt/Unplaced;"
            "PLUGIN;unplacedplugin;TYPE;module;\")\n"
            "set(qml_import_scanner_import_4 \"NAME;Optional;PATH;%1/qt/Optional;"
            "PLUGIN;optionalplugin;PLUGINISOPTIONAL;;RELATIVEPATH;Optional;TYPE;module;\")\n")
                .arg(root.path()).toUtf8()));

        const auto writeModule = [&root](const QString &relativePath, const QString &qmldir) {
            const FilePath module = root.pathAppended(relativePath);
            return module.ensureWritableDir()
                   && module.pathAppended("qmldir").writeFileContents(qmldir.toUtf8());
        };
        QVERIFY(writeModule("Own/Module", "module Own.Module\nplugin ownplugin\n"));
        QVERIFY(root.pathAppended("Own/Module/libownplugin.so").writeFileContents("a plugin"));
        QVERIFY(writeModule("Other", "module Other\noptional plugin missingplugin\n"));
        QVERIFY(writeModule("_deps/lib-src/Foo", "module Foo\nplugin fooplugin\n"));
        QVERIFY(writeModule("_deps/lib-build/Foo", "module Foo\n"));
        QVERIFY(writeModule("src/mylib", "module My.Lib\n"));
        QVERIFY(writeModule("a/b/c/d/e", "module Deep.Module\n"));
        QVERIFY(writeModule("NoModule", "plugin noplugin\n"));
        QVERIFY(writeModule("CMakeFiles/Hidden", "module Hidden\n"));
        QVERIFY(writeModule("app_autogen/Hidden", "module Hidden\n"));
        QVERIFY(writeModule("harmonyos-build-app/resfile/qml/Hidden", "module Hidden\n"));
        QVERIFY(writeModule("hap/resfile/qml/Hidden", "module Hidden\n"));
        QVERIFY(writeModule("tests/other/Own/Module", "module Own.Module\n"));
        QVERIFY(writeModule("tests/other", "module Other.Lib\n"));
        QVERIFY(root.pathAppended("tests/other/other-harmony-deployment-settings.json")
                    .writeFileContents("{}"));
        QVERIFY(appSettings.writeFileContents(
            QString(R"({ "harmonyos-build-directory": "%1" })")
                .arg(root.pathAppended("hap").path()).toUtf8()));

        QVERIFY(writeModule("sibling-hap/resfile/qml/Foo", "module Foo\nplugin foo\n"));
        QVERIFY(root.pathAppended("sibling-harmony-deployment-settings.json").writeFileContents(
            QString(R"({ "harmonyos-build-directory": "%1" })")
                .arg(root.pathAppended("sibling-hap").path()).toUtf8()));

        const Result<QList<QmlModule>> modules = qmlModules(appSettings);
        if (!modules)
            QFAIL(qPrintable(modules.error()));
        QMap<QString, QmlModule> byPath;
        for (const QmlModule &module : *modules)
            byPath.insert(module.relativePath, module);
        QCOMPARE(byPath.keys(),
                 QStringList({"Deep/Module", "Foo", "My/Lib", "Optional", "Other",
                              "Other/Lib", "Own/Module", "QML", "QtQuick/Layouts"}));
        QCOMPARE(byPath.value("Foo").directory, root.pathAppended("_deps/lib-build/Foo"));
        QVERIFY(byPath.value("Optional").plugin.isEmpty());
        QCOMPARE(byPath.value("My/Lib").directory, root.pathAppended("src/mylib"));
        QCOMPARE(byPath.value("QML").directory, root.pathAppended("qt/QML"));
        QVERIFY(byPath.value("QML").plugin.isEmpty());
        QCOMPARE(byPath.value("QtQuick/Layouts").plugin, layoutsPlugin);
        QVERIFY(byPath.value("Other").plugin.isEmpty());
        QCOMPARE(byPath.value("Own/Module").directory, root.pathAppended("Own/Module"));
        QCOMPARE(byPath.value("Own/Module").plugin,
                 root.pathAppended("Own/Module/libownplugin.so"));

        QVERIFY(writeModule("stale/Own/Module", "module Own.Module\n"));
        const Result<QList<QmlModule>> clash = qmlModules(appSettings);
        QVERIFY(!clash);
        QVERIFY(clash.error().contains(root.pathAppended("stale/Own/Module").toUserOutput()));
        QVERIFY(root.pathAppended("stale").removeRecursively());

        QVERIFY(root.pathAppended("My.qml").writeFileContents("Item {}"));
        QVERIFY(root.pathAppended("CMakeCache.txt").writeFileContents("CMAKE_HOME=/home"));
        QVERIFY(root.pathAppended("Own/Module/Own.qml").writeFileContents("Item {}"));
        QTemporaryDir stagingDir;
        QVERIFY(stagingDir.isValid());
        const FilePath staging = FilePath::fromString(stagingDir.path());
        const FilePath resources = staging.pathAppended("resfile/qml");
        const QmlModule atRoot{root, "At/Root", {}};
        QVERIFY(stageQmlModules(resources, {atRoot, byPath.value("Own/Module")}));
        QCOMPARE(resources.pathAppended("At/Root")
                     .dirEntries(FileFilter({}, DirFilterFlag::Files)).size(), 1);
        QVERIFY(resources.pathAppended("At/Root/My.qml").exists());
        QVERIFY(resources.pathAppended("Own/Module/qmldir").exists());
        QVERIFY(resources.pathAppended("Own/Module/Own.qml").exists());
        QVERIFY(!resources.pathAppended("Own/Module/libownplugin.so").exists());
        const Result<> escape = stageQmlModules(resources, {QmlModule{root, "../escape", {}}});
        QVERIFY(!escape);
        QVERIFY(escape.error().contains(root.toUserOutput()));
        QVERIFY(!staging.pathAppended("resfile/escape").exists());
        const Result<> link
            = root.pathAppended("My.qml").createSymLink(root.pathAppended("Linked.qml"));
        QVERIFY(link || HostOsInfo::isWindowsHost());
        if (link) {
            const Result<> linked = stageQmlModules(staging.pathAppended("linked/qml"), {atRoot});
            QVERIFY(!linked);
            QVERIFY(linked.error().contains("Linked.qml"));
        }

        QVERIFY(qmlModules(appSettings));
        QVERIFY(writeModule("Broken", "module Broken\nplugin brokenplugin\n"));
        const Result<QList<QmlModule>> missing = qmlModules(appSettings);
        QVERIFY(!missing);
        QVERIFY(missing.error().contains("libbrokenplugin.so"));
        QVERIFY(writeModule("Broken", "module Broken\nplugin ../../escape\n"));
        const Result<QList<QmlModule>> invalid = qmlModules(appSettings);
        QVERIFY(!invalid);
        QVERIFY(invalid.error().contains("../../escape"));
    }

    void testAddPermissionWithoutList()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath moduleJson = FilePath::fromString(dir.filePath("module.json5"));
        QVERIFY(moduleJson.writeFileContents(R"({ "module": { "name": "entry" } })"));

        QVERIFY(!addPermission(moduleJson, "ohos.permission.INTERNET"));
    }

    void testStagesPackageLibraries()
    {
        const QString waitLibrary = QLatin1String(Constants::HARMONYOS_WAIT_LIBRARY);
        const QByteArray waiting = elfNeeding(waitLibrary);
        if (waiting.isEmpty())
            QSKIP("Not an ELF platform.");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const PackageLayout layout(root.pathAppended("work"));
        const FilePath libraries = layout.architectureLibraries();
        QVERIFY(libraries.ensureWritableDir());
        QVERIFY(layout.contextInfo().parentDir().ensureWritableDir());
        QVERIFY(layout.contextInfo().writeFileContents("{}"));

        PackageStaging staging;
        staging.applicationLibrary = root.pathAppended("build/libapp.so");
        QVERIFY(staging.applicationLibrary.parentDir().ensureWritableDir());
        QVERIFY(staging.applicationLibrary.writeFileContents(waiting));
        staging.otherFiles = {root.pathAppended("build/libplugin.so")};
        QVERIFY(staging.otherFiles.first().writeFileContents("plugin"));
        staging.waitLibrary = root.pathAppended("built").pathAppended(waitLibrary);
        QVERIFY(staging.waitLibrary.parentDir().ensureWritableDir());
        QVERIFY(staging.waitLibrary.writeFileContents("wait"));
        QStringList others = ElfReader(staging.applicationLibrary).neededLibraries();
        QVERIFY(others.removeOne(waitLibrary));
        staging.provided = QSet<QString>(others.begin(), others.end());
        staging.debugServer = root.pathAppended("lldb-server");
        QVERIFY(staging.debugServer.writeFileContents("server"));

        const Result<LibraryWalk> walk = stagePackageLibraries(layout, staging);
        QVERIFY2(walk, qPrintable(walk ? QString() : walk.error()));
        QVERIFY(walk->missing.isEmpty());
        QVERIFY(walk->added.isEmpty());
        QCOMPARE(libraries.pathAppended(waitLibrary).fileContents().value_or(QByteArray()),
                 QByteArray("wait"));
        QCOMPARE(packagedDebugServer(layout).fileContents().value_or(QByteArray()),
                 QByteArray("server"));
        QCOMPARE(
            packagedDebugServerEntry(layout),
            "libs/arm64-v8a/" + QLatin1String(Constants::HARMONYOS_PACKAGED_DEBUG_SERVER));
        const QJsonObject info
            = QJsonDocument::fromJson(layout.contextInfo().fileContents().value_or(QByteArray()))
                  .object();
        QCOMPARE(Utils::sorted(info.keys()),
                 QStringList({"libapp.so", "libplugin.so", waitLibrary}));

        staging.waitLibrary.clear();
        const Result<LibraryWalk> unwaited = stagePackageLibraries(layout, staging);
        QVERIFY(!unwaited);
        QVERIFY(unwaited.error().contains(waitLibrary));

        staging.applicationLibrary = root.pathAppended("plain/libapp.so");
        QVERIFY(staging.applicationLibrary.parentDir().ensureWritableDir());
        QVERIFY(elfHostBinary().copyFile(staging.applicationLibrary));
        const QStringList needed = ElfReader(staging.applicationLibrary).neededLibraries();
        staging.provided = QSet<QString>(needed.begin(), needed.end());
        QVERIFY(libraries.pathAppended(waitLibrary).removeFile());
        QVERIFY(layout.contextInfo().writeFileContents("{}"));
        QVERIFY(stagePackageLibraries(layout, staging));
    }

    void testDebugServerSource()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath toolchain = FilePath::fromString(dir.path());
        const FilePath server = toolchain.pathAppended("bin/lldb-server");
        QVERIFY(debugServerSource(toolchain).isEmpty());
        QVERIFY(server.ensureWritableDir());
        QVERIFY(debugServerSource(toolchain).isEmpty());
        QVERIFY(server.removeRecursively());
        QVERIFY(server.writeFileContents("server"));
        QCOMPARE(debugServerSource(toolchain), server);
    }

    void testInstalledDebugProblem()
    {
        const FilePath server = FilePath::fromString("/toolchain/bin/lldb-server");
        const PackagedDebugPieces all{"com.example.app", true, true, true};
        QVERIFY(installedDebugProblem(server, all).isEmpty());
        QVERIFY(installedDebugProblem({}, all).contains("toolchain"));
        QVERIFY(installedDebugProblem(server, {}).contains("Deploy it again"));
        QVERIFY(installedDebugProblem(server, PackagedDebugPieces{"", true, true, true})
                    .contains("Deploy it again"));
        QVERIFY(installedDebugProblem(server, PackagedDebugPieces{"b", false, true, true})
                    .contains("Deploy it again"));
        QVERIFY(installedDebugProblem(server, PackagedDebugPieces{"b", true, false, true})
                    .contains("Deploy it again"));
        QVERIFY(installedDebugProblem(server, PackagedDebugPieces{"b", true, true, false})
                    .contains("libqtcwait.so"));
        QVERIFY(installedDebugProblem({}, {}).contains("toolchain"));
    }

    void testPackagedDebugPieces()
    {
        const QString waitLibrary = QLatin1String(Constants::HARMONYOS_WAIT_LIBRARY);
        const QByteArray waiting = elfNeeding(waitLibrary);
        if (waiting.isEmpty())
            QSKIP("Not an ELF platform.");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.path());
        const FilePath hap = root.pathAppended("app.hap");
        const FilePath toolchainServer = root.pathAppended("lldb-server");
        const PackageLayout layout(root.pathAppended("work"));
        const FilePath libraries = layout.architectureLibraries();
        const FilePath moduleJson = layout.resourceOutput().pathAppended("module.json");
        QVERIFY(libraries.ensureWritableDir());
        QVERIFY(moduleJson.parentDir().ensureWritableDir());
        QVERIFY(libraries.pathAppended("libapp.so").writeFileContents(waiting));
        QVERIFY(libraries.pathAppended(waitLibrary).writeFileContents("wait"));
        QVERIFY(packagedDebugServer(layout).writeFileContents("server"));
        QVERIFY(moduleJson.writeFileContents(R"({"module": {}})"));
        QVERIFY(!packagedDebugPieces(layout, "b", "libapp.so").debugServer);
        QVERIFY(declareExecutableBinary(moduleJson, packagedDebugServerEntry(layout)));

        const FilePath note = packageDebugInfo(hap);
        QVERIFY(!readPackagedDebugPieces(note));
        QVERIFY(writePackagedDebugPieces(note, packagedDebugPieces(layout, "b", "libapp.so")));
        QVERIFY(layout.work.removeRecursively());
        std::optional<PackagedDebugPieces> read = readPackagedDebugPieces(note);
        QVERIFY(read);
        QCOMPARE(read->bundleName, QString("b"));
        QVERIFY(read->debugServer);
        QVERIFY(read->waitLibrary);
        QVERIFY(read->applicationWaits);
        QVERIFY(installedDebugProblem(toolchainServer, read).isEmpty());

        QVERIFY(libraries.ensureWritableDir());
        QVERIFY(moduleJson.parentDir().ensureWritableDir());
        QVERIFY(moduleJson.writeFileContents(R"({"module": {}})"));
        QVERIFY(declareExecutableBinary(moduleJson, packagedDebugServerEntry(layout)));
        QVERIFY(elfHostBinary().copyFile(libraries.pathAppended("libapp.so")));
        QVERIFY(writePackagedDebugPieces(note, packagedDebugPieces(layout, "b", "libapp.so")));
        read = readPackagedDebugPieces(note);
        QVERIFY(read);
        QVERIFY(!read->debugServer);
        QVERIFY(!read->waitLibrary);
        QVERIFY(!read->applicationWaits);
        QVERIFY(installedDebugProblem(toolchainServer, read).contains("Deploy it again"));

        QVERIFY(note.writeFileContents("not a note"));
        QVERIFY(!readPackagedDebugPieces(note));
    }

    void testNotesInstalledPackage()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath hap = FilePath::fromString(dir.path()).pathAppended("app.hap");
        const PackagedDebugPieces first{"com.example.first", true, true, true};
        QVERIFY(writePackagedDebugPieces(packageDebugInfo(hap), first));
        const QByteArray firstInfo = packageDebugInfo(hap).fileContents().value_or(QByteArray());
        QVERIFY(!installedDebugPieces(hap));

        QVERIFY(noteInstalledPackage(hap, "run", firstInfo));
        QCOMPARE(installedRunNote(hap).fileContents().value_or(QByteArray()), QByteArray("run"));
        QCOMPARE(installedDebugPieces(hap).value_or(PackagedDebugPieces()).bundleName,
                 first.bundleName);

        const PackagedDebugPieces second{"com.example.second", false, true, true};
        QVERIFY(writePackagedDebugPieces(packageDebugInfo(hap), second));
        QCOMPARE(installedDebugPieces(hap).value_or(PackagedDebugPieces()).bundleName,
                 first.bundleName);

        QVERIFY(noteInstalledPackage(hap, {}, {}));
        QVERIFY(!installedRunNote(hap).exists());
        QVERIFY(!installedDebugPieces(hap));
    }

    void testLinkWaitLibrary()
    {
        const FilePath waitLibrary = FilePath::fromString("/wait/libqtcwait.so");
        const QByteArray flags = "-Wl,--no-as-needed /wait/libqtcwait.so -Wl,--as-needed";
        CMakeProjectManager::CMakeConfig config;
        linkWaitLibrary(config, waitLibrary, WaitLibraryLink::ExecutablesAndLibraries);
        QCOMPARE(config.valueOf("CMAKE_EXE_LINKER_FLAGS_DEBUG"), flags);
        QCOMPARE(config.valueOf("CMAKE_MODULE_LINKER_FLAGS_DEBUG"), flags);
        QCOMPARE(config.valueOf("CMAKE_SHARED_LINKER_FLAGS_DEBUG"), flags);

        CMakeProjectManager::CMakeConfig libraries;
        linkWaitLibrary(libraries, waitLibrary, WaitLibraryLink::LibrariesOnly);
        QVERIFY(libraries.valueOf("CMAKE_EXE_LINKER_FLAGS_DEBUG").isEmpty());
        QCOMPARE(libraries.valueOf("CMAKE_MODULE_LINKER_FLAGS_DEBUG"), flags);
        QCOMPARE(libraries.valueOf("CMAKE_SHARED_LINKER_FLAGS_DEBUG"), flags);

        CMakeProjectManager::CMakeConfig untouched;
        linkWaitLibrary(untouched, {}, WaitLibraryLink::ExecutablesAndLibraries);
        QVERIFY(untouched.isEmpty());
    }

    void testDeviceToolchainPackage()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const FilePath root = FilePath::fromString(dir.filePath("sdk"));
        const FilePath tree = FilePath::fromString(dir.filePath("tree"));
        QVERIFY(writeFakeDeviceSdk(root, Elf_EM_AARCH64));

        const Result<FilePath> package = Sdk::deviceToolchainPackage(root, tree);
        if (!package)
            QFAIL(qPrintable(package.error()));
        QCOMPARE(*package, tree);

        // The layout clang and CMake expect of an installation, relative to the one
        // directory a native package may execute from.
        const QStringList expected = {
            "bin/clang", "bin/clang++", "bin/ld.lld", "bin/llvm-ar", "bin/llvm-ranlib",
            "bin/llvm-strip", "bin/cmake", "bin/ninja",
            "lib/libxml2.so.16", "lib/libc++_shared.so",
            "lib/aarch64-linux-ohos/libc++_shared.so",
            "lib/clang/15.0.4/include/stddef.h",
            "lib/clang/15.0.4/lib/aarch64-linux-ohos/libclang_rt.builtins.a",
            "lib/clang/15.0.4/lib/aarch64-linux-ohos/clang_rt.crtbegin.o",
            "lib/clang/15.0.4/lib/aarch64-linux-ohos/clang_rt.crtend.o",
            "include/libcxx-ohos/vector",
            "share/cmake-3.28/Modules/CMakeDetermineSystem.cmake",
            "sysroot/usr/lib/libc.so",
            "build/cmake/ohos.toolchain.cmake", "build/cmake/sdk_native_platforms.cmake",
            "oh-uni-package.json",
        };
        for (const QString &file : expected)
            QVERIFY2(tree.pathAppended(file).exists(), qPrintable(file));
        // In the application's context the files belong to someone else, and only what
        // everyone may execute can be run at all. On Windows Qt goes by the suffix instead.
        if (!HostOsInfo::isWindowsHost()) {
            QVERIFY(tree.pathAppended("bin/clang").isExecutableFile());
            QVERIFY(tree.pathAppended("lib/libc++_shared.so").isExecutableFile());
        }
        // The sanitizer runtimes are 40 MB nobody asked for.
        QVERIFY(!tree.pathAppended("lib/clang/15.0.4/lib/aarch64-linux-ohos/"
                                   "libclang_rt.asan.so").exists());

        const QString chainload = text(tree.pathAppended("build/cmake/ohos.toolchain.cmake"));
        QVERIFY(chainload.contains("set(TOOLCHAIN_ROOT_PATH \"${OHOS_SDK_NATIVE}\")"));
        QVERIFY(chainload.contains("set(TOOLCHAIN_BIN_PATH  \"${OHOS_SDK_NATIVE}/bin\")"));
        QVERIFY(chainload.contains("OHOS_ARCH"));

        // The same SDK is not laid out a second time.
        const FilePath marker = tree.pathAppended("bin/marker");
        QVERIFY(marker.writeFileContents("x").has_value());
        QVERIFY(Sdk::deviceToolchainPackage(root, tree).has_value());
        QVERIFY(marker.exists());

        // Another SDK version is another toolchain.
        QVERIFY(root.pathAppended("native/oh-uni-package.json")
                    .writeFileContents("{\"version\": \"2.0\"}").has_value());
        QVERIFY(Sdk::deviceToolchainPackage(root, tree).has_value());
        QVERIFY(!marker.exists());

        // The SDK for this host is published under an arm64 name as well, and its
        // compiler does not run on a device.
        const FilePath host = FilePath::fromString(dir.filePath("host"));
        QVERIFY(writeFakeDeviceSdk(host, Elf_EM_X86_64));
        const Result<FilePath> wrong
            = Sdk::deviceToolchainPackage(host, FilePath::fromString(dir.filePath("wrong")));
        QVERIFY(!wrong);
        QVERIFY(wrong.error().contains("native-ohos-x64"));

        // What is missing is named rather than left out of the package.
        const FilePath cmake = root.pathAppended("native/build-tools/cmake/bin/cmake");
        QVERIFY(cmake.removeFile().has_value());
        const Result<FilePath> incomplete
            = Sdk::deviceToolchainPackage(root, FilePath::fromString(dir.filePath("partial")));
        QVERIFY(!incomplete);
        QVERIFY2(incomplete.error().contains(cmake.fileName()),
                 qPrintable(incomplete.error()));

        // So is a compiler that is not there, which is not one built for the wrong host.
        const FilePath clang = root.pathAppended("native/llvm/bin/clang");
        QVERIFY(clang.removeFile().has_value());
        const Result<FilePath> compilerless
            = Sdk::deviceToolchainPackage(root, FilePath::fromString(dir.filePath("bare")));
        QVERIFY(!compilerless);
        QVERIFY2(compilerless.error().contains(clang.toUserOutput()),
                 qPrintable(compilerless.error()));
    }

private:
    // An SDK in the shape deviceToolchainPackage() takes apart. The compiler is an ELF
    // header and nothing else: what is read of it is the machine it runs on.
    static bool writeFakeDeviceSdk(const FilePath &root, quint16 machine)
    {
        QByteArray elf(64, '\0');
        elf.replace(0, 4, "\177" "ELF");
        elf[4] = 2;   // 64 bit
        elf[5] = 1;   // little endian
        elf[6] = 1;   // header version
        elf[16] = 3;  // shared object
        elf[18] = char(machine & 0xff);
        elf[19] = char(machine >> 8);
        elf[20] = 1;  // object version
        elf[52] = 64; // e_ehsize
        elf[54] = 56; // e_phentsize
        elf[58] = 64; // e_shentsize

        const QByteArray chainload =
            "set(OHOS_ARCH \"arm64-v8a\")\n"
            "set(TOOLCHAIN_ROOT_PATH \"${OHOS_SDK_NATIVE}/llvm\")\n"
            "set(TOOLCHAIN_BIN_PATH  \"${OHOS_SDK_NATIVE}/llvm/bin\")\n";
        const QString runtime = "llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/";
        const QList<QPair<QString, QByteArray>> files = {
            {"oh-uni-package.json", "{\"version\": \"1.0\"}"},
            {"sysroot/usr/lib/libc.so", "sysroot"},
            {"llvm/bin/clang", elf},
            {"llvm/bin/ld.lld", elf},
            {"llvm/bin/llvm-ar", elf},
            {"llvm/bin/llvm-ranlib", elf},
            {"llvm/bin/llvm-strip", elf},
            {"llvm/lib/libxml2.so.16", "xml"},
            {"llvm/lib/aarch64-linux-ohos/libc++_shared.so", "c++"},
            {"llvm/lib/clang/15.0.4/include/stddef.h", "typedef int size_t;"},
            {runtime + "libclang_rt.builtins.a", "builtins"},
            {runtime + "clang_rt.crtbegin.o", "crtbegin"},
            {runtime + "clang_rt.crtend.o", "crtend"},
            {runtime + "libclang_rt.asan.so", "asan"},
            {"llvm/include/libcxx-ohos/vector", "template<class T> class vector;"},
            {"build-tools/cmake/bin/cmake", elf},
            {"build-tools/cmake/bin/ninja", elf},
            {"build-tools/cmake/share/cmake-3.28/Modules/CMakeDetermineSystem.cmake", "sys"},
            {"build/cmake/ohos.toolchain.cmake", chainload},
            {"build/cmake/sdk_native_platforms.cmake", "platforms"},
        };
        for (const QPair<QString, QByteArray> &file : files) {
            const FilePath path = root.pathAppended("native").pathAppended(file.first);
            if (!path.parentDir().ensureWritableDir() || !path.writeFileContents(file.second))
                return false;
        }
        return true;
    }

    static FilePath elfHostBinary()
    {
        const FilePath self = FilePath::fromString(QCoreApplication::applicationFilePath());
        const Result<QByteArray> magic = self.fileContents(4);
        if (!magic || *magic != QByteArray("\x7f" "ELF"))
            return {};
        return self;
    }

    // This program, needing \a name in place of one of its own dependencies.
    static QByteArray elfNeeding(const QString &name)
    {
        const FilePath self = elfHostBinary();
        if (self.isEmpty())
            return {};
        const QByteArray contents = self.fileContents().value_or(QByteArray());
        for (const QString &needed : ElfReader(self).neededLibraries()) {
            const QByteArray from = needed.toUtf8() + '\0';
            if (from.size() <= name.size())
                continue;
            QByteArray to = name.toUtf8();
            to.resize(from.size(), '\0');
            QByteArray renamed = contents;
            return renamed.replace(from, to);
        }
        return {};
    }

    static QByteArray manifest()
    {
        return R"({
  "module": {
    "name": "entry",
    "type": "entry",
    "mainElement": "QAbility",
    "requestPermissions": [
        {
            "name": "ohos.permission.STORE_PERSISTENT_DATA"
        },
        {
            "name": "ohos.permission.FILE_ACCESS_PERSIST"
        }
    ]
  }
})";
    }

    // As the Qt for HarmonyOS template generates it, down to the skill the launcher needs.
    static QByteArray abilityManifest()
    {
        return R"({
  "module": {
    "name": "entry",
    "mainElement": "QAbility",
    "abilities": [
      {
        "name": "QAbility",
        "exported": true,
        "skills": [
          {
            "entities": ["entity.system.home"],
            "actions": ["action.system.home"]
          }
        ]
      }
    ],
    "requestPermissions": [
        {
            "name": "ohos.permission.STORE_PERSISTENT_DATA"
        }
    ]
  }
})";
    }

    static QString text(const FilePath &path)
    {
        const Result<QByteArray> contents = path.fileContents();
        return contents ? QString::fromUtf8(*contents) : QString();
    }
};

QObject *createHarmonyOsManifestTest()
{
    return new HarmonyOsManifestTest;
}

#endif // WITH_TESTS

} // namespace HarmonyOs::Internal

#ifdef WITH_TESTS
#include "harmonyosdeploystep.moc"
#endif
