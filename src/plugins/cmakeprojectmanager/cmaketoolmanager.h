// Copyright (C) 2016 Canonical Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "cmake_global.h"

#include "cmaketool.h"

#include <cmakelang/cmakedoc.h>

#include <utils/filepath.h>
#include <utils/id.h>

#include <QObject>

#include <optional>

namespace ProjectExplorer {
class IDevice;
class Project;
}

namespace CMakeProjectManager {

class CMakeKeywords;

class CMAKE_EXPORT CMakeToolManager : public QObject
{
    Q_OBJECT
public:
    CMakeToolManager();
    ~CMakeToolManager();

    static CMakeToolManager *instance();

    static CMakeKeywords defaultProjectOrDefaultCMakeKeyWords();

    // Reads them before they are asked for, so that whoever asks does not
    // wait for the process and the files of the Help of CMake that reading
    // them takes.
    static void readKeywords();

    // What readKeywords() has read so far: nothing while the reading is
    // still going on, so that asking for them never waits for it.
    // keywordsRead() tells when there are some.
    static std::optional<CMakeKeywords> keywordsIfRead();

    static CMakeTool *defaultCMakeTool();
    static CMakeTool *cmakeToolForPath(const Utils::FilePath &executable);
    static Utils::FilePath executableForId(const Utils::Id id);

    static void migrateLegacyTools();

    static void updateDocumentation();

    // What the documentation of that name says, read from the file that
    // carries it: a reStructuredText file of the Help of CMake, or a CMake
    // module that documents itself in a ".rst:" comment.  Null where the
    // file says nothing about the name.
    static CMakeLang::Documentation documentation(const QString &name,
                                                  const Utils::FilePath &file);

    // The same as Markdown, the way a tooltip shows it.
    static QString toolTip(const QString &name, const Utils::FilePath &file);

    static Utils::FilePath mappedFilePath(ProjectExplorer::Project *project, const Utils::FilePath &path);

signals:
    void keywordsRead();
};

namespace Internal {
void setupCMakeToolManager(QObject *guard);
// Returns the id of the default one, and the first local one in \a firstLocal.
// Auto-detected local tools that are gone are skipped, all of \a fromInstaller count as such.
Utils::Id readLegacyCMakeTools(const Utils::FilePath &settingsFile,
                               Utils::FilePath *firstLocal = nullptr,
                               bool fromInstaller = false);
// Makes the default of the user file, else of the installer file, the CMake of the device.
// Without a default, the first local tool does so if the device has no CMake yet.
// Returns whether it did: not for a default that is not local, nor once migrated.
// A \a retrying attempt leaves a CMake the device has got since.
bool migrateLegacyDefault(const Utils::FilePath &installerFile,
                          const Utils::FilePath &userFile,
                          ProjectExplorer::IDevice &device,
                          bool alreadyMigrated,
                          bool retrying = false);
} // namespace Internal

} // namespace CMakeProjectManager

Q_DECLARE_METATYPE(QString *)
