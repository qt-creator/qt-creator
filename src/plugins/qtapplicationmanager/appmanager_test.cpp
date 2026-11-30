// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanager_test.h"

#include "appmanagerconstants.h"
#include "appmanagermanifest.h"
#include "appmanagermanifestcache.h"
#include "appmanagertr.h"
#include "appmanagerutilities.h"

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/devicesupport/sshparameters.h>
#include <projectexplorer/taskhub.h>

#include <remote/linuxdevice.h>
#include <remote/remotelinux_constants.h>

#include <utils/filepath.h>
#include <utils/globalfilechangeblocker.h>

#include <QSaveFile>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace ProjectExplorer;

namespace AppManager::Internal {

static QByteArray package(const QByteArray &applications, const QByteArray &version = "1")
{
    return "formatVersion: " + version + "\nformatType: am-package\n---\n" + applications;
}

static const QByteArray validApp1 = "  - id: app1\n    code: main.qml\n    runtime: qml\n";
static const QByteArray validApp3 = "  - id: app3\n    code: main.qml\n    runtime: qml\n";

class ManifestTest final : public QObject
{
    Q_OBJECT

private slots:
    void testParse_data();
    void testParse();
};

void ManifestTest::testParse_data()
{
    QTest::addColumn<QByteArray>("yaml");
    QTest::addColumn<QStringList>("ids");
    QTest::addColumn<QString>("types"); // E = error, W = warning
    QTest::addColumn<QString>("firstMessage");
    QTest::addColumn<int>("firstLine");

    QTest::newRow("valid package")
        << package("applications:\n" + validApp1
                   + "  - id: app2\n    code: main.qml\n    runtime: native\n" + validApp3)
        << QStringList{"app1", "app2", "app3"} << QString() << QString() << -1;
    QTest::newRow("empty file")
        << QByteArray() << QStringList() << "E" << "exactly two YAML documents" << -1;
    QTest::newRow("header only")
        << QByteArray("formatVersion: 1\nformatType: am-package\n") << QStringList() << "E"
        << "exactly two YAML documents" << -1;
    QTest::newRow("three documents")
        << QByteArray("formatType: am-package\n---\na: b\n---\nc: d\n") << QStringList() << "E"
        << "contains 3" << -1;
    QTest::newRow("header without formatType")
        << QByteArray("formatVersion: 1\n---\napplications: []\n") << QStringList() << "E"
        << "no \"formatType\"" << 1;
    QTest::newRow("unknown formatType")
        << QByteArray("formatVersion: 1\nformatType: am-configuration\n---\na: b\n")
        << QStringList() << "E" << "am-configuration" << 2;
    QTest::newRow("application without runtime")
        << package("applications:\n  - id: app1\n    code: main.qml\n") << QStringList() << "E"
        << "\"runtime\"" << 5;
    QTest::newRow("second application without code")
        << package("applications:\n" + validApp1 + "  - id: app2\n    runtime: qml\n" + validApp3)
        << QStringList{"app1", "app3"} << "E" << "\"app2\" has no \"code\"" << 8;
    QTest::newRow("placeholder in the id")
        << package("applications:\n  - id: app%1\n    runtime: qml\n") << QStringList() << "E"
        << "\"app%1\" has no \"code\"" << 5;
    QTest::newRow("no applications key")
        << package("something: else\n") << QStringList() << "W" << "no applications" << 4;
    QTest::newRow("applications is not a list")
        << package("applications: nope\n") << QStringList() << "W" << "no applications" << 4;
    QTest::newRow("applications is empty")
        << package("applications: []\n") << QStringList() << "W" << "no applications" << 4;
    QTest::newRow("body is a scalar")
        << package("just text\n") << QStringList() << "E" << "must be a mapping" << 4;
    QTest::newRow("tab indentation")
        << package("applications:\n  - id: app1\n    code: main.qml\n\truntime: qml\n")
        << QStringList() << "E" << QString() << 7;
    QTest::newRow("unclosed quote")
        << package("applications:\n  - id: \"app1\n    code: main.qml\n    runtime: qml\n")
        << QStringList() << "EE" << "has no \"code\"" << 5;
    QTest::newRow("runtime is a list")
        << package("applications:\n  - id: app1\n    code: main.qml\n    runtime: [qml, native]\n")
        << QStringList() << "E" << "\"runtime\"" << 5;
    QTest::newRow("numeric id")
        << package("applications:\n  - id: 42\n    code: main.qml\n    runtime: qml\n")
        << QStringList{"42"} << QString() << QString() << -1;
    QTest::newRow("same id twice")
        << package("applications:\n" + validApp1 + validApp1)
        << QStringList{"app1"} << "W" << "declared more than once" << 8;
    QTest::newRow("legacy application")
        << QByteArray("formatVersion: 1\nformatType: am-application\n---\nid: legacy\n"
                      "code: main.qml\nruntime: qml\n")
        << QStringList{"legacy"} << QString() << QString() << -1;
    QTest::newRow("unsupported formatVersion")
        << package("applications:\n" + validApp1, "99") << QStringList{"app1"} << "W"
        << "formatVersion \"99\"" << 1;
}

void ManifestTest::testParse()
{
    QFETCH(QByteArray, yaml);
    QFETCH(QStringList, ids);
    QFETCH(QString, types);
    QFETCH(QString, firstMessage);
    QFETCH(int, firstLine);

    const ManifestParseResult result = parseManifest(yaml);

    QStringList actualIds;
    for (const ManifestApplication &application : result.applications)
        actualIds << application.id;
    QString actualTypes;
    for (const ManifestIssue &issue : result.issues)
        actualTypes += issue.type == Task::Error ? 'E' : 'W';

    QCOMPARE(actualIds, ids);
    QCOMPARE(actualTypes, types);
    if (types.isEmpty())
        return;
    QVERIFY(result.issues.first().message.contains(firstMessage));
    QCOMPARE(result.issues.first().line, firstLine);
}

class ManifestCacheTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testFixingManifest();
    void testManifestLeavesPackageTargets();
    void testSharedManifest();
    void testInvalidate();
    void testInvalidateOfSeveralKeys();
    void testClearedTasks();
    void testErrorFor();
    void testIssuesOfSeveralConfigurations();

private:
    bool m_blockWhileInactive = true;
};

static QVariantMap packageTarget(const Utils::FilePath &manifest)
{
    return {{"manifestFilePath", QVariant::fromValue(manifest)},
            {"cmakeTarget", "target"},
            {"packageFilePath", QVariant::fromValue(manifest.parentDir() / "app.ampkg")},
            {"isBuiltinPackage", false}};
}

static const QByteArray brokenApp = "  - id: app1\n    code: main.qml\n";

static bool replaceFile(const Utils::FilePath &file, const QByteArray &contents)
{
    // Saves like most editors do: the new file is renamed over the old one.
    QSaveFile saveFile(file.toFSPathString());
    return saveFile.open(QIODevice::WriteOnly) && saveFile.write(contents) == contents.size()
           && saveFile.commit();
}

void ManifestCacheTest::initTestCase()
{
    // The watcher holds back its signals while the application is inactive.
    m_blockWhileInactive = Utils::GlobalFileChangeBlocker::instance()->isBlockingWhileAppIsInactive();
    Utils::GlobalFileChangeBlocker::instance()->setBlockingWhileAppIsInactive(false);
}

void ManifestCacheTest::cleanupTestCase()
{
    Utils::GlobalFileChangeBlocker::instance()->setBlockingWhileAppIsInactive(m_blockWhileInactive);
}

void ManifestCacheTest::testFixingManifest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath manifest = Utils::FilePath::fromString(dir.filePath("info.yaml"));
    QVERIFY(manifest.writeFileContents(package("applications:\n" + brokenApp)));

    QObject key;
    const QVariantList targets{packageTarget(manifest)};
    ManifestCache *cache = ManifestCache::instance();
    QVERIFY(cache->targetsFor(&key, targets).isEmpty());
    QCOMPARE(cache->reportedIssues(manifest).size(), 1);

    QVERIFY(replaceFile(manifest, package("applications:\n" + validApp1)));
    QTRY_COMPARE(cache->targetsFor(&key, targets).size(), 1);
    QVERIFY(cache->reportedIssues(manifest).isEmpty());

    // The watch has to survive the replacement.
    QVERIFY(replaceFile(manifest, package("applications:\n" + brokenApp)));
    QTRY_VERIFY(cache->targetsFor(&key, targets).isEmpty());
    QCOMPARE(cache->reportedIssues(manifest).size(), 1);
}

void ManifestCacheTest::testManifestLeavesPackageTargets()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath broken = Utils::FilePath::fromString(dir.filePath("broken.yaml"));
    const Utils::FilePath valid = Utils::FilePath::fromString(dir.filePath("valid.yaml"));
    QVERIFY(broken.writeFileContents(package("applications:\n" + brokenApp)));
    QVERIFY(valid.writeFileContents(package("applications:\n" + validApp1)));

    QObject key;
    ManifestCache *cache = ManifestCache::instance();
    cache->targetsFor(&key, {packageTarget(broken), packageTarget(valid)});
    QCOMPARE(cache->reportedIssues(broken).size(), 1);

    QCOMPARE(cache->targetsFor(&key, {packageTarget(valid)}).size(), 1);
    QVERIFY(cache->reportedIssues(broken).isEmpty());
}

void ManifestCacheTest::testSharedManifest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath manifest = Utils::FilePath::fromString(dir.filePath("info.yaml"));
    QVERIFY(manifest.writeFileContents(package("applications:\n" + brokenApp)));

    const QVariantList targets{packageTarget(manifest)};
    ManifestCache *cache = ManifestCache::instance();
    auto first = std::make_unique<QObject>();
    auto second = std::make_unique<QObject>();
    cache->targetsFor(first.get(), targets);
    cache->targetsFor(second.get(), targets);
    QCOMPARE(cache->reportedIssues(manifest).size(), 1);

    first.reset();
    QCOMPARE(cache->reportedIssues(manifest).size(), 1);

    second.reset();
    QVERIFY(cache->reportedIssues(manifest).isEmpty());
}

void ManifestCacheTest::testInvalidate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath manifest = Utils::FilePath::fromString(dir.filePath("info.yaml"));
    QVERIFY(manifest.writeFileContents(package("applications:\n" + validApp1)));

    QObject key;
    const QVariantList targets{packageTarget(manifest)};
    ManifestCache *cache = ManifestCache::instance();
    QCOMPARE(cache->targetsFor(&key, targets).value(0).buildKey, QString("app1"));

    // No file change is reported, as on a device path. Without the event loop the
    // watcher cannot report one either.
    QVERIFY(manifest.writeFileContents(package("applications:\n" + validApp3)));
    QCOMPARE(cache->targetsFor(&key, targets).value(0).buildKey, QString("app1"));
    cache->invalidate(&key);
    QCOMPARE(cache->targetsFor(&key, targets).value(0).buildKey, QString("app3"));
}

void ManifestCacheTest::testInvalidateOfSeveralKeys()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath manifest = Utils::FilePath::fromString(dir.filePath("info.yaml"));
    QVERIFY(manifest.writeFileContents(package("applications:\n" + brokenApp)));

    QObject first;
    QObject second;
    const QVariantList targets{packageTarget(manifest)};
    ManifestCache *cache = ManifestCache::instance();
    cache->targetsFor(&first, targets);
    cache->targetsFor(&second, targets);
    QCOMPARE(cache->reportedIssues(manifest).size(), 1);

    // The other entry must not keep the old error alive, whatever the order of the entries.
    QVERIFY(manifest.writeFileContents(package("applications:\n" + validApp1)));
    cache->invalidate(&first);
    QCOMPARE(cache->targetsFor(&first, targets).size(), 1);
    QVERIFY(cache->reportedIssues(manifest).isEmpty());
    QCOMPARE(cache->targetsFor(&second, targets).size(), 1);
}

void ManifestCacheTest::testClearedTasks()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath manifest = Utils::FilePath::fromString(dir.filePath("info.yaml"));
    QVERIFY(manifest.writeFileContents(package("applications:\n" + brokenApp)));

    int added = 0;
    const QMetaObject::Connection connection
        = connect(&ProjectExplorer::taskHub(), &ProjectExplorer::TaskHub::taskAdded, this,
                  [&added, &manifest](const ProjectExplorer::Task &task) {
            if (task.file() == manifest)
                ++added;
        });

    QObject key;
    const QVariantList targets{packageTarget(manifest)};
    ManifestCache *cache = ManifestCache::instance();
    cache->targetsFor(&key, targets);
    QCOMPARE(added, 1);

    // The user cleared the Issues pane, and the next parse finds the same problem.
    ProjectExplorer::TaskHub::clearTasks();
    cache->invalidate(&key);
    cache->targetsFor(&key, targets);
    QCOMPARE(added, 2);

    disconnect(connection);
}

void ManifestCacheTest::testErrorFor()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath first = Utils::FilePath::fromString(dir.filePath("first.yaml"));
    const Utils::FilePath second = Utils::FilePath::fromString(dir.filePath("second.yaml"));
    QVERIFY(first.writeFileContents(package("applications:\n" + validApp1)));
    QVERIFY(second.writeFileContents(package("applications:\n" + validApp3)));

    QObject key;
    const QVariantList targets{packageTarget(first), packageTarget(second)};
    ManifestCache *cache = ManifestCache::instance();
    QCOMPARE(cache->targetsFor(&key, targets).size(), 2);
    QVERIFY(cache->errorFor(&key, "app1").isEmpty());

    // The broken manifest declares nothing anymore, but the error belongs to its application.
    QVERIFY(first.writeFileContents(package("applications:\n" + brokenApp)));
    cache->invalidate(&key);
    QCOMPARE(cache->targetsFor(&key, targets).size(), 1);
    QVERIFY(cache->errorFor(&key, "app1").contains("first.yaml"));
    QVERIFY(cache->errorFor(&key, "app3").isEmpty());
    // An unknown application may have been in the manifest that does not parse.
    QVERIFY(cache->errorFor(&key, "unknown").contains("first.yaml"));

    // Once the manifest is valid and no longer declares the application, nothing is left to report.
    QVERIFY(first.writeFileContents(package("applications:\n  - id: other\n    code: a\n"
                                            "    runtime: qml\n")));
    cache->invalidate(&key);
    QCOMPARE(cache->targetsFor(&key, targets).size(), 2);
    QVERIFY(cache->errorFor(&key, "app1").isEmpty());

    // A manifest that still declares applications does not explain a missing one.
    QVERIFY(first.writeFileContents(package("applications:\n  - id: other\n    code: a\n"
                                            "    runtime: qml\n" + brokenApp)));
    cache->invalidate(&key);
    QCOMPARE(cache->targetsFor(&key, targets).size(), 2);
    QVERIFY(cache->errorFor(&key, "app1").isEmpty());

    // A manifest that is broken from the start has no history to look up.
    QVERIFY(first.writeFileContents(package("applications:\n" + brokenApp)));
    cache->invalidate(&key);
    QObject fresh;
    QCOMPARE(cache->targetsFor(&fresh, targets).size(), 1);
    QVERIFY(cache->errorFor(&fresh, "app1").contains("first.yaml"));
}

void ManifestCacheTest::testIssuesOfSeveralConfigurations()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath first = Utils::FilePath::fromString(dir.filePath("first.yaml"));
    const Utils::FilePath second = Utils::FilePath::fromString(dir.filePath("second.yaml"));
    const QByteArray manifest = package("applications:\n" + validApp1);
    QVERIFY(first.writeFileContents(manifest));
    QVERIFY(second.writeFileContents(manifest));

    const QVariantList both{packageTarget(first), packageTarget(second)};
    const QVariantList onlySecond{packageTarget(second)};

    // The order of the entries in the cache must not decide what is reported.
    QObject withDuplicate;
    std::vector<std::unique_ptr<QObject>> withoutDuplicate;
    ManifestCache *cache = ManifestCache::instance();
    cache->targetsFor(&withDuplicate, both);
    for (int i = 0; i < 30; ++i) {
        withoutDuplicate.push_back(std::make_unique<QObject>());
        cache->targetsFor(withoutDuplicate.back().get(), onlySecond);
    }
    QCOMPARE(cache->reportedIssues(second).size(), 1);
    QVERIFY(cache->reportedIssues(first).isEmpty());

    cache->targetsFor(&withDuplicate, onlySecond);
    QVERIFY(cache->reportedIssues(second).isEmpty());

    cache->targetsFor(&withDuplicate, both);
    QCOMPARE(cache->reportedIssues(second).size(), 1);

    withoutDuplicate.clear();
    QCOMPARE(cache->reportedIssues(second).size(), 1);
}

class StepTest final : public QObject
{
    Q_OBJECT

private slots:
    void testInstallFailureMessage_data();
    void testInstallFailureMessage();

    void testCheckInstallInput_data();
    void testCheckInstallInput();
    void testCheckPackageFile();

    void testCheckUploadInput_data();
    void testCheckUploadInput();

    void testMissingDeviceSteps_data();
    void testMissingDeviceSteps();

    void testCheckRunDevice_data();
    void testCheckRunDevice();

    void testOnDevice();
    void testGetToolFilePath();
};

void StepTest::testInstallFailureMessage_data()
{
    QTest::addColumn<QString>("stdErr");
    QTest::addColumn<QString>("expected");

    const QString exitCodeText = "Installing the package failed with exit code 10.";
    QTest::newRow("one error line")
        << "ERROR: Could not resolve the instance-id\n"
        << "Installing the package failed: Could not resolve the instance-id";
    QTest::newRow("error line in the middle")
        << "warning: x\nERROR: the reason\nsomething else\n"
        << "Installing the package failed: the reason";
    QTest::newRow("two error lines")
        << "ERROR: first\nERROR: second\n" << "Installing the package failed: first";
    QTest::newRow("no error line") << "just text\n" << exitCodeText;
    QTest::newRow("empty") << QString() << exitCodeText;
    QTest::newRow("crlf")
        << "ERROR: the reason\r\nmore\r\n" << "Installing the package failed: the reason";
}

void StepTest::testInstallFailureMessage()
{
    QFETCH(QString, stdErr);
    QFETCH(QString, expected);

    QCOMPARE(installFailureMessage(stdErr, 10), expected);
}

void StepTest::testCheckInstallInput_data()
{
    QTest::addColumn<bool>("hasPackage");
    QTest::addColumn<bool>("hasController");
    QTest::addColumn<bool>("hasDevice");
    QTest::addColumn<QString>("error"); // substring, empty when the check passes

    QTest::newRow("all fine") << true << true << true << QString();
    QTest::newRow("no device") << true << true << false << "No run device";
    QTest::newRow("no controller") << true << false << true << "No controller";
    QTest::newRow("no package") << false << true << true << "No package file";
}

void StepTest::testCheckInstallInput()
{
    QFETCH(bool, hasPackage);
    QFETCH(bool, hasController);
    QFETCH(bool, hasDevice);
    QFETCH(QString, error);

    const Utils::FilePath directory = Utils::FilePath::fromString("/some/dir");
    const Utils::Result<> result = checkInstallInput(hasPackage ? directory / "app.ampkg"
                                                                : Utils::FilePath(),
                                                     hasController ? directory / "ctl"
                                                                   : Utils::FilePath(),
                                                     hasDevice);
    if (error.isEmpty()) {
        QVERIFY(result);
    } else {
        QVERIFY(!result);
        QVERIFY2(result.error().contains(error), qPrintable(result.error()));
    }
}

void StepTest::testCheckPackageFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Utils::FilePath package = Utils::FilePath::fromString(dir.path()) / "app.ampkg";

    const Utils::Result<> missing = checkPackageFile(package);
    QVERIFY(!missing);
    QVERIFY(missing.error().contains("does not exist"));
    QVERIFY(!checkPackageFile(Utils::FilePath()));

    QVERIFY(package.writeFileContents("x"));
    QVERIFY(checkPackageFile(package));
}

void StepTest::testCheckUploadInput_data()
{
    QTest::addColumn<bool>("validTarget");
    QTest::addColumn<bool>("hasDevice");
    QTest::addColumn<bool>("hasSource");
    QTest::addColumn<QString>("error"); // substring, empty when the check passes

    QTest::newRow("all fine") << true << true << true << QString();
    QTest::newRow("invalid target information")
        << false << true << true << "missing or invalid";
    QTest::newRow("no device") << true << false << true << "No run device";
    QTest::newRow("no package") << true << true << false << "No package file";
}

void StepTest::testCheckUploadInput()
{
    QFETCH(bool, validTarget);
    QFETCH(bool, hasDevice);
    QFETCH(bool, hasSource);
    QFETCH(QString, error);

    const Utils::Result<> result = checkUploadInput(
        validTarget, hasDevice,
        hasSource ? Utils::FilePath::fromString("/some/dir/app.ampkg") : Utils::FilePath());
    if (error.isEmpty()) {
        QVERIFY(result);
    } else {
        QVERIFY(!result);
        QVERIFY2(result.error().contains(error), qPrintable(result.error()));
    }
}

static IDevice::Ptr remoteDevice(IDevice::DeviceState state)
{
    const Remote::LinuxDevice::Ptr device = Remote::LinuxDevice::create();
    device->setupId(IDevice::ManuallyAdded);
    device->setDisplayName("Test device");
    device->setDeviceState(state);
    return device;
}

void StepTest::testMissingDeviceSteps_data()
{
    QTest::addColumn<bool>("remote");
    QTest::addColumn<QList<Utils::Id>>("present");
    QTest::addColumn<QList<Utils::Id>>("expected");

    const Utils::Id C = Remote::Constants::ConnectStepId;
    const Utils::Id P = Constants::CMAKE_PACKAGE_STEP_ID;
    const Utils::Id U = Constants::DEPLOY_PACKAGE_STEP_ID;
    const Utils::Id I = Constants::INSTALL_PACKAGE_STEP_ID;

    QTest::newRow("desktop") << false << QList<Utils::Id>{P, I} << QList<Utils::Id>{P, I};
    QTest::newRow("remote, connect and upload missing")
        << true << QList<Utils::Id>{P, I} << QList<Utils::Id>{C, P, U, I};
    QTest::newRow("remote, complete")
        << true << QList<Utils::Id>{C, P, U, I} << QList<Utils::Id>{C, P, U, I};
    QTest::newRow("remote, connect missing")
        << true << QList<Utils::Id>{P, U, I} << QList<Utils::Id>{C, P, U, I};
    QTest::newRow("remote, upload missing")
        << true << QList<Utils::Id>{C, P, I} << QList<Utils::Id>{C, P, U, I};
    QTest::newRow("remote, no install step") << true << QList<Utils::Id>{P} << QList<Utils::Id>{C, P};
    QTest::newRow("remote, connect in the wrong place")
        << true << QList<Utils::Id>{P, I, C} << QList<Utils::Id>{P, U, I, C};
    QTest::newRow("remote, empty") << true << QList<Utils::Id>() << QList<Utils::Id>{C};
}

void StepTest::testMissingDeviceSteps()
{
    QFETCH(bool, remote);
    QFETCH(QList<Utils::Id>, present);
    QFETCH(QList<Utils::Id>, expected);

    QList<Utils::Id> steps = present;
    for (const StepInsertion &insertion : missingDeviceSteps(present, remote))
        steps.insert(insertion.index, insertion.id);
    QCOMPARE(steps, expected);
}

void StepTest::testCheckRunDevice_data()
{
    QTest::addColumn<IDevice::ConstPtr>("device");
    QTest::addColumn<bool>("ok");

    QTest::newRow("null") << IDevice::ConstPtr() << false;
    QTest::newRow("desktop") << DeviceManager::defaultDesktopDevice() << true;
    QTest::newRow("unknown") << IDevice::ConstPtr(remoteDevice(IDevice::DeviceStateUnknown))
                             << false;
    QTest::newRow("disconnected")
        << IDevice::ConstPtr(remoteDevice(IDevice::DeviceDisconnected)) << false;
    QTest::newRow("connected") << IDevice::ConstPtr(remoteDevice(IDevice::DeviceConnected))
                               << true;
    QTest::newRow("ready") << IDevice::ConstPtr(remoteDevice(IDevice::DeviceReadyToUse)) << true;
}

void StepTest::testCheckRunDevice()
{
    QFETCH(IDevice::ConstPtr, device);
    QFETCH(bool, ok);

    const Utils::Result<> result = checkRunDevice(device);
    QCOMPARE(bool(result), ok);
    if (device && !ok)
        QVERIFY2(result.error().contains("Test device"), qPrintable(result.error()));
}

static void setSshPort(const IDevice::Ptr &device, int port)
{
    SshParametersAspectContainer &ssh = device->sshParametersAspectContainer();
    SshParameters params = ssh.sshParameters();
    params.setPort(port);
    ssh.setSshParameters(params);
}

static IDevice::Ptr sshDevice(const QString &user, int port)
{
    const Remote::LinuxDevice::Ptr device = Remote::LinuxDevice::create();
    device->setupId(IDevice::ManuallyAdded);
    device->setDisplayName("Test device");
    SshParametersAspectContainer &ssh = device->sshParametersAspectContainer();
    SshParameters params = ssh.sshParameters();
    params.setHost("devhost");
    params.setUserName(user);
    params.setPort(port);
    ssh.setSshParameters(params);
    return device;
}

void StepTest::testOnDevice()
{
    const Utils::FilePath local = Utils::FilePath::fromString("/usr/bin/appman-controller");

    QCOMPARE(onDevice({}, local), local);
    QCOMPARE(onDevice(DeviceManager::defaultDesktopDevice(), local), local);

    const IDevice::Ptr device = sshDevice("devuser", 2222);
    const Utils::FilePath onRemote = onDevice(device, local);
    QCOMPARE(onRemote, device->filePath("/usr/bin/appman-controller"));
    QCOMPARE(onRemote.path(), local.path());
    QVERIFY2(onRemote.toUrlishString().contains("devuser@devhost:2222"),
             qPrintable(onRemote.toUrlishString()));

    const Utils::FilePath otherPort = Utils::FilePath::fromString("ssh://devuser@devhost:2299/usr/bin/x");
    const Utils::FilePath fixedPort = onDevice(device, otherPort);
    QVERIFY2(fixedPort.toUrlishString().contains(":2222/usr/bin/x"),
             qPrintable(fixedPort.toUrlishString()));
    QVERIFY(!fixedPort.toUrlishString().contains("2299"));

    const Utils::FilePath otherUser = Utils::FilePath::fromString("ssh://olduser@devhost:2222/usr/bin/x");
    const Utils::FilePath fixedUser = onDevice(device, otherUser);
    QVERIFY2(fixedUser.toUrlishString().contains("devuser@"), qPrintable(fixedUser.toUrlishString()));
    QVERIFY(!fixedUser.toUrlishString().contains("olduser"));

    setSshPort(device, 2333);
    const Utils::FilePath changed = onDevice(device, onRemote);
    QVERIFY2(changed.toUrlishString().contains(":2333/usr/bin/appman-controller"),
             qPrintable(changed.toUrlishString()));
}

void StepTest::testGetToolFilePath()
{
    const IDevice::Ptr device = sshDevice("devuser", 2222);
    const Utils::FilePath first = getToolFilePath("appman-controller", nullptr, device);
    QVERIFY(first.toUrlishString().startsWith(device->rootPath().toUrlishString()));
    QVERIFY(first.fileName() == "appman-controller");

    setSshPort(device, 2333);
    const Utils::FilePath second = getToolFilePath("appman-controller", nullptr, device);
    QVERIFY(second != first);
    QVERIFY2(second.toUrlishString().contains(":2333/"), qPrintable(second.toUrlishString()));
}

QObject *createAppManagerManifestTest()
{
    return new ManifestTest;
}

QObject *createAppManagerManifestCacheTest()
{
    return new ManifestCacheTest;
}

QObject *createAppManagerStepTest()
{
    return new StepTest;
}

} // namespace AppManager::Internal

#include "appmanager_test.moc"
