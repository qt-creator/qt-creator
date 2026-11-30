// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "appmanagermanifestcache.h"

#include "appmanagerconstants.h"
#include "appmanagermanifest.h"
#include "appmanagertr.h"

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/project.h>
#include <projectexplorer/taskhub.h>

#include <utils/filesystemwatcher.h>
#include <utils/qtcassert.h>

#include <QHash>
#include <QSet>
#include <QVariantList>

#include <algorithm>
#include <tuple>

using namespace ProjectExplorer;
using namespace Utils;

namespace AppManager::Internal {

class ParsedManifest
{
public:
    QList<ManifestApplication> applications;
    QList<ManifestIssue> issues;
};

class CacheEntry
{
public:
    QVariantList source;
    QList<TargetInformation> targets;
    QHash<FilePath, QList<ManifestIssue>> issues;
    QHash<QString, FilePath> idOrigins;
    bool valid = false;
};

class ReportedIssues
{
public:
    QList<ManifestIssue> issues;
    Tasks tasks;
};

static ManifestCache *s_instance = nullptr;

class ManifestCachePrivate
{
public:
    QHash<const QObject *, CacheEntry> entries;
    QHash<FilePath, ParsedManifest> parsed;
    QHash<FilePath, ReportedIssues> reported;
    FileSystemWatcher watcher;
};

static QString firstError(const QList<ManifestIssue> &issues)
{
    for (const ManifestIssue &issue : issues) {
        if (issue.type == Task::Error)
            return issue.message;
    }
    return {};
}

static ParsedManifest parseFile(const FilePath &manifestFilePath)
{
    const Result<QByteArray> contents = manifestFilePath.fileContents();
    if (!contents)
        return {{}, {{Task::Error, contents.error(), -1}}};
    const ManifestParseResult parsed = parseManifest(*contents);
    return {parsed.applications, parsed.issues};
}

static void update(CacheEntry *entry, QHash<FilePath, ParsedManifest> *cache,
                   const QVariantList &packageTargets)
{
    QHash<FilePath, ParsedManifest> parsed;
    QHash<FilePath, QList<ManifestIssue>> issues;
    QHash<QString, FilePath> knownIds;
    QList<TargetInformation> targets;
    for (const QVariant &packageTarget : packageTargets) {
        const QVariantMap packageTargetMap = packageTarget.toMap();
        const FilePath manifestFilePath
            = packageTargetMap.value("manifestFilePath").value<FilePath>();
        const QString cmakeTarget = packageTargetMap.value("cmakeTarget").toString();
        const FilePath packageFilePath
            = packageTargetMap.value("packageFilePath").value<FilePath>();
        const bool isBuiltinPackage = packageTargetMap.value("isBuiltinPackage").toBool();

        const bool firstUse = !parsed.contains(manifestFilePath);
        if (firstUse) {
            auto known = cache->find(manifestFilePath);
            if (known == cache->end())
                known = cache->insert(manifestFilePath, parseFile(manifestFilePath));
            parsed.insert(manifestFilePath, *known);
            issues.insert(manifestFilePath, parsed[manifestFilePath].issues);
        }

        for (const ManifestApplication &application :
             std::as_const(parsed[manifestFilePath].applications)) {
            const FilePath declaredIn = knownIds.value(application.id);
            if (!declaredIn.isEmpty() && declaredIn != manifestFilePath) {
                if (firstUse) {
                    issues[manifestFilePath].append(
                        {Task::Warning,
                         Tr::tr("Application ID \"%1\" is already declared in %2.")
                             .arg(application.id, declaredIn.toUserOutput()),
                         -1});
                }
                continue;
            }
            knownIds.insert(application.id, manifestFilePath);

            TargetInformation ati;
            ati.displayNameUniquifier = application.id + " [App]";
            ati.displayName = application.id + " [App]";
            ati.buildKey = application.id;
            ati.manifest.filePath = manifestFilePath;
            ati.manifest.id = application.id;
            ati.manifest.runtime = application.runtime;
            ati.manifest.code = application.code;
            ati.isBuiltin = isBuiltinPackage;
            ati.cmakeBuildTarget = cmakeTarget;
            ati.packageFilePath = packageFilePath;
            targets.append(ati);
        }
    }
    entry->issues = issues;

    // A manifest that fails to parse declares nothing, but it is where the application was.
    QHash<QString, FilePath> origins;
    for (auto it = entry->idOrigins.cbegin(); it != entry->idOrigins.cend(); ++it) {
        if (!firstError(issues.value(it.value())).isEmpty())
            origins.insert(it.key(), it.value());
    }
    for (const TargetInformation &ti : std::as_const(targets))
        origins.insert(ti.buildKey, ti.manifest.filePath);
    entry->idOrigins = origins;
    entry->targets = targets;
    entry->source = packageTargets;
    entry->valid = true;
}

static void syncIssues(ManifestCachePrivate *d, const QSet<FilePath> &files)
{
    for (const FilePath &file : files) {
        QList<ManifestIssue> issues;
        for (const CacheEntry &entry : std::as_const(d->entries)) {
            for (const ManifestIssue &issue : entry.issues.value(file)) {
                if (!issues.contains(issue))
                    issues.append(issue);
            }
        }
        std::sort(issues.begin(), issues.end(),
                  [](const ManifestIssue &a, const ManifestIssue &b) {
            return std::tie(a.line, a.message) < std::tie(b.line, b.message);
        });

        const auto reported = d->reported.find(file);
        if (reported != d->reported.end()) {
            if (reported->issues == issues)
                continue;
            for (const Task &task : std::as_const(reported->tasks))
                TaskHub::removeTask(task);
            d->reported.erase(reported);
        }
        if (issues.isEmpty())
            continue;

        ReportedIssues &entry = d->reported[file];
        entry.issues = issues;
        for (const ManifestIssue &issue : issues) {
            const Task task(issue.type, issue.message, file, issue.line,
                            Constants::TASK_CATEGORY_APPMANAGER);
            entry.tasks.append(task);
            TaskHub::addTask(task);
        }
    }
}

static QSet<FilePath> manifestsOf(const CacheEntry &entry)
{
    return QSet<FilePath>(entry.issues.keyBegin(), entry.issues.keyEnd());
}

static QSet<FilePath> usedManifests(const ManifestCachePrivate *d)
{
    QSet<FilePath> result;
    for (const CacheEntry &entry : d->entries)
        result.unite(manifestsOf(entry));
    return result;
}

ManifestCache *ManifestCache::instance()
{
    QTC_CHECK(s_instance);
    return s_instance;
}

ManifestCache::ManifestCache()
    : d(new ManifestCachePrivate)
{
    s_instance = this;
    connect(&d->watcher, &FileSystemWatcher::fileChanged,
            this, &ManifestCache::manifestFileChanged);
    connect(&taskHub(), &TaskHub::tasksCleared, this, [this](Id category) {
        if (!category.isValid() || category == Constants::TASK_CATEGORY_APPMANAGER)
            d->reported.clear();
    });
}

ManifestCache::~ManifestCache()
{
    s_instance = nullptr;
    delete d;
}

QList<TargetInformation> ManifestCache::targets(const BuildConfiguration *bc)
{
    QTC_ASSERT(bc, return {});

    if (!d->entries.contains(bc)) {
        if (BuildSystem *buildSystem = bc->buildSystem()) {
            connect(buildSystem, &BuildSystem::parsingStarted, this, [this, bc] {
                invalidate(bc);
            });
        }
    }
    return targetsFor(bc, bc->extraData(Constants::APPMAN_PACKAGE_TARGETS).toList());
}

QList<TargetInformation> ManifestCache::targetsFor(const QObject *key,
                                                   const QVariantList &packageTargets)
{
    auto it = d->entries.find(key);
    if (it == d->entries.end()) {
        it = d->entries.insert(key, {});
        connect(key, &QObject::destroyed, this, [this, key] {
            const CacheEntry entry = d->entries.take(key);
            const QSet<FilePath> files = manifestsOf(entry);
            const QSet<FilePath> used = usedManifests(d);
            for (const FilePath &file : files) {
                if (!used.contains(file)) {
                    d->watcher.removeFile(file);
                    d->parsed.remove(file);
                }
            }
            syncIssues(d, files);
        });
    }
    CacheEntry &entry = it.value();
    if (!entry.valid || entry.source != packageTargets) {
        const QSet<FilePath> before = manifestsOf(entry);
        update(&entry, &d->parsed, packageTargets);
        const QSet<FilePath> after = manifestsOf(entry);
        for (const FilePath &file : after) {
            if (!d->watcher.watchesFile(file))
                d->watcher.addFile(file, FileSystemWatcher::WatchAllChanges);
        }
        syncIssues(d, before | after);
        const QSet<FilePath> used = usedManifests(d);
        for (const FilePath &file : before) {
            if (!used.contains(file)) {
                d->watcher.removeFile(file);
                d->parsed.remove(file);
            }
        }
    }
    return entry.targets;
}

void ManifestCache::invalidate(const QObject *key)
{
    const auto it = d->entries.constFind(key);
    if (it == d->entries.constEnd())
        return;
    dropManifests(manifestsOf(*it), key);
}

// All entries share one parse result per file, so dropping a file refreshes every entry
// that uses it, except the one that is about to be refreshed by its caller.
void ManifestCache::dropManifests(const QSet<FilePath> &files, const QObject *except)
{
    for (const FilePath &file : files)
        d->parsed.remove(file);

    QList<const QObject *> affected;
    for (auto it = d->entries.begin(); it != d->entries.end(); ++it) {
        if (!manifestsOf(*it).intersects(files))
            continue;
        it->valid = false;
        if (it.key() != except)
            affected.append(it.key());
    }
    for (const QObject *key : std::as_const(affected))
        targetsFor(key, d->entries.value(key).source);
    for (const QObject *key : std::as_const(affected)) {
        if (auto bc = qobject_cast<const BuildConfiguration *>(key))
            emit bc->project()->displayNameChanged();
    }
}

QString ManifestCache::errorFor(const QObject *key, const QString &appId) const
{
    const auto it = d->entries.constFind(key);
    if (it == d->entries.constEnd())
        return {};
    const auto reasonIn = [](const FilePath &file, const QString &error) {
        return Tr::tr("%1: %2").arg(file.toUserOutput(), error);
    };

    const FilePath origin = it->idOrigins.value(appId);
    if (!origin.isEmpty()) {
        const QString error = firstError(it->issues.value(origin));
        return error.isEmpty() ? QString() : reasonIn(origin, error);
    }

    // No manifest is known to have declared the application, for example because the
    // project was opened with a manifest that does not parse. Such a manifest declares nothing
    // and may have been the one.
    for (const QVariant &packageTarget : std::as_const(it->source)) {
        const FilePath file = packageTarget.toMap().value("manifestFilePath").value<FilePath>();
        if (!d->parsed.value(file).applications.isEmpty())
            continue;
        const QString error = firstError(it->issues.value(file));
        if (!error.isEmpty())
            return reasonIn(file, error);
    }
    return {};
}

void ManifestCache::manifestFileChanged(const FilePath &manifestFilePath)
{
    // Editors that save by renaming a new file over the old one leave the watch on the old file.
    if (manifestFilePath.exists()) {
        d->watcher.removeFile(manifestFilePath);
        d->watcher.addFile(manifestFilePath, FileSystemWatcher::WatchAllChanges);
    }

    dropManifests({manifestFilePath});
}

#ifdef WITH_TESTS
QList<ManifestIssue> ManifestCache::reportedIssues(const FilePath &file) const
{
    return d->reported.value(file).issues;
}
#endif

void setupAppManagerManifestCache()
{
    static ManifestCache theManifestCache;
}

} // namespace AppManager::Internal
