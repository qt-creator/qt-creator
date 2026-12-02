// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtversionmanager.h"

#include "baseqtversion.h"
#include "exampleslistmodel.h"
#include "examplesparser.h"
#include "gettingstartedwelcomepage.h"
#include "qtsupportconstants.h"
#include "qtsupporttr.h"
#include "qtsupportutils.h"
#include "qtversionfactory.h"

#include <coreplugin/icore.h>
#include <coreplugin/helpmanager.h>

#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/toolchainmanager.h>

#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/filesystemwatcher.h>
#include <utils/futuresynchronizer.h>
#include <utils/hostosinfo.h>
#include <utils/persistentsettings.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>

#include <nanotrace/nanotrace.h>

#include <QDir>
#include <QFile>
#include <QLibraryInfo>
#include <QLoggingCategory>
#include <QStandardPaths>
#include <QStringList>
#include <QTextStream>
#include <QTimer>
#include <QtConcurrentMap>

#ifdef WITH_TESTS
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#endif

using namespace ProjectExplorer;
using namespace Utils;

namespace QtSupport {

using namespace Internal;

const char QTVERSION_DATA_KEY[] = "QtVersion.";
const char QTVERSION_TYPE_KEY[] = "QtVersion.Type";
const char QTVERSION_FILE_VERSION_KEY[] = "Version";
const char QTVERSION_FILENAME[] = "qtversion.xml";

using VersionMap = QMap<int, QtVersion *>;
static VersionMap m_versions;

const char DOCUMENTATION_SETTING_KEY[] = "QtSupport/DocumentationSetting";

QVector<ExampleSetModel::ExtraExampleSet> m_pluginRegisteredExampleSets;


static Q_LOGGING_CATEGORY(log, "qtc.qt.versions", QtWarningMsg);

QtVersionManager *QtVersionManager::instance()
{
    static QtVersionManager theSignals;
    return &theSignals;
}

static FilePath globalSettingsFileName()
{
    return Core::ICore::installerResourcePath(QTVERSION_FILENAME);
}

static FilePath settingsFileName(const QString &path)
{
    return Core::ICore::userResourcePath(path);
}

// prefer newer qts otherwise compare on id
static bool qtVersionNumberCompare(QtVersion *a, QtVersion *b)
{
    return a->qtVersion() > b->qtVersion() || (a->qtVersion() == b->qtVersion() && a->uniqueId() < b->uniqueId());
}

QVector<ExampleSetModel::ExtraExampleSet> ExampleSetModel::pluginRegisteredExampleSets()
{
    return m_pluginRegisteredExampleSets;
}

// QtVersionManager

static PersistentSettingsWriter *m_writer = nullptr;

class QtVersionManagerImpl : public QObject
{
public:
    QtVersionManagerImpl(QObject *parent)
        : QObject(parent)
    {
        qRegisterMetaType<FilePath>();

        // Give the file a bit of time to settle before reading it...
        m_fileWatcherTimer.setInterval(2000);
        connect(&m_fileWatcherTimer, &QTimer::timeout, this, [this] { updateFromInstaller(); });

        connect(ToolchainManager::instance(), &ToolchainManager::toolchainsLoaded,
                this, &QtVersionManagerImpl::triggerQtVersionRestore);
    }

    void shutdown()
    {
        delete m_writer;
        m_writer = nullptr;
        delete m_configFileWatcher;
        m_configFileWatcher = nullptr;
        qDeleteAll(m_versions);
        m_versions.clear();
    }

    void updateFromInstaller(bool emitSignal = true);
    void triggerQtVersionRestore();

    bool restoreQtVersions();
    void restoreVersionsWithUnknownType();
    static FilePaths findSystemQMakes(const Environment &env, const FilePath &rootPath);
    struct SystemQtUpdate
    {
        QList<int> added;
        QList<int> changed;
        bool isEmpty() const { return added.isEmpty() && changed.isEmpty(); }
    };
    SystemQtUpdate updateSystemQts(const FilePaths &systemQMakes, bool emitSignal = true);
    void addQtVersionsFromFilePaths(const FilePaths &filePaths, const DetectionSource &source);
    QtTaskTree::ExecutableItem deviceToolDetectionRecipe(const ToolDetectionRequest &request);
    void handleDeviceUpdated(Id deviceId);
    void saveQtVersions();

    void updateDocumentation(const QtVersions &added,
                             const QtVersions &removed,
                             const QtVersions &allNew,
                             bool updateBlockedDocumentation = false);

    void setNewQtVersions(const QtVersions &newVersions);
    static QString qmakePath(const QString &qtchooser, const QString &version);

    static QList<QByteArray> runQtChooser(const QString &qtchooser, const QStringList &arguments);
    static FilePaths gatherQmakePathsFromQtChooser();

    int m_idcount = 1;
    QList<Store> m_versionsWithUnknownType;
    bool m_installerHasUnknownTypes = false;
    // managed by QtProjectManagerPlugin
    FileSystemWatcher *m_configFileWatcher = nullptr;
    QTimer m_fileWatcherTimer;
};

static QObject *s_guard = nullptr;

void Internal::setupQtVersionManager(QObject *guard)
{
    s_guard = guard;
}

static QtVersionManagerImpl &qtVersionManagerImpl()
{
    QTC_CHECK(s_guard);
    static auto theQtVersionManager = new QtVersionManagerImpl(s_guard);
    return *theQtVersionManager;
}

void QtVersionManagerImpl::triggerQtVersionRestore()
{
    NANOTRACE_SCOPE("QtSupport", "QtVersionManagerImpl::triggerQtVersionRestore");
    disconnect(ToolchainManager::instance(),
               &ToolchainManager::toolchainsLoaded,
               this,
               &QtVersionManagerImpl::triggerQtVersionRestore);

    const bool restored = restoreQtVersions();
    updateFromInstaller(false);
    const IDeviceConstPtr desktop = DeviceManager::defaultDesktopDevice();
    if (!restored) {
        // On the first start the kits are set up from what is found here.
        updateSystemQts(findSystemQMakes(desktop->systemEnvironment(), desktop->rootPath()),
                        /*emitSignal=*/false);
        if (!m_versions.isEmpty())
            saveQtVersions();
    } else {
        const QFuture<FilePaths> future
            = Utils::asyncRun(findSystemQMakes, desktop->systemEnvironment(), desktop->rootPath());
        Utils::futureSynchronizer()->addFuture(future);
        Utils::onFinished(
            future,
            this,
            [this](const QFuture<FilePaths> &future) {
                if (!m_writer || future.isCanceled())
                    return;
                const SystemQtUpdate update = updateSystemQts(future.result());
                if (update.isEmpty())
                    return;
                if (!update.added.isEmpty()) {
                    const QtVersions added = Utils::transform(update.added, [this](int id) {
                        return m_versions.value(id);
                    });
                    updateDocumentation(added, {}, QtVersionManager::versions());
                }
                saveQtVersions();
            });
    }

    {
        NANOTRACE_SCOPE("QtSupport", "QtVersionManagerImpl::qtVersionsLoaded");
        emit QtVersionManager::instance()->qtVersionsLoaded();
    }
    emit QtVersionManager::instance()->qtVersionsChanged(m_versions.keys());

    const FilePath configFileName = globalSettingsFileName();
    if (configFileName.exists()) {
        m_configFileWatcher = new FileSystemWatcher(this);
        connect(m_configFileWatcher, &FileSystemWatcher::fileChanged,
                &m_fileWatcherTimer, QOverload<>::of(&QTimer::start));
        m_configFileWatcher->addFile(configFileName, FileSystemWatcher::WatchModifiedDate);
    } // exists

    // The documentation is found by the qmake queries, which run in the background now.
    // The Help plugin sets up after that, to know the documentation that is blocked.
    Core::HelpManager::holdSetup();
    QtVersionManager::runWhenVersionInfoIsAvailable(this, [this] {
        const QtVersions vs = QtVersionManager::versions();
        updateDocumentation(vs, {}, vs, /*updateBlockedDocumentation=*/true);
        Core::HelpManager::releaseSetup();
    });

    DeviceManager::addToolDetector(this, Tr::tr("Searching for Qt versions..."),
                                   [this](const ToolDetectionRequest &request) {
        return deviceToolDetectionRecipe(request);
    });
    connect(DeviceManager::instance(), &DeviceManager::deviceUpdated,
            this, &QtVersionManagerImpl::handleDeviceUpdated);
}

bool QtVersionManager::isLoaded()
{
    return m_writer != nullptr;
}

void QtVersionManager::runWhenVersionInfoIsAvailable(QObject *guard,
                                                     const std::function<void()> &callback)
{
    for (QtVersion *version : versions()) {
        if (!version->qtFilePath().isLocal())
            continue;
        version->ensureVersionInfoUpdated();
        if (!version->isVersionInfoAvailable()) {
            QTimer::singleShot(50, guard, [guard, callback] {
                runWhenVersionInfoIsAvailable(guard, callback);
            });
            return;
        }
    }
    callback();
}

void QtVersionManager::initialized()
{
    // Force creation. FIXME: Remove.
    qtVersionManagerImpl();
}

void QtVersionManager::qtVersionFactoryAdded()
{
    // A factory was registered after the versions were loaded (e.g. by a soft-loaded plugin). Try
    // to restore Qt versions that could not be restored during loading for lack of a factory.
    // This runs from the QtVersionFactory base-class constructor, before the derived class has set
    // its supported type, and several factories may be added in one batch; defer the retry to the
    // event loop so all newly registered factories are fully constructed first.
    static bool scheduled = false;
    if (scheduled)
        return;
    scheduled = true;
    QMetaObject::invokeMethod(
        &qtVersionManagerImpl(),
        [] {
            scheduled = false;
            qtVersionManagerImpl().restoreVersionsWithUnknownType();
        },
        Qt::QueuedConnection);
}

void QtVersionManager::shutdown()
{
    qtVersionManagerImpl().shutdown();
}

bool QtVersionManagerImpl::restoreQtVersions()
{
    QTC_ASSERT(!m_writer, return false);
    m_writer = new PersistentSettingsWriter(settingsFileName(QTVERSION_FILENAME),
                                            "QtCreatorQtVersions");

    const QList<QtVersionFactory *> factories = QtVersionFactory::allQtVersionFactories();

    PersistentSettingsReader reader;
    const FilePath filename = settingsFileName(QTVERSION_FILENAME);

    if (!reader.load(filename))
        return false;
    Store data = reader.restoreValues();

    // Check version:
    const int version = data.value(QTVERSION_FILE_VERSION_KEY, 0).toInt();
    if (version < 1)
        return false;

    const QByteArray keyPrefix(QTVERSION_DATA_KEY);
    const Store::ConstIterator dcend = data.constEnd();
    for (Store::ConstIterator it = data.constBegin(); it != dcend; ++it) {
        const Key &key = it.key();
        if (!key.view().startsWith(keyPrefix))
            continue;
        bool ok;
        int count = key.toByteArray().mid(keyPrefix.size()).toInt(&ok);
        if (!ok || count < 0)
            continue;

        const Store qtversionMap = storeFromVariant(it.value());
        const QString type = qtversionMap.value(QTVERSION_TYPE_KEY).toString();

        bool restored = false;
        for (QtVersionFactory *f : factories) {
            if (f->canRestore(type)) {
                if (QtVersion *qtv = f->restore(type, qtversionMap, reader.filePath())) {
                    if (m_versions.contains(qtv->uniqueId())) {
                        // This shouldn't happen, we are restoring the same id multiple times?
                        qWarning() << "A Qt version with id"<<qtv->uniqueId()<<"already exists";
                        delete qtv;
                    } else {
                        m_versions.insert(qtv->uniqueId(), qtv);
                        m_idcount = qtv->uniqueId() > m_idcount ? qtv->uniqueId() : m_idcount;
                        restored = true;
                        break;
                    }
                }
            }
        }
        if (!restored) {
            // A plugin that is soft-loaded later may provide a factory for the type.
            m_versionsWithUnknownType.append(qtversionMap);
            // Its id is taken even though nothing holds it, or the next version
            // registered here would be given the same one.
            const int unknownId = qtversionMap.value(Constants::QTVERSIONID).toInt();
            m_idcount = unknownId > m_idcount ? unknownId : m_idcount;
            qWarning("Warning: Unable to restore Qt version '%s' stored in %s.",
                     qPrintable(type),
                     qPrintable(filename.toUserOutput()));
        }
    }
    ++m_idcount;

    return true;
}

void QtVersionManagerImpl::restoreVersionsWithUnknownType()
{
    const QList<QtVersionFactory *> factories = QtVersionFactory::allQtVersionFactories();
    const FilePath filename = settingsFileName(QTVERSION_FILENAME);
    QList<int> added;

    for (auto it = m_versionsWithUnknownType.begin(); it != m_versionsWithUnknownType.end(); ) {
        const QString type = it->value(QTVERSION_TYPE_KEY).toString();
        QtVersion *version = nullptr;
        for (QtVersionFactory *factory : factories) {
            if (factory->canRestore(type)) {
                version = factory->restore(type, *it, filename);
                if (version)
                    break;
            }
        }
        if (!version) {
            ++it;
            continue;
        }
        if (m_versions.contains(version->uniqueId())) {
            delete version;
        } else {
            m_versions.insert(version->uniqueId(), version);
            m_idcount = std::max(m_idcount, version->uniqueId() + 1);
            added << version->uniqueId();
        }
        it = m_versionsWithUnknownType.erase(it);
    }

    // The versions provided by the installer were skipped for the same reason.
    if (m_installerHasUnknownTypes)
        updateFromInstaller();

    if (!added.isEmpty())
        emit QtVersionManager::instance()->qtVersionsChanged(added);
}

void QtVersionManagerImpl::updateFromInstaller(bool emitSignal)
{
    m_fileWatcherTimer.stop();

    const FilePath path = globalSettingsFileName();
    // Handle overwritting of data:
    if (m_configFileWatcher) {
        m_configFileWatcher->removeFile(path);
        m_configFileWatcher->addFile(path, FileSystemWatcher::WatchModifiedDate);
    }

    QList<int> added;
    QList<int> removed;
    QList<int> changed;
    QList<QtVersion *> toDelete;

    const QList<QtVersionFactory *> factories = QtVersionFactory::allQtVersionFactories();
    PersistentSettingsReader reader;
    Store data;
    if (reader.load(path))
        data = reader.restoreValues();

    if (log().isDebugEnabled()) {
        qCDebug(log) << "======= Existing Qt versions =======";
        for (QtVersion *version : std::as_const(m_versions)) {
            qCDebug(log) << version->qtFilePath().toUserOutput() << "id:"<<version->uniqueId();
            qCDebug(log) << "  autodetection source:" << version->detectionSource();
            qCDebug(log) << "";
        }
        qCDebug(log)<< "======= Adding sdk versions =======";
    }

    QStringList sdkVersions;
    m_installerHasUnknownTypes = false;

    const QByteArray keyPrefix(QTVERSION_DATA_KEY);
    const Store::ConstIterator dcend = data.constEnd();
    for (Store::ConstIterator it = data.constBegin(); it != dcend; ++it) {
        const Key &key = it.key();
        if (!key.view().startsWith(keyPrefix))
            continue;
        bool ok;
        int count = key.toByteArray().mid(keyPrefix.size()).toInt(&ok);
        if (!ok || count < 0)
            continue;

        Store qtversionMap = storeFromVariant(it.value());
        const QString type = qtversionMap.value(QTVERSION_TYPE_KEY).toString();
        const QString autoDetectionSource = qtversionMap.value("autodetectionSource").toString();
        sdkVersions << autoDetectionSource;
        int id = -1; // see QtVersion::fromMap()
        QtVersionFactory *factory = nullptr;
        for (QtVersionFactory *f : factories) {
            if (f->canRestore(type))
                factory = f;
        }
        if (!factory) {
            qCDebug(log, "Warning: Unable to find factory for type '%s'", qPrintable(type));
            m_installerHasUnknownTypes = true;
            continue;
        }
        // First try to find a existing Qt version to update
        bool restored = false;
        const VersionMap versionsCopy = m_versions; // m_versions is modified in loop
        for (QtVersion *v : versionsCopy) {
            if (v->detectionSource().id == autoDetectionSource) {
                id = v->uniqueId();
                qCDebug(log) << " Qt version found with same autodetection source" << autoDetectionSource << " => Migrating id:" << id;
                m_versions.remove(id);
                qtversionMap[Constants::QTVERSIONID] = id;
                qtversionMap[Constants::QTVERSIONNAME] = v->unexpandedDisplayName();
                toDelete << v;

                if (QtVersion *qtv = factory->restore(type, qtversionMap, reader.filePath())) {
                    Q_ASSERT(qtv->detectionSource().isAutoDetected());
                    m_versions.insert(id, qtv);
                    restored = true;
                }
                if (restored)
                    changed << id;
                else
                    removed << id;
            }
        }
        // Create a new qtversion
        if (!restored) { // didn't replace any existing versions
            qCDebug(log) << " No Qt version found matching" << autoDetectionSource << " => Creating new version";
            if (QtVersion *qtv = factory->restore(type, qtversionMap, reader.filePath())) {
                Q_ASSERT(qtv->detectionSource().isAutoDetected());
                m_versions.insert(qtv->uniqueId(), qtv);
                added << qtv->uniqueId();
                restored = true;
            }
        }
        if (!restored) {
            qCDebug(log, "Warning: Unable to update qtversion '%s' from sdk installer.",
                    qPrintable(autoDetectionSource));
        }
    }

    if (log().isDebugEnabled()) {
        qCDebug(log) << "======= Before removing outdated sdk versions =======";
        for (QtVersion *version : std::as_const(m_versions)) {
            qCDebug(log) << version->qtFilePath().toUserOutput() << "id:" << version->uniqueId();
            qCDebug(log) << "  autodetection source:" << version->detectionSource();
            qCDebug(log) << "";
        }
    }
    const VersionMap versionsCopy = m_versions; // m_versions is modified in loop
    for (QtVersion *qtVersion : versionsCopy) {
        if (qtVersion->detectionSource().id.startsWith("SDK.")) {
            if (!sdkVersions.contains(qtVersion->detectionSource().id)) {
                qCDebug(log) << "  removing version" << qtVersion->detectionSource();
                m_versions.remove(qtVersion->uniqueId());
                removed << qtVersion->uniqueId();
                toDelete << qtVersion;
            }
        }
    }

    if (log().isDebugEnabled()) {
        qCDebug(log)<< "======= End result =======";
        for (QtVersion *version : std::as_const(m_versions)) {
            qCDebug(log) << version->qtFilePath().toUserOutput() << "id:" << version->uniqueId();
            qCDebug(log) << "  autodetection source:" << version->detectionSource();
            qCDebug(log) << "";
        }
    }
    if (emitSignal)
        emit QtVersionManager::instance()->qtVersionsChanged(added, removed, changed);
    qDeleteAll(toDelete);
}

void QtVersionManagerImpl::saveQtVersions()
{
    if (!m_writer)
        return;

    Store data;
    data.insert(QTVERSION_FILE_VERSION_KEY, 1);

    int count = 0;
    for (QtVersion *qtv : std::as_const(m_versions)) {
        if (qtv->detectionSource().isTemporary())
            continue; // don't save temporary versions
        Store tmp = qtv->toMap();
        if (tmp.isEmpty())
            continue;
        tmp.insert(QTVERSION_TYPE_KEY, qtv->type());
        data.insert(numberedKey(QTVERSION_DATA_KEY, count), variantFromStore(tmp));
        ++count;
    }
    // A version whose factory is absent is not in m_versions, and would be dropped from
    // the settings for good the next time they are written.
    for (const Store &unknown : std::as_const(m_versionsWithUnknownType)) {
        data.insert(numberedKey(QTVERSION_DATA_KEY, count), variantFromStore(unknown));
        ++count;
    }
    m_writer->save(data);
}

// Executes qtchooser with arguments in a process and returns its output
QList<QByteArray> QtVersionManagerImpl::runQtChooser(const QString &qtchooser, const QStringList &arguments)
{
    Process p;
    p.setCommand({FilePath::fromString(qtchooser), arguments});
    p.start();
    p.waitForFinished();
    const bool success = p.exitCode() == 0;
    return success ? p.rawStdOut().split('\n') : QList<QByteArray>();
}

// Asks qtchooser for the qmake path of a given version
QString QtVersionManagerImpl::qmakePath(const QString &qtchooser, const QString &version)
{
    const QList<QByteArray> outputs = runQtChooser(qtchooser,
                                                   {QStringLiteral("-qt=%1").arg(version),
                                                    QStringLiteral("-print-env")});
    for (const QByteArray &output : outputs) {
        if (output.startsWith("QTTOOLDIR=\"")) {
            QByteArray withoutVarName = output.mid(11); // remove QTTOOLDIR="
            withoutVarName.chop(1); // remove trailing quote
            return QStandardPaths::findExecutable(QStringLiteral("qmake"), QStringList()
                                                  << QString::fromLocal8Bit(withoutVarName));
        }
    }
    return QString();
}

FilePaths QtVersionManagerImpl::gatherQmakePathsFromQtChooser()
{
    // FIXME: Desktop-only
    const QString qtchooser = QStandardPaths::findExecutable(QStringLiteral("qtchooser"));
    if (qtchooser.isEmpty())
        return {};

    const QList<QByteArray> versions = runQtChooser(qtchooser, QStringList("-l"));
    QSet<FilePath> foundQMakes;
    for (const QByteArray &version : versions) {
        FilePath possibleQMake = FilePath::fromString(
                    qmakePath(qtchooser, QString::fromLocal8Bit(version)));
        if (!possibleQMake.isEmpty())
            foundQMakes << possibleQMake;
    }
    return Utils::toList(foundQMakes);
}

FilePaths QtVersionManagerImpl::findSystemQMakes(const Environment &env, const FilePath &rootPath)
{
    return findQtsInEnvironment(env, rootPath) + gatherQmakePathsFromQtChooser();
}

QtVersionManagerImpl::SystemQtUpdate QtVersionManagerImpl::updateSystemQts(
    const FilePaths &systemQMakes, bool emitSignal)
{
    const DetectionSource source(DetectionSource::FromSystem, "PATH");
    QList<int> changed;
    for (QtVersion *version : std::as_const(m_versions)) {
        if (version->detectionSource().id != source.id)
            continue;
        const bool found = Utils::anyOf(systemQMakes, [version](const FilePath &qmake) {
            return qmake.isSameExecutable(version->qtFilePath());
        });
        const DetectionSource newSource = found ? source
                                                : DetectionSource(DetectionSource::Manual, source.id);
        if (version->detectionSource() != newSource) {
            version->setDetectionSource(newSource);
            changed << version->uniqueId();
        }
    }

    const VersionMap oldVersions = m_versions;
    addQtVersionsFromFilePaths(systemQMakes, source);
    const QList<int> added = Utils::filtered(m_versions.keys(), [&oldVersions](int id) {
        return !oldVersions.contains(id);
    });
    const SystemQtUpdate update{added, changed};
    if (emitSignal && !update.isEmpty())
        emit QtVersionManager::instance()->qtVersionsChanged(added, {}, changed);
    return update;
}

void QtVersionManagerImpl::addQtVersionsFromFilePaths(
    const FilePaths &filePaths, const DetectionSource &source)
{
    for (const FilePath &qmakePath : filePaths) {
        if (isQtChooser(qmakePath))
            continue;
        const auto isSameQmake = [qmakePath](const QtVersion *version) {
            return qmakePath.isSameExecutable(version->qtFilePath());
        };
        if (contains(m_versions, isSameQmake))
            continue;
        QtVersion *version = QtVersionFactory::createQtVersionFromQMakePath(qmakePath, source);
        if (version)
            m_versions.insert(version->uniqueId(), version);
    }
}

QtTaskTree::ExecutableItem QtVersionManagerImpl::deviceToolDetectionRecipe(
    const ToolDetectionRequest &request)
{
    const auto onSetup = [searchPaths = request.searchPaths](Async<FilePaths> &task) {
        task.setConcurrentCallData(findQtsInPaths, searchPaths);
    };
    const auto onDone = [this, deviceId = request.device->id(),
                         logger = request.logger](const Async<FilePaths> &task) {
        const IDeviceConstPtr device = DeviceManager::find(deviceId);
        if (!device || !task.isResultAvailable())
            return;
        const VersionMap qtVersions = m_versions;
        for (const FilePath &qmake : task.result())
            addQtVersionsFromFilePaths({qmake}, qtDetectionSource(device, qmake));
        if (qtVersions != m_versions) {
            if (logger) {
                for (auto it = m_versions.cbegin(); it != m_versions.cend(); ++it) {
                    if (!qtVersions.contains(it.key()))
                        logger.logItem(Tr::tr("Found Qt version: %1").arg(it.value()->displayName()));
                }
            }
            saveQtVersions();
            emit QtVersionManager::instance()->qtVersionsChanged(m_versions.keys());
        } else if (logger) {
            logger.logItem(Tr::tr("No new Qt versions found."));
        }
    };
    return AsyncTask<FilePaths>(onSetup, onDone, QtTaskTree::CallDoneFlag::OnSuccess);
}

void QtVersionManagerImpl::handleDeviceUpdated(Id deviceId)
{
    // A device changed, e.g. reconnected. Retry versions on it whose qmake query
    // previously failed, so they can heal (get ABIs, be recognized, auto-paired into a
    // kit) without depending on the Qt Versions options page being open. Leave versions
    // still loading or already valid untouched.
    QList<int> changed;
    for (QtVersion *version : std::as_const(m_versions)) {
        const IDeviceConstPtr dev = DeviceManager::deviceForPath(version->qtFilePath());
        if (!dev || dev->id() != deviceId)
            continue;
        if (version->isVersionInfoAvailable() && !version->isValid()) {
            version->refreshVersionInfo();
            changed.append(version->uniqueId());
        }
    }
    if (!changed.isEmpty())
        emit QtVersionManager::instance()->qtVersionsChanged({}, {}, changed);
}

void QtVersionManager::addVersion(QtVersion *version)
{
    QTC_ASSERT(version, return);
    if (m_versions.contains(version->uniqueId()))
        return;

    int uniqueId = version->uniqueId();
    m_versions.insert(uniqueId, version);

    emit QtVersionManager::instance()->qtVersionsChanged({uniqueId});
    qtVersionManagerImpl().saveQtVersions();
}

void QtVersionManager::restoreVersionsWithUnknownType()
{
    if (isLoaded())
        qtVersionManagerImpl().restoreVersionsWithUnknownType();
}

bool QtVersionManager::isVersionWithUnknownType(int id)
{
    return Utils::anyOf(qtVersionManagerImpl().m_versionsWithUnknownType, [id](const Store &s) {
        return s.value(Constants::QTVERSIONID).toInt() == id;
    });
}

void QtVersionManager::removeVersion(QtVersion *version)
{
    QTC_ASSERT(version, return);
    m_versions.remove(version->uniqueId());
    emit QtVersionManager::instance()->qtVersionsChanged({}, {version->uniqueId()});
    qtVersionManagerImpl().saveQtVersions();
    delete version;
}

void QtVersionManager::registerExampleSet(const QString &displayName,
                                          const QString &manifestPath,
                                          const QString &examplesPath)
{
    m_pluginRegisteredExampleSets.append({displayName, manifestPath, examplesPath});
}

static std::optional<ExampleItem> findExampleItem(const QString &manifestPath, const QString &name)
{
    for (const QtVersion *version : qtVersionsToConsiderForExamples()) {
        const Utils::Result<ParsedExamples> parsed = parseExamples(
            version->docsPath().pathAppended(manifestPath),
            version->examplesPath(),
            version->demosPath(),
            /*examples=*/true);
        if (!parsed)
            continue;
        ExampleItem *itemPtr = findOrDefault(parsed->items, Utils::equal(&ExampleItem::name, name));
        const ExampleItem item = itemPtr ? *itemPtr : ExampleItem();
        qDeleteAll(parsed->items);
        if (!item.name.isEmpty())
            return item;
    }
    return {};
}

void QtVersionManager::openExampleProject(const QString &manifestPath, const QString &name)
{
    const std::optional<ExampleItem> item = findExampleItem(manifestPath, name);
    if (item)
        Internal::openExampleProject(*item);
}

std::optional<QString> QtVersionManager::getExampleDescription(
    const QString &manifestPath, const QString &name)
{
    const std::optional<ExampleItem> item = findExampleItem(manifestPath, name);
    if (item)
        return item->description;
    return {};
}

using Path = QString;
using FileName = QString;
using DocumentationFile = std::pair<Path, FileName>;
using DocumentationFiles = QList<DocumentationFile>;
using AllDocumentationFiles = QHash<QtVersion *, DocumentationFiles>;

static DocumentationFiles allDocumentationFiles(const QString &docsPath)
{
    DocumentationFiles files;
    const QStringList docPaths{docsPath + QChar('/'), docsPath + "/qch/"};
    for (const QString &docPath : docPaths) {
        const QDir versionHelpDir(docPath);
        for (const QString &helpFile : versionHelpDir.entryList(QStringList("q*.qch"), QDir::Files))
            files.append({docPath, helpFile});
    }
    return files;
}

static AllDocumentationFiles allDocumentationFiles(const QtVersions &versions)
{
    QList<QPair<QtVersion *, QString>> versionsWithDocPath;
    for (QtVersion *v : versions) {
        if (v->hasDocs())
            versionsWithDocPath << qMakePair(v, v->docsPath().path());
    }
    QFuture<QPair<QtVersion *, DocumentationFiles>> future = QtConcurrent::mapped(
        versionsWithDocPath, [](const QPair<QtVersion *, QString> &versionWithDoc) {
            return qMakePair(versionWithDoc.first, allDocumentationFiles(versionWithDoc.second));
        });
    future.waitForFinished();
    return Utils::transform<AllDocumentationFiles>(
        future.results(), [](const QPair<QtVersion *, DocumentationFiles> &r) { return r; });
}

static QStringList documentationFiles(const QtVersions &vs,
                                      const AllDocumentationFiles &allDocumentationFiles,
                                      bool highestOnly = false)
{
    // if highestOnly is true, register each file only once per major Qt version, even if
    // multiple minor or patch releases of that major version are installed
    QHash<int, QSet<QString>> includedFileNames; // major Qt version -> names
    QSet<QString> filePaths;
    const QtVersions versions = highestOnly ? QtVersionManager::sortVersions(vs) : vs;
    for (QtVersion *v : versions) {
        const int majorVersion = v->qtVersion().majorVersion();
        QSet<QString> &majorVersionFileNames = includedFileNames[majorVersion];
        const DocumentationFiles files = allDocumentationFiles.value(v);
        for (const std::pair<Path, FileName> &file : files) {
            if (!highestOnly || !majorVersionFileNames.contains(file.second)) {
                filePaths.insert(file.first + file.second);
                majorVersionFileNames.insert(file.second);
            }
        }
    }
    return filePaths.values();
}

static QStringList documentationFiles(const QtVersions &vs)
{
    return documentationFiles(vs, allDocumentationFiles(vs));
}

void QtVersionManagerImpl::updateDocumentation(
    const QtVersions &allAdded,
    const QtVersions &allRemoved,
    const QtVersions &allNew,
    bool updateBlockedDocumentation)
{
    const auto filterLocal = [](const QtVersions &versions) {
        return Utils::filtered(versions, [](QtVersion *v) { return v->qtFilePath().isLocal(); });
    };
    const QtVersions added = filterLocal(allAdded);
    const QtVersions removed = filterLocal(allRemoved);
    const QtVersions newDoc = filterLocal(allNew);
    using DocumentationSetting = QtVersionManager::DocumentationSetting;
    const DocumentationSetting setting = QtVersionManager::documentationSetting();
    const AllDocumentationFiles newDocFiles = allDocumentationFiles(newDoc);
    const QStringList docsOfAll = setting == DocumentationSetting::None
                                      ? QStringList()
                                      : documentationFiles(newDoc,
                                                           newDocFiles,
                                                           setting
                                                               == DocumentationSetting::HighestOnly);
    const QStringList docsToRemove = Utils::filtered(documentationFiles(removed),
                                                     [&docsOfAll](const QString &f) {
                                                         return !docsOfAll.contains(f);
                                                     });
    const QStringList docsToAdd = Utils::filtered(documentationFiles(added),
                                                  [&docsOfAll](const QString &f) {
                                                      return docsOfAll.contains(f);
                                                  });

    if (updateBlockedDocumentation) {
        // The online installer registers documentation for Qt versions explicitly via an install
        // setting, which defeats that we only register the Qt versions matching the setting.
        // So the Qt support explicitly blocks the files that we do _not_ want to register, so the
        // Help plugin knows about this.
        const QSet<QString> reallyAllFiles = toSet(documentationFiles(newDoc, newDocFiles));
        const QSet<QString> toBlock = reallyAllFiles - toSet(docsOfAll);
        Core::HelpManager::setBlockedDocumentation(transform(toList(toBlock), &FilePath::fromString));
    }

    Core::HelpManager::unregisterDocumentation(transform(docsToRemove, &FilePath::fromString));
    Core::HelpManager::registerDocumentation(transform(docsToAdd, &FilePath::fromString));
}

int QtVersionManager::getUniqueId()
{
    return qtVersionManagerImpl().m_idcount++;
}

QtVersions QtVersionManager::versions(const QtVersion::Predicate &predicate)
{
    QtVersions versions;
    QTC_ASSERT(isLoaded(), return versions);
    if (predicate)
        return Utils::filtered(m_versions.values(), predicate);
    return m_versions.values();
}

QtVersions QtVersionManager::sortVersions(const QtVersions &input)
{
    return Utils::sorted(input, qtVersionNumberCompare);
}

QtVersion *QtVersionManager::version(int id)
{
    QTC_ASSERT(isLoaded(), return nullptr);
    VersionMap::const_iterator it = m_versions.constFind(id);
    if (it == m_versions.constEnd())
        return nullptr;
    return it.value();
}

QtVersion *QtVersionManager::version(const QtVersion::Predicate &predicate)
{
    return Utils::findOrDefault(m_versions.values(), predicate);
}

// This function is really simplistic...
static bool equals(QtVersion *a, QtVersion *b)
{
    return a->equals(b);
}

void QtVersionManager::setNewQtVersions(const QtVersions &newVersions)
{
    qtVersionManagerImpl().setNewQtVersions(newVersions);
}

void QtVersionManagerImpl::setNewQtVersions(const QtVersions &newVersions)
{
    // We want to preserve the same order as in the settings dialog
    // so we sort a copy
    const QtVersions sortedNewVersions = Utils::sorted(newVersions, &QtVersion::uniqueId);

    QtVersions addedVersions;
    QtVersions removedVersions;
    QList<std::pair<QtVersion *, QtVersion *>> changedVersions;
    // So we trying to find the minimal set of changed versions,
    // iterate over both sorted list

    // newVersions and oldVersions iterator
    QtVersions::const_iterator nit, nend;
    VersionMap::const_iterator oit, oend;
    nit = sortedNewVersions.constBegin();
    nend = sortedNewVersions.constEnd();
    oit = m_versions.constBegin();
    oend = m_versions.constEnd();

    while (nit != nend && oit != oend) {
        int nid = (*nit)->uniqueId();
        int oid = (*oit)->uniqueId();
        if (nid < oid) {
            addedVersions.push_back(*nit);
            ++nit;
        } else if (oid < nid) {
            removedVersions.push_back(*oit);
            ++oit;
        } else {
            if (!equals(*oit, *nit))
                changedVersions.push_back({*oit, *nit});
            ++oit;
            ++nit;
        }
    }

    while (nit != nend) {
        addedVersions.push_back(*nit);
        ++nit;
    }

    while (oit != oend) {
        removedVersions.push_back(*oit);
        ++oit;
    }

    if (!changedVersions.isEmpty() || !addedVersions.isEmpty() || !removedVersions.isEmpty()) {
        const QtVersions changedOldVersions
            = Utils::transform(changedVersions, &std::pair<QtVersion *, QtVersion *>::first);
        const QtVersions changedNewVersions
            = Utils::transform(changedVersions,
                               &std::pair<QtVersion *, QtVersion *>::second);
        updateDocumentation(addedVersions + changedNewVersions,
                            removedVersions + changedOldVersions,
                            sortedNewVersions);
    }
    const QList<int> addedIds = Utils::transform(addedVersions, &QtVersion::uniqueId);
    const QList<int> removedIds = Utils::transform(removedVersions, &QtVersion::uniqueId);
    const QList<int> changedIds = Utils::transform(changedVersions,
                                                   [](std::pair<QtVersion *, QtVersion *> v) {
                                                       return v.first->uniqueId();
                                                   });

    const QList<QtVersion *> toDelete = m_versions.values();
    m_versions = Utils::transform<VersionMap>(sortedNewVersions, [](QtVersion *v) {
        return std::make_pair(v->uniqueId(), v);
    });
    saveQtVersions();
    emit QtVersionManager::instance()->qtVersionsChanged(addedIds, removedIds, changedIds);
    qDeleteAll(toDelete);
}

void QtVersionManager::setDocumentationSetting(const QtVersionManager::DocumentationSetting &setting)
{
    if (setting == documentationSetting())
        return;
    Core::ICore::settings()->setValueWithDefault(DOCUMENTATION_SETTING_KEY, int(setting), 0);
    // force re-evaluating which documentation should be registered
    // by claiming that all are removed and re-added
    const QtVersions vs = versions();
    qtVersionManagerImpl().updateDocumentation(vs, vs, vs);
}

void QtVersionManager::updateDocumentation(const QtVersions &versions)
{
    qtVersionManagerImpl().updateDocumentation(versions, {}, QtVersionManager::versions());
}

QtVersionManager::DocumentationSetting QtVersionManager::documentationSetting()
{
    return DocumentationSetting(
        Core::ICore::settings()->value(DOCUMENTATION_SETTING_KEY, 0).toInt());
}

#ifdef WITH_TESTS

namespace Internal {

class QtVersionManagerTest final : public QObject
{
    Q_OBJECT

private slots:
    void testSystemQtRedetection();
    void testPrefixedQmakeDetection();
};

void QtVersionManagerTest::testSystemQtRedetection()
{
    const FilePath qmake = FilePath::fromString(QLibraryInfo::path(QLibraryInfo::BinariesPath))
                               .pathAppended("qmake")
                               .withExecutableSuffix();
    if (!qmake.isExecutableFile())
        QSKIP("The Qt that Qt Creator runs on has no qmake");

    const auto isOurs = [qmake](const QtVersion *v) {
        return qmake.isSameExecutable(v->qtFilePath());
    };
    const DetectionSource inPath(DetectionSource::FromSystem, "PATH");
    const DetectionSource wasInPath(DetectionSource::Manual, "PATH");
    FilePaths otherSystemQMakes;
    for (const QtVersion *v : QtVersionManager::versions()) {
        if (!isOurs(v) && v->detectionSource() == inPath)
            otherSystemQMakes << v->qtFilePath();
    }

    QtVersionManagerImpl &manager = qtVersionManagerImpl();
    QtVersion *const existing = QtVersionManager::version(isOurs);
    const std::optional<DetectionSource> originalSource
        = existing ? std::make_optional(existing->detectionSource()) : std::nullopt;
    manager.updateSystemQts(otherSystemQMakes + FilePaths{qmake});
    QtVersion *const version = QtVersionManager::version(isOurs);
    QVERIFY(version);
    const auto cleanup = qScopeGuard([version, originalSource] {
        if (originalSource)
            version->setDetectionSource(*originalSource);
        else
            QtVersionManager::removeVersion(version);
    });
    if (version->detectionSource().id != "PATH")
        QSKIP("The Qt that Qt Creator runs on is registered from elsewhere");
    QCOMPARE(version->detectionSource(), inPath);

    // As stored before host Qts were re-detected.
    version->setDetectionSource(wasInPath);
    QVERIFY(!manager.updateSystemQts(otherSystemQMakes + FilePaths{qmake}).isEmpty());
    QCOMPARE(version->detectionSource(), inPath);

    QVERIFY(!manager.updateSystemQts(otherSystemQMakes).isEmpty());
    QCOMPARE(version->detectionSource(), wasInPath);

    // Detection searches more than PATH, but only the search above keeps a Qt auto-detected.
    const IDeviceConstPtr desktop = DeviceManager::defaultDesktopDevice();
    const FilePaths path = desktop->systemEnvironment().path();
    QVERIFY(!path.isEmpty());
    QCOMPARE(qtDetectionSource(desktop, path.first().pathAppended("qmake")), inPath);
    const FilePath elsewhere = FilePath::fromString(QDir::tempPath());
    if (!path.contains(elsewhere))
        QCOMPARE(qtDetectionSource(desktop, elsewhere.pathAppended("qmake")), wasInPath);
}

void QtVersionManagerTest::testPrefixedQmakeDetection()
{
    if (!HostOsInfo::isAnyUnixHost())
        QSKIP("The fake qmake is a shell script");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const FilePath dirPath = FilePath::fromString(dir.path());

    const auto writeQmake = [&dirPath](const QString &name, const QString &prefix,
                                       const QString &comment = {}) {
        const FilePath qmake = dirPath.pathAppended(name);
        const QString script = "#!/bin/sh\n" + comment +
                               "if [ \"$1\" = -query ]; then echo QT_INSTALL_PREFIX:" + prefix
                               + "; exit; fi\n"
                                 "echo 'QMake version 3.1'\n"
                                 "echo 'Using Qt version 5.15.8 in " + prefix + "'\n";
        qmake.writeFileContents(script.toUtf8());
        qmake.setPermissions(qmake.permissions() | QFileDevice::ExeOwner);
        return qmake;
    };

    // Debian cross packages install a wrapper named after the target triplet.
    const FilePath cross = writeQmake("arm-linux-gnueabihf-qmake", "/usr/lib/arm-linux-gnueabihf");
    QVERIFY(cross.isExecutableFile());
    QCOMPARE(findQtsInPaths({dirPath}), FilePaths{cross});

    // Scripts of the same size must not hide the second cross Qt.
    const FilePath aarch64 = writeQmake("aarch64-linux-gnu-qmake", "/usr/lib/aarch64-linux-gnu");
    const FilePath riscv = writeQmake("riscv64-linux-gnu-qmake", "/usr/lib/riscv64-linux-gnu");
    QCOMPARE(aarch64.fileSize(), riscv.fileSize());
    QCOMPARE(findQtsInPaths({dirPath}), (FilePaths{riscv, cross, aarch64}));

    // The native Qt also gets a triplet wrapper next to its qmake. It must be found once.
    const FilePath native = writeQmake("qmake", "/usr/lib/x86_64-linux-gnu");
    const FilePath nativeWrapper = writeQmake("x86_64-linux-gnu-qmake", "/usr/lib/x86_64-linux-gnu",
                                              "# wrapper\n");
    QVERIFY(native.isExecutableFile() && nativeWrapper.isExecutableFile());
    QVERIFY(native.fileSize() != nativeWrapper.fileSize());
    QCOMPARE(findQtsInPaths({dirPath}), (FilePaths{native, riscv, cross, aarch64}));

    // Qt 6 wrappers carry a version suffix.
    const FilePath qt6 = writeQmake("s390x-linux-gnu-qmake6", "/usr/lib/s390x-linux-gnu");
    QVERIFY(findQtsInPaths({dirPath}).contains(qt6));

    // A wrapper that answers --version but not -query is no usable Qt.
    const FilePath broken = dirPath.pathAppended("mips-linux-gnu-qmake");
    broken.writeFileContents("#!/bin/sh\n"
                             "if [ \"$1\" = -query ]; then exit; fi\n"
                             "echo 'QMake version 3.1'\n"
                             "echo 'Using Qt version 5.15.8 in /usr/lib/mips-linux-gnu'\n");
    broken.setPermissions(broken.permissions() | QFileDevice::ExeOwner);
    QVERIFY(broken.isExecutableFile());
    QVERIFY(!findQtsInPaths({dirPath}).contains(broken));
}

QObject *createQtVersionManagerTest()
{
    return new QtVersionManagerTest;
}

} // namespace Internal

#endif // WITH_TESTS

} // namespace QtSupport

#ifdef WITH_TESTS
#include "qtversionmanager.moc"
#endif
