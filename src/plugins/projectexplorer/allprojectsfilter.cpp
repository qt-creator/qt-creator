// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "allprojectsfilter.h"

#include "project.h"
#include "projectexplorer.h"
#include "projectexplorertr.h"
#include "projectmanager.h"

#include <coreplugin/iversioncontrol.h>
#include <coreplugin/vcsmanager.h>

#include <utils/algorithm.h>

#include <QFuture>
#include <QHash>
#include <QSet>

using namespace Core;
using namespace QtTaskTree;
using namespace Utils;

namespace ProjectExplorer::Internal {

AllProjectsFilter::AllProjectsFilter()
{
    setId("Files in any project");
    setDisplayName(Tr::tr("Files in Any Project"));
    setDescription(Tr::tr("Locates files of all open projects. Append \"+<number>\" or "
                          "\":<number>\" to jump to the given line number. Append another "
                          "\"+<number>\" or \":<number>\" to jump to the column number as well."));
    setDefaultShortcutString("a");
    setDefaultIncludedByDefault(true);

    const auto invalidateCache = [this] { m_cache.invalidate(); };

    setRefreshRecipe(QSyncTask(invalidateCache));

    connect(
        ProjectExplorerPlugin::instance(),
        &ProjectExplorerPlugin::fileListChanged,
        this,
        invalidateCache);
    connect(this, &ILocatorFilter::ignoreGeneratedFilesChanged, this, invalidateCache);

    m_cache.setGeneratorProvider([] {
        // This body runs in main thread
        const Project::NodeMatcher matcher = ILocatorFilter::ignoreGeneratedFiles()
                                                 ? Project::SourceFiles
                                                 : Project::AllFiles;
        FilePaths filePaths;
        for (Project *project : ProjectManager::projects())
            filePaths.append(project->files(matcher));
        return [filePaths](const QFuture<void> &future) {
            // This body runs in non-main thread
            FilePaths sortedPaths = filePaths;
            if (future.isCanceled())
                return FilePaths();
            Utils::sort(sortedPaths);
            return sortedPaths;
        };
    });
}

LocatorFileCache::ResultDecorator projectTopicDecorator()
{
    const QList<Project *> projects = ProjectManager::projects();
    if (projects.size() < 2)
        return {};

    QHash<FilePath, QString> topics;
    for (Project *project : projects) {
        FilePath repository;
        if (auto vcs = VcsManager::findVersionControlForDirectory(project->projectDirectory(),
                                                                 &repository)) {
            if (topics.contains(repository))
                continue;
            vcs->monitorTopic(repository, project);
            topics.insert(repository, vcs->vcsTopic(repository).topic);
        }
    }
    if (topics.size() < 2)
        return {};

    FilePaths repositories = topics.keys();
    Utils::sort(repositories, [](const FilePath &left, const FilePath &right) {
        return left.pathView().size() > right.pathView().size();
    });
    return [repositories, topics](LocatorFilterEntries &entries) {
        QHash<QString, FilePath> firstRepository;
        QSet<QString> ambiguousNames;
        QList<FilePath> entryRepositories;
        entryRepositories.reserve(entries.size());
        for (const LocatorFilterEntry &entry : std::as_const(entries)) {
            const FilePath repository = Utils::findOrDefault(
                repositories, [&entry](const FilePath &root) {
                    return entry.filePath == root || entry.filePath.isChildOf(root);
                });
            entryRepositories.append(repository);
            if (repository.isEmpty())
                continue;
            const QString &name = entry.displayName;
            const auto existing = firstRepository.constFind(name);
            if (existing == firstRepository.constEnd())
                firstRepository.insert(name, repository);
            else if (*existing != repository)
                ambiguousNames.insert(name);
        }
        for (qsizetype i = 0; i < entries.size(); ++i) {
            LocatorFilterEntry &entry = entries[i];
            if (!ambiguousNames.contains(entry.displayName))
                continue;
            const QString topic = topics.value(entryRepositories.at(i));
            if (!topic.isEmpty())
                entry.displayExtra = topic;
        }
    };
}

LocatorMatcherTasks AllProjectsFilter::matchers()
{
    return {m_cache.matcher(projectTopicDecorator)};
}

} // namespace ProjectExplorer::Internal
