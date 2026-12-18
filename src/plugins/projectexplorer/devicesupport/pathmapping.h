// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "../projectexplorer_export.h"

#include <utils/filepath.h>

#include <utility>

namespace Utils { class MacroExpander; }

namespace ProjectExplorer {

// A host directory that a device can access, and where it does so.
class PathMapping
{
public:
    Utils::FilePath hostPath;
    Utils::FilePath devicePath;
};

using PathMappings = QList<PathMapping>;

PROJECTEXPLORER_EXPORT std::pair<QString, QString> splitPathMappingEntry(
    const QString &entry, Utils::OsType deviceOsType);

PROJECTEXPLORER_EXPORT PathMapping parsePathMapping(
    const QString &entry, Utils::OsType deviceOsType);
PROJECTEXPLORER_EXPORT PathMappings parsePathMappings(
    const QStringList &entries,
    Utils::OsType deviceOsType,
    Utils::MacroExpander *expander = nullptr);

PROJECTEXPLORER_EXPORT Utils::FilePath mappedDevicePath(
    const PathMappings &mappings, const Utils::FilePath &hostPath);
PROJECTEXPLORER_EXPORT Utils::FilePath mappedHostPath(
    const PathMappings &mappings, const Utils::FilePath &devicePath);
PROJECTEXPLORER_EXPORT bool isMappedHostPath(
    const PathMappings &mappings, const Utils::FilePath &hostPath);

#ifdef WITH_TESTS
namespace Internal {
QObject *createPathMappingTest();
} // namespace Internal
#endif

} // namespace ProjectExplorer
