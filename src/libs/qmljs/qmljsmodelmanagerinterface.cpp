// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qmljsmodelmanagerinterface.h"

#include "qmljsbind.h"
#include "qmljsconstants.h"
#include "qmljsdialect.h"
#include "qmljsfindexportedcpptypes.h"
#include "qmljsinterpreter.h"
#include "qmljsplugindumper.h"
#include "qmljstr.h"
#include "qmljsutils.h"
#include "qmljsviewercontext.h"

#include <cplusplus/CppDocument.h>
#include <cplusplus/cppmodelmanagerbase.h>
#include <utils/algorithm.h>
#include <utils/async.h>
#include <utils/futuresynchronizer.h>
#include <utils/hostosinfo.h>
#include <utils/stringutils.h>
#include <utils/synchronizedvalue.h>

#ifdef WITH_TESTS
#include <extensionsystem/pluginmanager.h>
#endif

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QMetaObject>
#include <QTextDocument>
#include <QTextStream>
#include <QtAlgorithms>
#include <QTimer>

using namespace Utils;

namespace QmlJS {

QMLJS_EXPORT Q_LOGGING_CATEGORY(qmljsLog, "qtc.qmljs.common", QtWarningMsg)

/*!
    \class QmlJS::ModelManagerInterface
    \brief The ModelManagerInterface class acts as an interface to the
    global state of the QmlJS code model.
    \sa QmlJS::Document QmlJS::Snapshot QmlJSTools::Internal::ModelManager

    The ModelManagerInterface is an interface for global state and actions in
    the QmlJS code model. It is implemented by \l{QmlJSTools::Internal::ModelManager}
    and the instance can be accessed through ModelManagerInterface::instance().

    One of its primary concerns is to keep the Snapshots it
    maintains up to date by parsing documents and finding QML modules.

    It has a Snapshot that contains only valid Documents,
    accessible through ModelManagerInterface::snapshot() and a Snapshot with
    potentially more recent, but invalid documents that is exposed through
    ModelManagerInterface::newestSnapshot().
*/

static ModelManagerInterface *g_instance = nullptr;
static QMutex g_instanceMutex;
static const char *qtQuickUISuffix = "ui.qml";

static void maybeAddPath(ViewerContext &context, const FilePath &path)
{
    if (!path.isEmpty() && (context.paths.count(path) <= 0))
        context.paths.insert(path);
}

static FilePaths environmentImportPaths()
{
    FilePaths paths;

    const QStringList importPaths = QString::fromLocal8Bit(qgetenv("QML_IMPORT_PATH")).split(
        Utils::HostOsInfo::pathListSeparator(), Qt::SkipEmptyParts);

    for (const QString &path : importPaths) {
        const FilePath canonicalPath = FilePath::fromString(path).canonicalPath();
        if (!canonicalPath.isEmpty() && !paths.contains(canonicalPath))
            paths.append(canonicalPath);
    }

    return paths;
}

class ModelManagerInterface::Private
{
public:
    Private(ModelManagerInterface *q)
        : q(q)
        , m_syncedData(environmentImportPaths())
        , m_pluginDumper(new PluginDumper(q))
    {}

    ModelManagerInterface * const q;

    void joinAllThreads(bool cancelOnWait = false);
    void iterateQrcFiles(ProjectBase *project,
                         QrcResourceSelector resources,
                         const std::function<void(Utils::QrcParser::ConstPtr)> &callback);
    ViewerContext getVContext(const ViewerContext &vCtx, const Document::Ptr &doc, bool limitToProject) const;

    struct SyncedData
    {
        SyncedData(const Utils::FilePaths &defaultImportPaths);
        QmlJS::Snapshot m_validSnapshot;
        QmlJS::Snapshot m_newestSnapshot;
        PathsAndLanguages m_allImportPaths;
        Utils::FilePaths m_applicationPaths;
        Utils::FilePaths m_defaultImportPaths;
        QmlJS::QmlLanguageBundles m_activeBundles;
        QmlJS::QmlLanguageBundles m_extendedBundles;
        QHash<Dialect, QmlJS::ViewerContext> m_defaultVContexts;
        bool m_shouldScanImports = false;
        QSet<Utils::FilePath> m_scannedPaths;
        ProjectBase *m_defaultProject = nullptr;
        ProjectInfo m_defaultProjectInfo;
        QHash<ProjectBase *, ProjectInfo> m_projects;
        QMultiHash<Utils::FilePath, ProjectBase *> m_fileToProject;
    };
    Utils::SynchronizedValue<SyncedData> m_syncedData;

    QTimer *m_updateCppQmlTypesTimer = nullptr;
    QTimer *m_asyncResetTimer = nullptr;
    QHash<QString, QPair<CPlusPlus::Document::Ptr, bool>> m_queuedCppDocuments;
    QFuture<void> m_cppQmlTypesUpdater;
    Utils::QrcCache m_qrcCache;
    QHash<Utils::FilePath, QString> m_qrcContents;

    struct SyncedCppData
    {
        CppDataHash m_cppDataHash;
        QHash<QString, QList<CPlusPlus::Document::Ptr>> m_cppDeclarationFiles;
    };
    Utils::SynchronizedValue<SyncedCppData> m_syncedCppData;

    PluginDumper *m_pluginDumper = nullptr;

    mutable QMutex m_futuresMutex;
    Utils::FutureSynchronizer m_futureSynchronizer;

    bool m_indexerDisabled = false;
    QThreadPool m_threadPool;

    Utils::FilePaths importPathsNames(const SyncedData &lockedData) const;

    static bool findNewQmlApplicationInPath(
        const Utils::FilePath &path,
        const Snapshot &snapshot,
        ModelManagerInterface *modelManager,
        QSet<Utils::FilePath> *newLibraries,
        Utils::SynchronizedValue<SyncedData>::unique_lock &lock);

    static void findNewLibraryImports(const Document::Ptr &doc,
                                      const Snapshot &snapshot,
                                      ModelManagerInterface *modelManager,
                                      Utils::FilePaths *importedFiles,
                                      QSet<Utils::FilePath> *scannedPaths,
                                      QSet<Utils::FilePath> *newLibraries,
                                      Utils::SynchronizedValue<SyncedData>::unique_lock *lock);

    static bool findNewQmlLibraryInPath(const Utils::FilePath &path,
                                        const Snapshot &snapshot,
                                        ModelManagerInterface *modelManager,
                                        Utils::FilePaths *importedFiles,
                                        QSet<Utils::FilePath> *scannedPaths,
                                        QSet<Utils::FilePath> *newLibraries,
                                        bool ignoreMissing,
                                        Utils::SynchronizedValue<SyncedData>::unique_lock *lock);

    static void updateCppQmlTypes(QPromise<void> &promise, ModelManagerInterface *qmlModelManager,
                                  const CPlusPlus::Snapshot &snapshot,
                                  const QHash<QString, QPair<CPlusPlus::Document::Ptr, bool>> &documents);

    void updateLibraryInfo(const Utils::FilePath &path,
                           const QmlJS::LibraryInfo &info,
                           Utils::SynchronizedValue<SyncedData>::unique_lock &lock);
};

ModelManagerInterface::ModelManagerInterface(QObject *parent)
    : QObject(parent), d(new Private(this))
{
    d->m_threadPool.setMaxThreadCount(4);
    d->m_futureSynchronizer.setCancelOnWait(false);
    d->m_indexerDisabled = qEnvironmentVariableIsSet("QTC_NO_QML_CODE_INDEXER")
                           || qEnvironmentVariableIsSet("QTC_NO_CODE_INDEXER");

    d->m_updateCppQmlTypesTimer = new QTimer(this);
    const int second = 1000;
    d->m_updateCppQmlTypesTimer->setInterval(second);
    d->m_updateCppQmlTypesTimer->setSingleShot(true);
    connect(d->m_updateCppQmlTypesTimer, &QTimer::timeout,
            this, &ModelManagerInterface::startCppQmlTypeUpdate);

    d->m_asyncResetTimer = new QTimer(this);
    const int fifteenSeconds = 15000;
    d->m_asyncResetTimer->setInterval(fifteenSeconds);
    d->m_asyncResetTimer->setSingleShot(true);
    connect(d->m_asyncResetTimer, &QTimer::timeout, this, &ModelManagerInterface::resetCodeModel);

    qRegisterMetaType<QmlJS::Document::Ptr>("QmlJS::Document::Ptr");
    qRegisterMetaType<QmlJS::LibraryInfo>("QmlJS::LibraryInfo");
    qRegisterMetaType<QmlJS::Dialect>("QmlJS::Dialect");
    qRegisterMetaType<QmlJS::PathAndLanguage>("QmlJS::PathAndLanguage");
    qRegisterMetaType<QmlJS::PathsAndLanguages>("QmlJS::PathsAndLanguages");

    d->m_syncedData.write([](Private::SyncedData &ld) {
        ld.m_defaultProjectInfo.qtQmlPath = FilePath::fromUserInput(
            QLibraryInfo::path(QLibraryInfo::Qml2ImportsPath));
        ld.m_defaultProjectInfo.qmllsPath
            = ModelManagerInterface::qmllsForBinPath(FilePath::fromUserInput(QLibraryInfo::path(
                                                         QLibraryInfo::BinariesPath)),
                                                     QLibraryInfo::version());
        ld.m_defaultProjectInfo.qtVersionString = QLibraryInfo::version().toString();
    });

    updateImportPaths();

    QMutexLocker locker(&g_instanceMutex);
    Q_ASSERT(! g_instance);
    g_instance = this;
}

ModelManagerInterface::~ModelManagerInterface()
{
    Q_ASSERT(g_instance == this);
    d->m_cppQmlTypesUpdater.cancel();
    d->m_cppQmlTypesUpdater.waitForFinished();

    while (true) {
        d->joinAllThreads(true);
        // Keep these 2 mutexes in the same order as inside instanceForFuture()
        QMutexLocker instanceLocker(&g_instanceMutex);
        QMutexLocker futureLocker(&d->m_futuresMutex);
        if (d->m_futureSynchronizer.isEmpty()) {
            g_instance = nullptr;
            return;
        }
    }
}

static QHash<QString, Dialect> defaultLanguageMapping()
{
    static QHash<QString, Dialect> res{
        {QLatin1String("mjs"), Dialect::JavaScript},
        {QLatin1String("js"), Dialect::JavaScript},
        {QLatin1String("qml"), Dialect::Qml},
        {QLatin1String("qmltypes"), Dialect::QmlTypeInfo},
        {QLatin1String("qmlproject"), Dialect::QmlProject},
        {QLatin1String("json"), Dialect::Json},
        {QLatin1String("qbs"), Dialect::QmlQbs},
        {QLatin1String(qtQuickUISuffix), Dialect::QmlQtQuick2Ui}
    };
    return res;
}

Dialect ModelManagerInterface::guessLanguageOfFile(const FilePath &fileName)
{
    QHash<QString, Dialect> lMapping;
    if (instance())
        lMapping = instance()->languageForSuffix();
    else
        lMapping = defaultLanguageMapping();
    QString fileSuffix = fileName.suffix();

    /*
     * I was reluctant to use complete suffix in all cases, because it is a huge
     * change in behaivour. But in case of .qml this should be safe.
     */

    if (fileSuffix == QLatin1String("qml"))
        fileSuffix = fileName.completeSuffix();

    return lMapping.value(fileSuffix, Dialect::NoLanguage);
}

QStringList ModelManagerInterface::globPatternsForLanguages(const QList<Dialect> &languages)
{
    QStringList patterns;
    const QHash<QString, Dialect> lMapping =
            instance() ? instance()->languageForSuffix() : defaultLanguageMapping();
    for (auto i = lMapping.cbegin(), end = lMapping.cend(); i != end; ++i) {
        if (languages.contains(i.value()))
            patterns << QLatin1String("*.") + i.key();
    }
    return patterns;
}

ModelManagerInterface *ModelManagerInterface::instance()
{
    return g_instance;
}

// If the returned instance is not null, it's guaranteed that it will be valid at least as long
// as the passed QFuture object isn't finished.
ModelManagerInterface *ModelManagerInterface::instanceForFuture(const QFuture<void> &future)
{
    QMutexLocker locker(&g_instanceMutex);
    if (g_instance)
        g_instance->addFuture(future);
    return g_instance;
}
void ModelManagerInterface::writeWarning(const QString &msg)
{
    if (ModelManagerInterface *i = instance())
        i->writeMessageInternal(msg);
    else
        qCWarning(qmljsLog) << msg;
}

ModelManagerInterface::WorkingCopy ModelManagerInterface::workingCopy()
{
    if (ModelManagerInterface *i = instance())
        return i->workingCopyInternal();
    return WorkingCopy();
}

FilePath ModelManagerInterface::qmllsForBinPath(const FilePath &binPath, const QVersionNumber &version)
{
    if (version < QVersionNumber(6,4,0))
        return {};
    return binPath.pathAppended("qmlls").withExecutableSuffix();
}

FilePath ModelManagerInterface::qmlformatForBinPath(const FilePath &binPath, const QVersionNumber &version)
{
    if (version < QVersionNumber(6,2,0))
        return {};
    return binPath.pathAppended("qmlformat").withExecutableSuffix();
}

void ModelManagerInterface::activateScan()
{
    const bool shouldScan = d->m_syncedData.update([](Private::SyncedData &sd) {
        if (!sd.m_shouldScanImports) {
            sd.m_shouldScanImports = true;
            return true;
        }
        return false;
    });

    if (shouldScan)
        updateImportPaths();
}

QHash<QString, Dialect> ModelManagerInterface::languageForSuffix() const
{
    return defaultLanguageMapping();
}

void ModelManagerInterface::writeMessageInternal(const QString &msg) const
{
    qCDebug(qmljsLog) << msg;
}

ModelManagerInterface::WorkingCopy ModelManagerInterface::workingCopyInternal() const
{
    ModelManagerInterface::WorkingCopy res;
    return res;
}

void ModelManagerInterface::addTaskInternal(const QFuture<void> &result, const QString &msg,
                                            const Utils::Id taskId) const
{
    Q_UNUSED(result)
    qCDebug(qmljsLog) << "started " << taskId << " " << msg;
}

void ModelManagerInterface::loadQmlTypeDescriptionsInternal(
    const QString &resourcePath,
    CppQmlTypesLoader::BuiltinObjects &defaultQtObjects,
    CppQmlTypesLoader::BuiltinObjects &defaultLibraryObjects)
{
    const QDir typeFileDir(resourcePath + QLatin1String("/qml-type-descriptions"));
    const QStringList qmlTypesExtensions = QStringList("*.qmltypes");
    QFileInfoList qmlTypesFiles = typeFileDir.entryInfoList(
                qmlTypesExtensions,
                QDir::Files,
                QDir::Name);

    QStringList errors;
    QStringList warnings;

    // filter out the actual Qt builtins
    for (int i = 0; i < qmlTypesFiles.size(); ++i) {
        if (qmlTypesFiles.at(i).baseName() == QLatin1String("builtins")) {
            QFileInfoList list;
            list.append(qmlTypesFiles.at(i));
            defaultQtObjects = CppQmlTypesLoader::loadQmlTypes(list, &errors, &warnings);
            qmlTypesFiles.removeAt(i);
            break;
        }
    }

    // load the fallbacks for libraries
    const CppQmlTypesLoader::BuiltinObjects objs =
            CppQmlTypesLoader::loadQmlTypes(qmlTypesFiles, &errors, &warnings);
    for (auto it = objs.cbegin(); it != objs.cend(); ++it)
        defaultLibraryObjects.insert(it.key(), it.value());

    for (const QString &error : std::as_const(errors))
        writeMessageInternal(error);
    for (const QString &warning : std::as_const(warnings))
        writeMessageInternal(warning);
}

void ModelManagerInterface::setDefaultProject(const ModelManagerInterface::ProjectInfo &pInfo,
                                              ProjectBase *p)
{
    d->m_syncedData.write([p, pInfo](Private::SyncedData &sd) {
        sd.m_defaultProject = p;
        sd.m_defaultProjectInfo = pInfo;
    });
}

void ModelManagerInterface::cancelAllThreads()
{
    d->m_cppQmlTypesUpdater.cancel();
    // Don't execute the scheduled updates for the old session anymore
    d->m_updateCppQmlTypesTimer->stop();
    d->m_asyncResetTimer->stop();
    QMutexLocker locker(&d->m_futuresMutex);
    d->m_futureSynchronizer.cancelAllFutures();
}

void ModelManagerInterface::waitForFinished()
{
    d->m_futureSynchronizer.waitForFinished();
}

Snapshot ModelManagerInterface::snapshot() const
{
    return d->m_syncedData.readLocked()->m_validSnapshot;
}

Snapshot ModelManagerInterface::newestSnapshot() const
{
    return d->m_syncedData.readLocked()->m_newestSnapshot;
}

QThreadPool *ModelManagerInterface::threadPool()
{
    return &d->m_threadPool;
}

QSet<FilePath> ModelManagerInterface::scannedPaths() const
{
    return d->m_syncedData.readLocked()->m_scannedPaths;
}

void ModelManagerInterface::removeFromScannedPaths(const PathsAndLanguages &pathsAndLanguages)
{
    d->m_syncedData.write([&pathsAndLanguages](Private::SyncedData &sd) {
        for (const PathAndLanguage &path : pathsAndLanguages)
            sd.m_scannedPaths.remove(path.path());
    });
}

void ModelManagerInterface::updateSourceFiles(const FilePaths &files,
                                              bool emitDocumentOnDiskChanged)
{
    if (d->m_indexerDisabled)
        return;
    refreshSourceFiles(files, emitDocumentOnDiskChanged);
}

QFuture<void> ModelManagerInterface::refreshSourceFiles(const FilePaths &sourceFiles,
                                                        bool emitDocumentOnDiskChanged)
{
    if (sourceFiles.isEmpty())
        return QFuture<void>();

    QFuture<void> result = Utils::asyncRun(&d->m_threadPool, &ModelManagerInterface::parse,
                                           workingCopyInternal(), sourceFiles, this,
                                           Dialect(Dialect::Qml), emitDocumentOnDiskChanged);
    addFuture(result);

    if (sourceFiles.count() > 1)
         addTaskInternal(result, Tr::tr("Parsing QML Files"), Constants::TASK_INDEX);

    bool scan = d->m_syncedData.update([&sourceFiles](Private::SyncedData &sd) {
        if (sourceFiles.count() > 1 && !sd.m_shouldScanImports) {
            if (!sd.m_shouldScanImports) {
                sd.m_shouldScanImports = true;
                return true;
            }
        }
        return false;
    });

    if (scan)
         updateImportPaths();

    return result;
}

void ModelManagerInterface::fileChangedOnDisk(const FilePath &path)
{
    addFuture(Utils::asyncRun(&d->m_threadPool, &ModelManagerInterface::parse, workingCopyInternal(),
                              FilePaths({path}), this, Dialect(Dialect::AnyLanguage), true));
}

void ModelManagerInterface::removeFiles(const FilePaths &files)
{
    emit aboutToRemoveFiles(files);

    d->m_syncedData.write([&files](Private::SyncedData &sd) {
        for (const FilePath &file : files) {
            sd.m_validSnapshot.remove(file);
            sd.m_newestSnapshot.remove(file);
        }
    });
}

namespace {
bool pInfoLessThanActive(const ModelManagerInterface::ProjectInfo &p1,
                         const ModelManagerInterface::ProjectInfo &p2)
{
    FilePaths s1 = p1.activeResourceFiles;
    FilePaths s2 = p2.activeResourceFiles;
    if (s1.size() < s2.size())
        return true;
    if (s1.size() > s2.size())
        return false;
    for (int i = 0; i < s1.size(); ++i) {
        if (s1.at(i) < s2.at(i))
            return true;
        if (s1.at(i) > s2.at(i))
            return false;
    }
    return false;
}

bool pInfoLessThanAll(const ModelManagerInterface::ProjectInfo &p1,
                      const ModelManagerInterface::ProjectInfo &p2)
{
    FilePaths s1 = p1.allResourceFiles;
    FilePaths s2 = p2.allResourceFiles;
    if (s1.size() < s2.size())
        return true;
    if (s1.size() > s2.size())
        return false;
    for (int i = 0; i < s1.size(); ++i) {
        if (s1.at(i) < s2.at(i))
            return true;
        if (s1.at(i) > s2.at(i))
            return false;
    }
    return false;
}

bool pInfoLessThanImports(const ModelManagerInterface::ProjectInfo &p1,
                          const ModelManagerInterface::ProjectInfo &p2)
{
    if (p1.qtQmlPath < p2.qtQmlPath)
        return true;
    if (p1.qtQmlPath > p2.qtQmlPath)
        return false;
    if (p1.qmllsPath < p2.qmllsPath)
        return true;
    if (p1.qmllsPath > p2.qmllsPath)
        return false;
    const PathsAndLanguages &s1 = p1.importPaths;
    const PathsAndLanguages &s2 = p2.importPaths;
    if (s1.size() < s2.size())
        return true;
    if (s1.size() > s2.size())
        return false;
    for (int i = 0; i < s1.size(); ++i) {
        if (s1.at(i) < s2.at(i))
            return true;
        if (s2.at(i) < s1.at(i))
            return false;
    }
    return false;
}

}

inline void combine(QSet<FilePath> &set, const FilePaths &list)
{
    for (const FilePath &path : list)
        set.insert(path);
}

static QSet<FilePath> generatedQrc(
    const QList<ModelManagerInterface::ProjectInfo> &projectInfos)
{
    QSet<FilePath> res;
    for (const ModelManagerInterface::ProjectInfo &pInfo : projectInfos) {
        combine(res, pInfo.generatedQrcFiles);
    }
    return res;
}

void ModelManagerInterface::Private::iterateQrcFiles(
        ProjectBase *project, QrcResourceSelector resources,
        const std::function<void(QrcParser::ConstPtr)> &callback)
{
    QList<ProjectInfo> pInfos;
    if (project) {
        pInfos.append(q->projectInfo(project));
    } else {
        pInfos = q->projectInfos();
        if (resources == ActiveQrcResources) // make the result predictable
            Utils::sort(pInfos, &pInfoLessThanActive);
        else
            Utils::sort(pInfos, &pInfoLessThanAll);
    }

    QSet<FilePath> allQrcs = generatedQrc(pInfos);

    for (const ModelManagerInterface::ProjectInfo &pInfo : std::as_const(pInfos)) {
        if (resources == ActiveQrcResources)
            combine(allQrcs, pInfo.activeResourceFiles);
        else
            combine(allQrcs, pInfo.allResourceFiles);
    }

    for (const FilePath &qrcFilePath : std::as_const(allQrcs)) {
        QrcParser::ConstPtr qrcFile = m_qrcCache.parsedPath(qrcFilePath);
        if (!qrcFile)
            continue;
        callback(qrcFile);
    }
}

QStringList ModelManagerInterface::qrcPathsForFile(const FilePath &file,
                                                   const QLocale *locale,
                                                   ProjectBase *project,
                                                   QrcResourceSelector resources)
{
    QStringList res;
    d->iterateQrcFiles(project, resources, [&](const QrcParser::ConstPtr &qrcFile) {
        qrcFile->collectResourceFilesForSourceFile(file, &res, locale);
    });
    return res;
}

FilePaths ModelManagerInterface::filesAtQrcPath(const QString &path, const QLocale *locale,
                                                ProjectBase *project,
                                                QrcResourceSelector resources)
{
    QString normPath = QrcParser::normalizedQrcFilePath(path);
    FilePaths res;
    d->iterateQrcFiles(project, resources, [&](const QrcParser::ConstPtr &qrcFile) {
        qrcFile->collectFilesAtPath(normPath, &res, locale);
    });
    return res;
}

QMap<QString, FilePaths> ModelManagerInterface::filesInQrcPath(const QString &path,
                                                               const QLocale *locale,
                                                               ProjectBase *project,
                                                               bool addDirs,
                                                               QrcResourceSelector resources)
{
    QString normPath = QrcParser::normalizedQrcDirectoryPath(path);
    QMap<QString, FilePaths> res;
    d->iterateQrcFiles(project, resources, [&](const QrcParser::ConstPtr &qrcFile) {
        qrcFile->collectFilesInPath(normPath, &res, addDirs, locale);
    });
    return res;
}

QList<ModelManagerInterface::ProjectInfo> ModelManagerInterface::projectInfos() const
{
    return d->m_syncedData.readLocked()->m_projects.values();
}

bool ModelManagerInterface::containsProject(ProjectBase *project) const
{
    return d->m_syncedData.readLocked()->m_projects.contains(project);
}

ModelManagerInterface::ProjectInfo ModelManagerInterface::projectInfo(ProjectBase *project) const
{
    return d->m_syncedData.readLocked()->m_projects.value(project);
}

void ModelManagerInterface::updateProjectInfo(const ProjectInfo &pinfo, ProjectBase *p)
{
    if (pinfo.project.isNull() || !p || d->m_indexerDisabled)
        return;

    Snapshot snapshot;
    ProjectInfo oldInfo;

    d->m_syncedData.write([&oldInfo, &snapshot, p, &pinfo](Private::SyncedData &sd) {
        ProjectInfo &storedInfo = sd.m_projects[p];
        oldInfo = storedInfo;
        storedInfo = pinfo;
        if (p == sd.m_defaultProject)
            sd.m_defaultProjectInfo = pinfo;
        snapshot = sd.m_validSnapshot;
    });

    if (oldInfo.qmlDumpPath != pinfo.qmlDumpPath
            || oldInfo.qmlDumpEnvironment != pinfo.qmlDumpEnvironment) {
        d->m_pluginDumper->scheduleRedumpPlugins();
    }


    updateImportPaths();

    // remove files that are no longer in the project and have been deleted
    FilePaths deletedFiles;
    for (const FilePath &oldFile : std::as_const(oldInfo.sourceFiles)) {
        if (snapshot.document(oldFile) && !pinfo.sourceFiles.contains(oldFile)
            && !oldFile.exists()) {
            deletedFiles += oldFile;
        }
    }
    removeFiles(deletedFiles);

    FilePaths newFiles;

    d->m_syncedData.write([p, &pinfo, &deletedFiles, &snapshot, &newFiles](Private::SyncedData &sd) {
        for (const FilePath &oldFile : std::as_const(deletedFiles))
            sd.m_fileToProject.remove(oldFile, p);

        // parse any files not yet in the snapshot
        for (const FilePath &file : std::as_const(pinfo.sourceFiles)) {
            if (!sd.m_fileToProject.contains(file, p))
                sd.m_fileToProject.insert(file, p);
            if (!snapshot.document(file))
                newFiles += file;
        }
    });

    updateSourceFiles(newFiles, false);

    // update qrc cache
    d->m_qrcContents = pinfo.resourceFileContents;
    for (const FilePath &newQrc : std::as_const(pinfo.allResourceFiles))
        d->m_qrcCache.addPath(newQrc, d->m_qrcContents.value(newQrc));
    for (const FilePath &newQrc : pinfo.generatedQrcFiles)
        d->m_qrcCache.addPath(newQrc, d->m_qrcContents.value(newQrc));
    for (const FilePath &oldQrc : std::as_const(oldInfo.allResourceFiles))
        d->m_qrcCache.removePath(oldQrc);

    d->m_pluginDumper->loadBuiltinTypes(pinfo);
    emit projectInfoUpdated(pinfo);
}


void ModelManagerInterface::removeProjectInfo(ProjectBase *project)
{
    ProjectInfo info;
    info.sourceFiles.clear();
    // update with an empty project info to clear data
    updateProjectInfo(info, project);

    d->m_syncedData.write([project](Private::SyncedData &ld) { ld.m_projects.remove(project); });
}

/*!
    Returns project info with summarized info for \a path

    \note Project pointer will be empty
 */
ModelManagerInterface::ProjectInfo ModelManagerInterface::projectInfoForPath(
    const FilePath &path) const
{
    ProjectInfo res;
    const auto allProjectInfos = allProjectInfosForPath(path);
    for (const ProjectInfo &pInfo : allProjectInfos) {
        if (res.qtQmlPath.isEmpty()) {
            res.qtQmlPath = pInfo.qtQmlPath;
            res.qtVersionString = pInfo.qtVersionString;
        }
        if (res.qmllsPath.isEmpty())
            res.qmllsPath = pInfo.qmllsPath;
        res.applicationDirectories.append(pInfo.applicationDirectories);
        for (const auto &importPath : pInfo.importPaths)
            res.importPaths.maybeInsert(importPath);
        auto end = pInfo.moduleMappings.cend();
        for (auto it = pInfo.moduleMappings.cbegin(); it != end; ++it)
            res.moduleMappings.insert(it.key(), it.value());
    }
    res.applicationDirectories = Utils::filteredUnique(res.applicationDirectories);
    return res;
}

/*!
    Returns list of project infos for \a path
 */
QList<ModelManagerInterface::ProjectInfo> ModelManagerInterface::allProjectInfosForPath(
    const FilePath &path) const
{
    QList<ProjectBase *> projects = d->m_syncedData.get([&path](const Private::SyncedData &sd) {
        auto projects = sd.m_fileToProject.values(path);
        if (projects.isEmpty())
            projects = sd.m_fileToProject.values(path.canonicalPath());
        return projects;
    });

    QList<ProjectInfo> infos;
    for (ProjectBase *project : std::as_const(projects)) {
        ProjectInfo info = projectInfo(project);
        if (!info.project.isNull())
            infos.append(info);
    }
    if (infos.isEmpty()) {
        return {d->m_syncedData.readLocked()->m_defaultProjectInfo};
    }
    std::sort(infos.begin(), infos.end(), &pInfoLessThanImports);
    return infos;
}

void ModelManagerInterface::emitDocumentChangedOnDisk(Document::Ptr doc)
{
    emit documentChangedOnDisk(std::move(doc));
}

void ModelManagerInterface::updateQrcFile(const FilePath &path)
{
    d->m_qrcCache.updatePath(path, d->m_qrcContents.value(path));
}

void ModelManagerInterface::updateDocument(const Document::Ptr &doc)
{
    d->m_syncedData.write([&doc](Private::SyncedData &sd) {
        sd.m_validSnapshot.insert(doc);
        sd.m_newestSnapshot.insert(doc, true);
    });

    emit documentUpdated(doc);
}

void ModelManagerInterface::Private::updateLibraryInfo(
    const FilePath &path,
    const LibraryInfo &info,
    SynchronizedValue<Private::SyncedData>::unique_lock &lock)
{
    if (!info.pluginTypeInfoError().isEmpty())
        qCDebug(qmljsLog) << "Dumping errors for " << path << ":" << info.pluginTypeInfoError();

    lock->m_validSnapshot.insertLibraryInfo(path, info);
    lock->m_newestSnapshot.insertLibraryInfo(path, info);

    // only emit if we got new useful information
    if (info.isValid())
        emit q->libraryInfoUpdated(path, info);
}

void ModelManagerInterface::updateLibraryInfo(const FilePath &path, const LibraryInfo &info)
{
    SynchronizedValue<Private::SyncedData>::unique_lock lock = d->m_syncedData.writeLocked();
    d->updateLibraryInfo(path, info, lock);
}

static FilePaths filesInDirectoryForLanguages(const FilePath &path,
                                                           const QList<Dialect> &languages)
{
    const QStringList pattern = ModelManagerInterface::globPatternsForLanguages(languages);
    FilePaths files;

    for (const FilePath &p : path.dirEntries(FileFilter(pattern, DirFilterFlag::Files)))
        files.append(p.absoluteFilePath());

    return files;
}

static void findNewImplicitImports(const Document::Ptr &doc,
                                   const Snapshot &snapshot,
                                   FilePaths *importedFiles,
                                   QSet<FilePath> *scannedPaths)
{
    // scan files that could be implicitly imported
    // it's important we also do this for JS files, otherwise the isEmpty check will fail
    if (snapshot.documentsInDirectory(doc->path()).isEmpty()) {
        if (Utils::insert(*scannedPaths, doc->path())) {
            *importedFiles += filesInDirectoryForLanguages(doc->path(),
                                                           doc->language().companionLanguages());
        }
    }
}

static void findNewFileImports(const Document::Ptr &doc,
                               const Snapshot &snapshot,
                               FilePaths *importedFiles,
                               QSet<FilePath> *scannedPaths)
{
    // scan files and directories that are explicitly imported
    const auto imports = doc->bind()->imports();
    for (const ImportInfo &import : imports) {
        const QString &importName = import.path();
        FilePath importPath = FilePath::fromString(importName);
        if (import.type() == ImportType::File) {
            if (!snapshot.document(importPath))
                *importedFiles += importPath;
        } else if (import.type() == ImportType::Directory) {
            if (snapshot.documentsInDirectory(importPath).isEmpty()) {
                if (Utils::insert(*scannedPaths, importPath)) {
                    *importedFiles
                        += filesInDirectoryForLanguages(importPath,
                                                        doc->language().companionLanguages());
                }
            }
        } else if (import.type() == ImportType::QrcFile) {
            const FilePaths importPaths
                    = ModelManagerInterface::instance()->filesAtQrcPath(importName);
            for (const FilePath &importPath : importPaths) {
                if (!snapshot.document(importPath))
                    *importedFiles += importPath;
            }
        } else if (import.type() == ImportType::QrcDirectory) {
            const QMap<QString, FilePaths> files
                    = ModelManagerInterface::instance()->filesInQrcPath(importName);
            for (auto qrc = files.cbegin(), end = files.cend(); qrc != end; ++qrc) {
                if (ModelManagerInterface::guessLanguageOfFile(FilePath::fromString(qrc.key()))
                        .isQmlLikeOrJsLanguage()) {
                    for (const FilePath &sourceFilePath : qrc.value()) {
                        if (!snapshot.document(sourceFilePath))
                            *importedFiles += sourceFilePath;
                    }
                }
            }
        }
    }
}

enum class LibraryStatus {
    Accepted,
    Rejected,
    Unknown
};

static LibraryStatus libraryStatus(const FilePath &path,
                                   const Snapshot &snapshot,
                                   QSet<FilePath> *newLibraries)
{
    if (path.isEmpty())
        return LibraryStatus::Rejected;
    // if we know there is a library, done
    const LibraryInfo &existingInfo = snapshot.libraryInfo(path);
    if (existingInfo.isValid())
        return LibraryStatus::Accepted;
    if (newLibraries->contains(path))
        return LibraryStatus::Accepted;
    // if we looked at the path before, done
    return existingInfo.wasScanned()
            ? LibraryStatus::Rejected
            : LibraryStatus::Unknown;
}

bool ModelManagerInterface::Private::findNewQmlApplicationInPath(
    const FilePath &path,
    const Snapshot &snapshot,
    ModelManagerInterface *modelManager,
    QSet<FilePath> *newLibraries,
    SynchronizedValue<SyncedData>::unique_lock &lock)
{
    switch (libraryStatus(path, snapshot, newLibraries)) {
    case LibraryStatus::Accepted: return true;
    case LibraryStatus::Rejected: return false;
    default: break;
    }

    FilePath qmltypesFile;

    FilePaths qmlTypes = path.dirEntries(
        FileFilter(QStringList{"*.qmltypes"}, DirFilterFlag::Files));

    if (qmlTypes.isEmpty())
        return false;

    qmltypesFile = qmlTypes.first();

    LibraryInfo libraryInfo = LibraryInfo(qmltypesFile.toUrlishString());
    const FilePath libraryPath = path.absolutePath();
    newLibraries->insert(libraryPath);
    modelManager->d->updateLibraryInfo(path, libraryInfo, lock);
    lock.unlock();
    modelManager->loadPluginTypes(libraryPath.canonicalPath(), libraryPath, QString(), QString());
    lock.lock();
    return true;
}

bool ModelManagerInterface::Private::findNewQmlLibraryInPath(const FilePath &path,
                                                    const Snapshot &snapshot,
                                                    ModelManagerInterface *modelManager,
                                                    FilePaths *importedFiles,
                                                    QSet<FilePath> *scannedPaths,
                                                    QSet<FilePath> *newLibraries,
                                                    bool ignoreMissing,
                                                    SynchronizedValue<SyncedData>::unique_lock *lock)
{
    switch (libraryStatus(path, snapshot, newLibraries)) {
    case LibraryStatus::Accepted: return true;
    case LibraryStatus::Rejected: return false;
    default: break;
    }

    FilePath qmldirFile = path.pathAppended(QLatin1String("qmldir"));
    if (!qmldirFile.exists()) {
        if (!ignoreMissing) {
            LibraryInfo libraryInfo(LibraryInfo::NotFound);
            if (lock)
                modelManager->d->updateLibraryInfo(path, libraryInfo, *lock);
            else
                modelManager->updateLibraryInfo(path, libraryInfo);
        }
        return false;
    }

    if (Utils::HostOsInfo::isWindowsHost()) {
        // QTCREATORBUG-3402 - be case sensitive even here?
    }

    // found a new library!
    const Result<QByteArray> contents = qmldirFile.fileContents();
    if (!contents)
        return false;
    QString qmldirData = QString::fromUtf8(*contents);

    QmlDirParser qmldirParser;
    qmldirParser.parse(qmldirData);

    const FilePath libraryPath = qmldirFile.absolutePath();
    newLibraries->insert(libraryPath);
    if (lock)
        modelManager->d->updateLibraryInfo(libraryPath, LibraryInfo(qmldirParser), *lock);
    else
        modelManager->updateLibraryInfo(libraryPath, LibraryInfo(qmldirParser));

    if (lock) {
        lock->unlock();
        // This will call our locking functions again, so we have to unlock first.
        modelManager->loadPluginTypes(libraryPath.canonicalPath(),
                                      libraryPath,
                                      QString(),
                                      QString());
        lock->lock();
    } else {
        modelManager->loadPluginTypes(libraryPath.canonicalPath(),
                                      libraryPath,
                                      QString(),
                                      QString());
    }

    // scan the qml files in the library
    const auto components = qmldirParser.components();
    for (const QmlDirParser::Component &component : components) {
        if (!component.fileName.isEmpty()) {
            const FilePath componentFile = path.pathAppended(component.fileName);
            const FilePath path = componentFile.absolutePath().cleanPath();
            if (Utils::insert(*scannedPaths, path)) {
                *importedFiles += filesInDirectoryForLanguages(path, Dialect(Dialect::AnyLanguage)
                                                               .companionLanguages());
            }
        }
    }

    return true;
}

static FilePath modulePath(const ImportInfo &import, const FilePaths &paths)
{
    if (!import.version().isValid())
        return {};

    const FilePaths modPaths = modulePaths(import.name(), import.version().toString(), paths);
    return modPaths.value(0); // first is best match
}

void ModelManagerInterface::Private::findNewLibraryImports(const Document::Ptr &doc,
                                                  const Snapshot &snapshot,
                                                  ModelManagerInterface *modelManager,
                                                  FilePaths *importedFiles,
                                                  QSet<FilePath> *scannedPaths,
                                                  QSet<FilePath> *newLibraries,
                                                  SynchronizedValue<SyncedData>::unique_lock *lock)
{
    // scan current dir
    findNewQmlLibraryInPath(doc->path(),
                            snapshot,
                            modelManager,
                            importedFiles,
                            scannedPaths,
                            newLibraries,
                            false,
                            lock);

    // scan dir and lib imports
    const FilePaths importPaths = lock ? modelManager->d->importPathsNames(**lock)
                                       : modelManager->importPathsNames();
    const auto imports = doc->bind()->imports();
    for (const ImportInfo &import : imports) {
        switch (import.type()) {
        case ImportType::Directory:
            findNewQmlLibraryInPath(FilePath::fromString(import.path()),
                                    snapshot,
                                    modelManager,
                                    importedFiles,
                                    scannedPaths,
                                    newLibraries,
                                    false,
                                    lock);
            break;
        case ImportType::Library:
            findNewQmlLibraryInPath(modulePath(import, importPaths),
                                    snapshot,
                                    modelManager,
                                    importedFiles,
                                    scannedPaths,
                                    newLibraries,
                                    false,
                                    lock);
            break;
        default:
            break;
        }
    }
}

void ModelManagerInterface::parseLoop(QSet<FilePath> &scannedPaths,
                                      QSet<FilePath> &newLibraries,
                                      const WorkingCopy &workingCopy,
                                      FilePaths files,
                                      ModelManagerInterface *modelManager,
                                      Dialect mainLanguage,
                                      bool emitDocChangedOnDisk,
                                      const std::function<bool(qreal)> &reportProgress)
{
    for (int i = 0; i < files.size(); ++i) {
        if (!reportProgress(qreal(i) / files.size()))
            return;

        const FilePath fileName = files.at(i);

        Dialect language = guessLanguageOfFile(fileName);
        if (language == Dialect::NoLanguage) {
            if (fileName.endsWith(QLatin1String(".qrc")))
                modelManager->updateQrcFile(fileName);
            continue;
        }
        if (language == Dialect::Qml
                && (mainLanguage == Dialect::QmlQtQuick2))
            language = mainLanguage;
        if (language == Dialect::Qml && mainLanguage == Dialect::QmlQtQuick2Ui)
            language = Dialect::QmlQtQuick2;
        if (language == Dialect::QmlTypeInfo || language == Dialect::QmlProject)
            continue;
        QString contents;
        int documentRevision = 0;

        if (workingCopy.contains(fileName)) {
            QPair<QString, int> entry = workingCopy.get(fileName);
            contents = entry.first;
            documentRevision = entry.second;
        } else {
            const Result<QByteArray> fileContents = fileName.fileContents();
            if (fileContents) {
                QTextStream ins(*fileContents);
                contents = ins.readAll();
            } else {
                continue;
            }
        }

        Document::MutablePtr doc = Document::create(fileName, language);
        doc->setEditorRevision(documentRevision);
        doc->setSource(contents);
        doc->parse();

        // get list of referenced files not yet in snapshot or in directories already scanned
        FilePaths importedFiles;

        // update snapshot. requires synchronization, but significantly reduces amount of file
        // system queries for library imports because queries are cached in libraryInfo
        {
            // Make sure the snapshot is destroyed before updateDocument, so that we don't trigger
            // the copy-on-write mechanism on its internals.
            const Snapshot snapshot = modelManager->snapshot();

            findNewImplicitImports(doc, snapshot, &importedFiles, &scannedPaths);
            findNewFileImports(doc, snapshot, &importedFiles, &scannedPaths);

            Private::findNewLibraryImports(doc,
                                  snapshot,
                                  modelManager,
                                  &importedFiles,
                                  &scannedPaths,
                                  &newLibraries,
                                  nullptr);
        }

        // add new files to parse list
        for (const FilePath &file : std::as_const(importedFiles)) {
            if (!files.contains(file))
                files.append(file);
        }

        modelManager->updateDocument(doc);
        if (emitDocChangedOnDisk)
            modelManager->emitDocumentChangedOnDisk(doc);
    }
}

class FutureReporter
{
public:
    FutureReporter(QPromise<void> &promise, int multiplier, int base)
        : m_promise(promise), m_multiplier(multiplier), m_base(base)
    {}

    bool operator()(qreal val)
    {
        if (m_promise.isCanceled())
            return false;
        m_promise.setProgressValue(int(m_base + m_multiplier * val));
        return true;
    }
private:
    QPromise<void> &m_promise;
    int m_multiplier;
    int m_base;
};

void ModelManagerInterface::parse(QPromise<void> &promise,
                                  const WorkingCopy &workingCopy,
                                  FilePaths files,
                                  ModelManagerInterface *modelManager,
                                  Dialect mainLanguage,
                                  bool emitDocChangedOnDisk)
{
    const int progressMax = 100;
    FutureReporter reporter(promise, progressMax, 0);
    promise.setProgressRange(0, progressMax);

    // paths we have scanned for files and added to the files list
    QSet<FilePath> scannedPaths;
    // libraries we've found while scanning imports
    QSet<FilePath> newLibraries;
    parseLoop(scannedPaths, newLibraries, workingCopy, std::move(files), modelManager, mainLanguage,
              emitDocChangedOnDisk, reporter);
    promise.setProgressValue(progressMax);
}

struct ScanItem {
    FilePath path;
    int depth = 0;
    Dialect language = Dialect::AnyLanguage;
};

void ModelManagerInterface::importScan(const WorkingCopy &workingCopy,
                                       const PathsAndLanguages &paths,
                                       ModelManagerInterface *modelManager,
                                       bool emitDocChanged, bool libOnly, bool forceRescan)
{
    QPromise<void> promise;
    promise.start();
    importScanAsync(promise, workingCopy, paths, modelManager, emitDocChanged, libOnly, forceRescan);
}

void ModelManagerInterface::importScanAsync(QPromise<void> &promise, const WorkingCopy &workingCopy,
                                            const PathsAndLanguages &paths,
                                            ModelManagerInterface *modelManager,
                                            bool emitDocChanged, bool libOnly, bool forceRescan)
{
    // paths we have scanned for files and added to the files list
    QSet<FilePath> scannedPaths = modelManager->scannedPaths();

    // libraries we've found while scanning imports
    QSet<FilePath> newLibraries;

    QVector<ScanItem> pathsToScan;
    pathsToScan.reserve(paths.size());
    for (const auto &path : paths) {
        FilePath cPath = path.path().cleanPath();
        if (!forceRescan && !Utils::insert(scannedPaths, cPath))
            continue;
        pathsToScan.append({cPath, 0, path.language()});
    }

    const int maxScanDepth = 5;
    int progressRange = pathsToScan.size() * (1 << (2 + maxScanDepth));
    int totalWork = progressRange;
    int workDone = 0;
    promise.setProgressRange(0, progressRange); // update max length while iterating?
    const Snapshot snapshot = modelManager->snapshot();
    bool isCanceled = promise.isCanceled();
    while (!pathsToScan.isEmpty() && !isCanceled) {
        ScanItem toScan = pathsToScan.last();
        pathsToScan.pop_back();
        int pathBudget = (1 << (maxScanDepth + 2 - toScan.depth));
        if (forceRescan || !scannedPaths.contains(toScan.path)) {
            FilePaths importedFiles;
            if (forceRescan
                || (!Private::findNewQmlLibraryInPath(toScan.path,
                                             snapshot,
                                             modelManager,
                                             &importedFiles,
                                             &scannedPaths,
                                             &newLibraries,
                                             true,
                                             nullptr)
                    && !libOnly && snapshot.documentsInDirectory(toScan.path).isEmpty())) {
                importedFiles += filesInDirectoryForLanguages(toScan.path,
                                                              toScan.language.companionLanguages());
            }
            workDone += 1;
            promise.setProgressValue(progressRange * workDone / totalWork);
            if (!importedFiles.isEmpty()) {
                FutureReporter reporter(promise, progressRange * pathBudget / (4 * totalWork),
                                        progressRange * workDone / totalWork);
                parseLoop(scannedPaths, newLibraries, workingCopy, importedFiles, modelManager,
                          toScan.language, emitDocChanged, reporter); // run in parallel??
                importedFiles.clear();
            }
            workDone += pathBudget / 4 - 1;
            promise.setProgressValue(progressRange * workDone / totalWork);
        } else {
            workDone += pathBudget / 4;
        }
        // always descend tree, as we might have just scanned with a smaller depth
        if (toScan.depth < maxScanDepth) {
            FilePath dir = toScan.path;
            const FilePaths subDirs = dir.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
            workDone += 1;
            totalWork += pathBudget / 2 * subDirs.size() - pathBudget * 3 / 4 + 1;
            for (const FilePath &path : subDirs)
                pathsToScan.append({path.absoluteFilePath(), toScan.depth + 1, toScan.language});
        } else {
            workDone += pathBudget * 3 / 4;
        }
        promise.setProgressValue(progressRange * workDone / totalWork);
        isCanceled = promise.isCanceled();
    }
    promise.setProgressValue(progressRange);
    if (isCanceled) {
        // assume no work has been done
        modelManager->removeFromScannedPaths(paths);
    }
}

FilePaths ModelManagerInterface::Private::importPathsNames(const SyncedData &lockedData) const
{
    FilePaths names;
    names.reserve(lockedData.m_allImportPaths.size());
    for (const PathAndLanguage &x : lockedData.m_allImportPaths)
        names << x.path();
    return names;
}

FilePaths ModelManagerInterface::importPathsNames() const
{
    return d->importPathsNames(*d->m_syncedData.readLocked());
}

QmlLanguageBundles ModelManagerInterface::activeBundles() const
{
    return d->m_syncedData.readLocked()->m_activeBundles;
}

QmlLanguageBundles ModelManagerInterface::extendedBundles() const
{
    return d->m_syncedData.readLocked()->m_extendedBundles;
}

void ModelManagerInterface::maybeScan(const PathsAndLanguages &importPaths)
{
    if (d->m_indexerDisabled)
        return;
    PathsAndLanguages pathToScan;
    d->m_syncedData.write([&pathToScan, &importPaths](Private::SyncedData &sd) {
        for (const PathAndLanguage &importPath : importPaths)
            if (!sd.m_scannedPaths.contains(importPath.path()))
                pathToScan.maybeInsert(importPath);
    });

    if (pathToScan.length() >= 1) {
        QFuture<void> result = Utils::asyncRun(&d->m_threadPool,
                                               &ModelManagerInterface::importScanAsync,
                                               workingCopyInternal(), pathToScan,
                                               this, true, true, false);
        addFuture(result);
        addTaskInternal(result, Tr::tr("Scanning QML Imports"), Constants::TASK_IMPORT_SCAN);
    }
}

static FilePaths minimalPrefixPaths(const FilePaths &paths)
{
    if (paths.isEmpty())
        return {};

    FilePaths sortedPaths = Utils::sorted(
        Utils::filtered(paths, [](const FilePath &p) { return !p.isRootPath(); }));

    auto it = std::unique(
        sortedPaths.begin(), sortedPaths.end(), [](const FilePath &a, const FilePath &b) {
            return a == b || b.isChildOf(a);
        });
    sortedPaths.erase(it, sortedPaths.end());

    return sortedPaths;
}

void ModelManagerInterface::updateImportPaths()
{
    if (d->m_indexerDisabled)
        return;

    PathsAndLanguages allImportPaths;
    FilePaths importedFiles;

    SynchronizedValue<Private::SyncedData>::unique_lock lock = d->m_syncedData.writeLocked();

    FilePaths allApplicationDirectories;
    QmlLanguageBundles activeBundles;
    QmlLanguageBundles extendedBundles;

    for (const ProjectInfo &pInfo : std::as_const(lock->m_projects)) {
        for (const auto &importPath : pInfo.importPaths) {
            const FilePath canonicalPath = importPath.path().canonicalPath();
            if (!canonicalPath.isEmpty())
                allImportPaths.maybeInsert(canonicalPath, importPath.language());
        }
        allApplicationDirectories.append(pInfo.applicationDirectories);
    }

    for (const ViewerContext &vContext : std::as_const(lock->m_defaultVContexts)) {
        for (const FilePath &path : vContext.paths)
            allImportPaths.maybeInsert(path, vContext.language);
        allApplicationDirectories.append(vContext.applicationDirectories);
    }

    for (const ProjectInfo &pInfo : std::as_const(lock->m_projects)) {
        activeBundles.mergeLanguageBundles(pInfo.activeBundle);
        const auto languages = pInfo.activeBundle.languages();
        for (Dialect l : languages) {
            const auto paths = pInfo.activeBundle.bundleForLanguage(l).searchPaths().stringList();
            for (const QString &path : paths) {
                const QString canonicalPath = QFileInfo(path).canonicalFilePath();
                if (!canonicalPath.isEmpty())
                    allImportPaths.maybeInsert(FilePath::fromString(canonicalPath), l);
            }
        }
    }

    for (const ProjectInfo &pInfo : std::as_const(lock->m_projects)) {
        if (!pInfo.qtQmlPath.isEmpty())
            allImportPaths.maybeInsert(pInfo.qtQmlPath, Dialect::QmlQtQuick2);
    }
    const FilePath pathAtt = lock->m_defaultProjectInfo.qtQmlPath;
    if (!pathAtt.isEmpty())
        allImportPaths.maybeInsert(pathAtt, Dialect::QmlQtQuick2);
    for (const auto &importPath : lock->m_defaultProjectInfo.importPaths) {
        allImportPaths.maybeInsert(importPath);
    }
    for (const FilePath &path : std::as_const(lock->m_defaultImportPaths))
        allImportPaths.maybeInsert(path, Dialect::Qml);
    allImportPaths.compact();
    allApplicationDirectories = Utils::filteredUnique(allApplicationDirectories);

    lock->m_allImportPaths = allImportPaths;
    lock->m_activeBundles = activeBundles;
    lock->m_extendedBundles = extendedBundles;
    lock->m_applicationPaths = minimalPrefixPaths(allApplicationDirectories);
    // check if any file in the snapshot imports something new in the new paths
    Snapshot snapshot = lock->m_validSnapshot;
    QSet<FilePath> scannedPaths;
    QSet<FilePath> newLibraries;

    for (const Document::Ptr &doc : std::as_const(snapshot))
        Private::findNewLibraryImports(doc,
                              snapshot,
                              this,
                              &importedFiles,
                              &scannedPaths,
                              &newLibraries,
                              &lock);

    for (const FilePath &path : std::as_const(allApplicationDirectories)) {
        allImportPaths.maybeInsert(path, Dialect::Qml);
        Private::findNewQmlApplicationInPath(path, snapshot, this, &newLibraries, lock);
    }
    for (const FilePath &qrcPath : generatedQrc(lock->m_projects.values()))
        updateQrcFile(qrcPath);

    const bool shouldScan = lock->m_shouldScanImports;

    lock.unlock();

    updateSourceFiles(importedFiles, true);

    if (!shouldScan)
        return;
    maybeScan(allImportPaths);
}

void ModelManagerInterface::loadPluginTypes(const FilePath &libraryPath,
                                            const FilePath &importPath,
                                            const QString &importUri,
                                            const QString &importVersion)
{
    d->m_pluginDumper->loadPluginTypes(libraryPath, importPath, importUri, importVersion);
}

// is called *inside a c++ parsing thread*, to allow hanging on to source and ast
void ModelManagerInterface::maybeQueueCppQmlTypeUpdate(const CPlusPlus::Document::Ptr &doc)
{
    // avoid scanning documents without source code available
    doc->keepSourceAndAST();
    if (doc->utf8Source().isEmpty()) {
        doc->releaseSourceAndAST();
        return;
    }

    // keep source and AST alive if we want to scan for register calls
    const bool scan = FindExportedCppTypes::maybeExportsTypes(doc);
    if (!scan)
        doc->releaseSourceAndAST();

    QMutexLocker locker(&g_instanceMutex);
    if (g_instance) // delegate actual queuing to the gui thread
        QMetaObject::invokeMethod(g_instance, [this, doc, scan] { queueCppQmlTypeUpdate(doc, scan); });
}

void ModelManagerInterface::queueCppQmlTypeUpdate(const CPlusPlus::Document::Ptr &doc, bool scan)
{
    QPair<CPlusPlus::Document::Ptr, bool> prev = d->m_queuedCppDocuments.value(doc->filePath().path());
    if (prev.first && prev.second)
        prev.first->releaseSourceAndAST();
    d->m_queuedCppDocuments.insert(doc->filePath().path(), {doc, scan});
    d->m_updateCppQmlTypesTimer->start();
}

void ModelManagerInterface::startCppQmlTypeUpdate()
{
    // if a future is still running, delay
    if (d->m_cppQmlTypesUpdater.isRunning()) {
        d->m_updateCppQmlTypesTimer->start();
        return;
    }

    if (!CPlusPlus::CppModelManagerBase::hasSnapshots())
        return;

    d->m_cppQmlTypesUpdater = Utils::asyncRun(&Private::updateCppQmlTypes, this,
                                           CPlusPlus::CppModelManagerBase::snapshot(),
                                           d->m_queuedCppDocuments);
    d->m_queuedCppDocuments.clear();
}

void ModelManagerInterface::asyncReset()
{
    d->m_asyncResetTimer->start();
}

static bool rescanExports(const QString &fileName, FindExportedCppTypes &finder,
                          ModelManagerInterface::CppDataHash &newData)
{
    bool hasNewInfo = false;

    QList<LanguageUtils::FakeMetaObject::ConstPtr> exported = finder.exportedTypes();
    QHash<QString, QString> contextProperties = finder.contextProperties();
    if (exported.isEmpty() && contextProperties.isEmpty()) {
        hasNewInfo = hasNewInfo || newData.remove(fileName);
    } else {
        ModelManagerInterface::CppData &data = newData[fileName];
        if (!hasNewInfo && (data.exportedTypes.size() != exported.size()
                            || data.contextProperties != contextProperties)) {
            hasNewInfo = true;
        }
        if (!hasNewInfo) {
            QHash<QString, QByteArray> newFingerprints;
            for (const auto &newType : std::as_const(exported))
                newFingerprints[newType->className()]=newType->fingerprint();
            for (const auto &oldType : std::as_const(data.exportedTypes)) {
                if (newFingerprints.value(oldType->className()) != oldType->fingerprint()) {
                    hasNewInfo = true;
                    break;
                }
            }
        }
        data.exportedTypes = exported;
        data.contextProperties = contextProperties;
    }
    return hasNewInfo;
}

void ModelManagerInterface::Private::updateCppQmlTypes(QPromise<void> &promise,
        ModelManagerInterface *qmlModelManager, const CPlusPlus::Snapshot &snapshot,
        const QHash<QString, QPair<CPlusPlus::Document::Ptr, bool>> &documents)
{
    promise.setProgressRange(0, documents.size());
    promise.setProgressValue(0);

    CppDataHash newData;
    QHash<QString, QList<CPlusPlus::Document::Ptr>> newDeclarations;
    qmlModelManager->d->m_syncedCppData.read([&newData, &newDeclarations](const SyncedCppData &sd) {
        newData = sd.m_cppDataHash;
        newDeclarations = sd.m_cppDeclarationFiles;
    });

    FindExportedCppTypes finder(snapshot);

    bool hasNewInfo = false;
    using DocScanPair = QPair<CPlusPlus::Document::Ptr, bool>;
    for (const DocScanPair &pair : documents) {
        if (promise.isCanceled())
            return;
        promise.setProgressValue(promise.future().progressValue() + 1);

        CPlusPlus::Document::Ptr doc = pair.first;
        const bool scan = pair.second;
        const FilePath filePath = doc->filePath();
        if (!scan) {
            hasNewInfo = newData.remove(filePath.path()) || hasNewInfo;
            const auto savedDocs = newDeclarations.value(filePath.path());
            for (const CPlusPlus::Document::Ptr &savedDoc : savedDocs) {
                finder(savedDoc);
                hasNewInfo = rescanExports(savedDoc->filePath().path(), finder, newData) || hasNewInfo;
            }
            continue;
        }

        for (auto it = newDeclarations.begin(), end = newDeclarations.end(); it != end;) {
            for (auto docIt = it->begin(), endDocIt = it->end(); docIt != endDocIt;) {
                const CPlusPlus::Document::Ptr &savedDoc = *docIt;
                if (savedDoc->filePath() == filePath) {
                    savedDoc->releaseSourceAndAST();
                    it->erase(docIt);
                    break;
                }
                ++docIt;
            }
            if (it->isEmpty())
                it = newDeclarations.erase(it);
            else
                ++it;
        }

        const auto found = finder(doc);
        for (const QString &declarationFile : found) {
            newDeclarations[declarationFile].append(doc);
            doc->keepSourceAndAST(); // keep for later reparsing when dependent doc changes
        }

        hasNewInfo = rescanExports(filePath.path(), finder, newData) || hasNewInfo;
        doc->releaseSourceAndAST();
    }

    qmlModelManager->d->m_syncedCppData.write(
        [qmlModelManager, hasNewInfo, &newData, &newDeclarations](SyncedCppData &sd) {
            sd.m_cppDataHash = newData;
            sd.m_cppDeclarationFiles = newDeclarations;
            if (hasNewInfo)
                // one could get away with re-linking the cpp types...
                QMetaObject::invokeMethod(qmlModelManager, &ModelManagerInterface::asyncReset);
        });
}

ModelManagerInterface::CppDataHash ModelManagerInterface::cppData() const
{
    return d->m_syncedCppData.readLocked()->m_cppDataHash;
}

LibraryInfo ModelManagerInterface::builtins(const Document::Ptr &doc) const
{
    const ProjectInfo info = projectInfoForPath(doc->fileName());
    if (!info.qtQmlPath.isEmpty())
        return d->m_syncedData.readLocked()->m_validSnapshot.libraryInfo(info.qtQmlPath);
    return LibraryInfo();
}

ViewerContext ModelManagerInterface::completeVContext(const ViewerContext &vCtx,
                                                      const Document::Ptr &doc) const
{
    return d->getVContext(vCtx, doc, false);
}

ViewerContext ModelManagerInterface::Private::getVContext(const ViewerContext &vCtx,
                                                 const Document::Ptr &doc,
                                                 bool limitToProject) const
{
    ViewerContext res = vCtx;

    if (!doc.isNull()
            && ((vCtx.language == Dialect::AnyLanguage && doc->language() != Dialect::NoLanguage)
                || (vCtx.language == Dialect::Qml
                    && (doc->language() == Dialect::QmlQtQuick2
                        || doc->language() == Dialect::QmlQtQuick2Ui))))
        res.language = doc->language();
    ProjectInfo info;
    if (!doc.isNull())
        info = q->projectInfoForPath(doc->fileName());
    ViewerContext defaultVCtx = q->defaultVContext(res.language, Document::Ptr(nullptr), false);
    ProjectInfo defaultInfo = q->defaultProjectInfo();
    if (info.qtQmlPath.isEmpty()) {
        info.qtQmlPath = defaultInfo.qtQmlPath;
        info.qtVersionString = defaultInfo.qtVersionString;
    }
    if (info.qtQmlPath.isEmpty() && info.importPaths.size() == 0)
        info.importPaths = defaultInfo.importPaths;
    info.applicationDirectories = Utils::filteredUnique(info.applicationDirectories
                                                        + defaultInfo.applicationDirectories);
    switch (res.flags) {
    case ViewerContext::Complete:
        break;
    case ViewerContext::AddAllPathsAndDefaultSelectors:
        res.selectors.append(defaultVCtx.selectors);
        Q_FALLTHROUGH();
    case ViewerContext::AddAllPaths:
    {
        for (const FilePath &path : std::as_const(defaultVCtx.paths))
            maybeAddPath(res, path);
        switch (res.language.dialect()) {
        case Dialect::AnyLanguage:
        case Dialect::Qml:
            maybeAddPath(res, info.qtQmlPath);
            Q_FALLTHROUGH();
        case Dialect::QmlQtQuick2:
        case Dialect::QmlQtQuick2Ui:
        {
            if (res.language == Dialect::QmlQtQuick2 || res.language == Dialect::QmlQtQuick2Ui)
                maybeAddPath(res, info.qtQmlPath);

            QList<Dialect> languages = res.language.companionLanguages();
            auto addPathsOnLanguageMatch = [&](const PathsAndLanguages &importPaths) {
                for (const auto &importPath : importPaths) {
                    if (languages.contains(importPath.language())
                            || importPath.language().companionLanguages().contains(res.language)) {
                        maybeAddPath(res, importPath.path());
                    }
                }
            };
            if (limitToProject) {
                addPathsOnLanguageMatch(info.importPaths);
            } else {
                QList<ProjectInfo> allProjects = m_syncedData.readLocked()->m_projects.values();
                std::sort(allProjects.begin(), allProjects.end(), &pInfoLessThanImports);
                for (const ProjectInfo &pInfo : std::as_const(allProjects))
                    addPathsOnLanguageMatch(pInfo.importPaths);
            }
            const auto environmentPaths = environmentImportPaths();
            for (const FilePath &path : environmentPaths)
                maybeAddPath(res, path);
            break;
        }
        case Dialect::NoLanguage:
        case Dialect::JavaScript:
        case Dialect::QmlTypeInfo:
        case Dialect::Json:
        case Dialect::QmlQbs:
        case Dialect::QmlProject:
            break;
        }
        break;
    }
    case ViewerContext::AddDefaultPathsAndSelectors:
        res.selectors.append(defaultVCtx.selectors);
        Q_FALLTHROUGH();
    case ViewerContext::AddDefaultPaths:
        for (const FilePath &path : std::as_const(defaultVCtx.paths))
            maybeAddPath(res, path);
        if (res.language == Dialect::AnyLanguage || res.language == Dialect::Qml)
            maybeAddPath(res, info.qtQmlPath);
        if (res.language == Dialect::AnyLanguage || res.language == Dialect::Qml
                || res.language == Dialect::QmlQtQuick2 || res.language == Dialect::QmlQtQuick2Ui) {
            const auto environemntPaths = environmentImportPaths();
            for (const FilePath &path : environemntPaths)
                maybeAddPath(res, path);
        }
        break;
    }
    res.flags = ViewerContext::Complete;
    res.applicationDirectories = info.applicationDirectories;
    return res;
}

ViewerContext ModelManagerInterface::defaultVContext(Dialect language,
                                                     const Document::Ptr &doc,
                                                     bool autoComplete) const
{
    if (!doc.isNull()) {
        if (language == Dialect::AnyLanguage && doc->language() != Dialect::NoLanguage)
            language = doc->language();
        else if (language == Dialect::Qml &&
                 (doc->language() == Dialect::QmlQtQuick2
                  || doc->language() == Dialect::QmlQtQuick2Ui))
            language = doc->language();
    }
    ViewerContext defaultCtx = d->m_syncedData.readLocked()->m_defaultVContexts.value(language);
    defaultCtx.language = language;
    return autoComplete ? completeVContext(defaultCtx, doc) : defaultCtx;
}

ViewerContext ModelManagerInterface::projectVContext(Dialect language, const Document::Ptr &doc) const
{
    // Returns context limited to the project the file belongs to
    ViewerContext defaultCtx = defaultVContext(language, doc, false);
    return d->getVContext(defaultCtx, doc, true);
}

ModelManagerInterface::ProjectInfo ModelManagerInterface::defaultProjectInfo() const
{
    return d->m_syncedData.readLocked()->m_defaultProjectInfo;
}

void ModelManagerInterface::setDefaultVContext(const ViewerContext &vContext)
{
    d->m_syncedData.write(
        [&vContext](Private::SyncedData &sd) { sd.m_defaultVContexts[vContext.language] = vContext; });
}

void ModelManagerInterface::Private::joinAllThreads(bool cancelOnWait)
{
    while (true) {
        FutureSynchronizer futureSynchronizer;
        futureSynchronizer.setCancelOnWait(false); // It will be swapped with m_futureSynchronizer
        {
            QMutexLocker locker(&m_futuresMutex);
            std::swap(futureSynchronizer, m_futureSynchronizer);
        }
        futureSynchronizer.setCancelOnWait(cancelOnWait);
        if (futureSynchronizer.isEmpty())
            return;
    }
}

void ModelManagerInterface::test_joinAllThreads()
{
    while (true) {
        d->joinAllThreads();
        // In order to process all onFinished handlers of finished futures
        QCoreApplication::processEvents();
        QMutexLocker lock(&d->m_futuresMutex);
        // If handlers created new futures, repeat the loop
        if (d->m_futureSynchronizer.isEmpty())
            return;
    }
}

void ModelManagerInterface::addFuture(const QFuture<void> &future)
{
    QMutexLocker lock(&d->m_futuresMutex);
    d->m_futureSynchronizer.addFuture(future);
}

Document::Ptr ModelManagerInterface::ensuredGetDocumentForPath(const FilePath &filePath)
{
    QmlJS::Document::Ptr document = newestSnapshot().document(filePath);
    if (!document) {
        document = QmlJS::Document::create(filePath, QmlJS::Dialect::Qml);
        d->m_syncedData.write([&document](Private::SyncedData &sd) { sd.m_newestSnapshot.insert(document); });
    }

    return document;
}

void ModelManagerInterface::resetCodeModel()
{
    FilePaths documents;

    d->m_syncedData.write([&documents](Private::SyncedData &sd) {
        // find all documents currently in the code model
        for (const Document::Ptr &doc : std::as_const(sd.m_validSnapshot))
            documents.append(doc->fileName());

        // reset the snapshot
        sd.m_validSnapshot = Snapshot();
        sd.m_newestSnapshot = Snapshot();
        sd.m_scannedPaths.clear();
        sd.m_shouldScanImports = true;
    });

    // start a reparse thread
    updateSourceFiles(documents, false);

    // rescan import directories
    updateImportPaths();
}

FilePath ModelManagerInterface::fileToSource(const FilePath &path)
{
    if (!path.scheme().isEmpty())
        return path;

    const FilePaths applicationPaths = d->m_syncedData.readLocked()->m_applicationPaths;

    for (const FilePath &p : applicationPaths) {
        if (!p.isEmpty() && path.isChildOf(p)) {
            // if it is an applicationPath (i.e. in the build directory)
            // try to use the path from the build dir as resource path
            // and recover the path of the corresponding source file
            QString reducedPath = path.path().mid(p.path().size());
            QString reversePath(reducedPath);
            std::reverse(reversePath.begin(), reversePath.end());
            if (!reversePath.endsWith('/'))
                reversePath.append('/');
            QrcParser::MatchResult res;
            d->iterateQrcFiles(nullptr,
                            QrcResourceSelector::AllQrcResources,
                            [&](const QrcParser::ConstPtr &qrcFile) {
                                if (!qrcFile)
                                    return;
                                QrcParser::MatchResult matchNow = qrcFile->longestReverseMatches(
                                    reversePath);

                                if (matchNow.matchDepth < res.matchDepth)
                                    return;
                                if (matchNow.matchDepth == res.matchDepth) {
                                    res.reversedPaths += matchNow.reversedPaths;
                                    res.sourceFiles += matchNow.sourceFiles;
                                } else {
                                    res = matchNow;
                                }
                            });
            std::sort(res.sourceFiles.begin(), res.sourceFiles.end());
            if (!res.sourceFiles.isEmpty()) {
                return res.sourceFiles.first();
            }
            qCWarning(qmljsLog) << "Could not find source file for file" << path
                                << "in application path" << p;
        }
    }
    return path;
}

ModelManagerInterface::Private::SyncedData::SyncedData(const FilePaths &defaultImportPaths)
    : m_defaultImportPaths(defaultImportPaths)
{}

} // namespace QmlJS
