// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qtsupportutils.h"

#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/kitaspect.h>

#include <utils/algorithm.h>
#include <utils/environment.h>
#include <utils/filepath.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>

#include <QRegularExpression>

#include <optional>

using namespace ProjectExplorer;
using namespace Utils;
using namespace std::chrono_literals;

namespace QtSupport {
namespace Internal {

static QStringList possibleQMakeCommands(OsType osType)
{
    // On Windows it is always "qmake.exe"
    // On Unix some distributions renamed qmake with a postfix to avoid clashes
    // Debian cross packages add a prefix, the target triplet (arm-linux-gnueabihf-qmake)
    // On OS X, Qt 4 binary packages also has renamed qmake. There are also symbolic links that are
    // named "qmake", but the file dialog always checks against resolved links (native Cocoa issue)
    // Qt 6 CMake built targets, such as Android, are dependent on the host installation
    // and use a script wrapper around the host qmake executable
    // Remote build configurations (e.g. Windows host + Linux target) must be taken into account too
    if (osType == OsTypeWindows)
        return QStringList{"qmake.exe", "qtpaths.exe", "qmake.bat", "qtpaths.bat"};
    return {"qmake*", "*-qmake*", "qtpaths*"};
}

static QString qtVersionForQMake(const FilePath &qmakePath)
{
    if (qmakePath.isEmpty())
        return QString();

    Process qmake;
    qmake.setEnvironment(qmakePath.deviceEnvironment());
    qmake.setCommand({qmakePath, {"--version"}});
    qmake.runBlocking(5s);
    if (qmake.result() != ProcessResult::FinishedWithSuccess) {
        qWarning() << qmake.verboseExitMessage();
        return QString();
    }

    const QString output = qmake.allOutput();
    static const QRegularExpression regexp("(QMake version:?)[\\s]*([\\d.]*)",
                                           QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = regexp.match(output);
    const QString qmakeVersion = match.captured(2);
    if (qmakeVersion.startsWith(QLatin1String("2."))
        || qmakeVersion.startsWith(QLatin1String("3."))) {
        static const QRegularExpression regexp2("Using Qt version[\\s]*([\\d\\.]*)",
                                                QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch match2 = regexp2.match(output);
        const QString version = match2.captured(1);
        return version;
    }
    return QString();
}

static bool isQmake(FilePath path)
{
    if (!path.isExecutableFile())
        return false;
    if (isQtChooser(path))
        path = qtChooserToQmakePath(path.symLinkTarget());
    if (!path.exists())
        return false;
    return !qtVersionForQMake(path).isEmpty();
}

static FilePaths findQmakesInDir(const FilePath &dir)
{
    if (dir.isEmpty())
        return {};

    // Prefer qmake-qt5 to qmake-qt4 by sorting the filenames in reverse order.
    FilePaths qmakes;
    std::set<FilePath> canonicalQmakes;
    const FilePaths candidates = dir.dirEntries(
        {possibleQMakeCommands(dir.osType()), DirFilterFlag::Files},
        DirSortFlag::Name | DirSortFlag::Reversed);

    const auto probablyMatchesExistingQmake = [&](const FilePath &qmake, bool checkSize = true) {
        // This deals with symlinks.
        if (!canonicalQmakes.insert(qmake).second)
            return true;

        // Symlinks have high potential for false positives in file size check, so skip that one.
        if (qmake.isSymLink() || !checkSize)
            return false;

        // This deals with the case where copies are shipped instead of symlinks
        // (Windows, Qt installer, ...).
        return contains(qmakes, [size = qmake.fileSize()](const FilePath &existing) {
            return existing.fileSize() == size;
        });
    };

    // Debian also ships a triplet wrapper for the native Qt, next to the qtchooser qmake.
    // Only the full query output tells it apart from a wrapper for a cross Qt.
    // Wrappers are small scripts, so equal sizes say nothing about them.
    const auto queryOutput = [](FilePath qmake) {
        if (isQtChooser(qmake))
            qmake = qtChooserToQmakePath(qmake.symLinkTarget());
        Process process;
        process.setEnvironment(qmake.deviceEnvironment());
        process.setCommand({qmake, {"-query"}});
        process.runBlocking(5s);
        return process.cleanedStdOut();
    };
    const auto isPrefixed = [](const FilePath &candidate) {
        const QString name = candidate.fileName();
        return !name.startsWith("qmake") && !name.startsWith("qtpaths");
    };

    FilePaths prefixed;
    for (const FilePath &candidate : candidates) {
        // The glob also matches the wrappers an installation ships for other
        // hosts: qmake.bat and qtpaths.bat for Windows, qtpaths.js for the Qt 5
        // wasm targets. The Qt installer marks them executable just like the
        // real thing, so only the name tells them apart.
        const QString suffix = candidate.suffix();
        if (dir.osType() != OsTypeWindows && (suffix == "bat" || suffix == "js"))
            continue;
        if (isPrefixed(candidate))
            prefixed << candidate;
        else if (isQmake(candidate) && !probablyMatchesExistingQmake(candidate))
            qmakes << candidate;
    }

    std::optional<QStringList> known;
    for (const FilePath &candidate : std::as_const(prefixed)) {
        if (!isQmake(candidate) || probablyMatchesExistingQmake(candidate, false))
            continue;
        if (!known) {
            known.emplace();
            for (const FilePath &qmake : std::as_const(qmakes))
                *known << queryOutput(qmake);
        }
        const QString query = queryOutput(candidate);
        if (query.isEmpty() || known->contains(query))
            continue;
        *known << query;
        qmakes << candidate;
    }
    return qmakes;
}

FilePaths findQtsInEnvironment(const Environment &env, const FilePath &deviceRoot)
{
    return findQtsInPaths(Utils::transform(env.path(), [&deviceRoot](const FilePath &path) {
        FilePath devPath = deviceRoot.withNewMappedPath(path);
        if (QTC_UNEXPECTED(deviceRoot.isEmpty()))
            devPath = path;
        return devPath;
    }));
}

FilePaths findQtsInPaths(const Utils::FilePaths &paths)
{
    FilePaths qmakeList;
    std::set<FilePath> canonicalEnvPaths;
    for (const FilePath &path : paths) {
        if (!canonicalEnvPaths.insert(path.canonicalPath()).second)
            continue;
        qmakeList << findQmakesInDir(path);
    }
    return qmakeList;
}

bool isQtChooser(const FilePath &filePath)
{
    if (filePath.isSymLink())
        return filePath.symLinkTarget().endsWith("/qtchooser");
    return filePath.endsWith("/qtchooser");
}

FilePath qtChooserToQmakePath(const Utils::FilePath &qtChooser)
{
    FilePath resolvedQtChooser = qtChooser;
    if (qtChooser.isSymLink())
        resolvedQtChooser = qtChooser.resolveSymlinks();

    const QString toolDir = QLatin1String("QTTOOLDIR=\"");
    Process proc;
    proc.setEnvironment(resolvedQtChooser.deviceEnvironment());
    proc.setCommand({resolvedQtChooser, {"-print-env"}});
    proc.runBlocking(1s);
    if (proc.result() != ProcessResult::FinishedWithSuccess)
        return {};
    const QString output = proc.cleanedStdOut();
    int pos = output.indexOf(toolDir);
    if (pos == -1)
        return {};
    pos += toolDir.size();
    int end = output.indexOf('\"', pos);
    if (end == -1)
        return {};

    return resolvedQtChooser.withNewPath(output.mid(pos, end - pos) + "/qmake");
}

DetectionSource qtDetectionSource(const IDeviceConstPtr &device, const FilePath &qmake)
{
    QTC_ASSERT(device, return {});
    if (!device->rootPath().isLocal())
        return DetectionSource::forDevice(device);
    // The "PATH" id marks the Qt that kits prefer. Only a Qt that the search at
    // startup finds again can stay auto-detected.
    const FilePath dir = qmake.parentDir().canonicalPath();
    const bool inPath = Utils::anyOf(device->systemEnvironment().path(), [&dir](const FilePath &p) {
        return p.canonicalPath() == dir;
    });
    return {inPath ? DetectionSource::FromSystem : DetectionSource::Manual, "PATH"};
}

} // namespace Internal

QString filterForQmakeFileDialog(OsType osType)
{
    QString filter = QLatin1String("qmake (");
    const QStringList commands = Internal::possibleQMakeCommands(osType);
    for (int i = 0; i < commands.size(); ++i) {
        if (i)
            filter += QLatin1Char(' ');
        filter += commands.at(i);
        if (HostOsInfo::isAnyUnixHost() && !HostOsInfo::isMacHost())
            // kde bug, we need at least one wildcard character
            // see QTCREATORBUG-7771
            filter += QLatin1Char('*');
    }
    filter += QLatin1Char(')');
    return filter;
}

QByteArray uiHeaderFromUic(Process *process)
{
    // As far as I can discover in the UIC sources, it writes out local 8-bit encoding. The
    // conversion below is to normalize both the encoding, and the line terminators.
    return "#pragma once\n" + process->readAllStandardOutput().toUtf8();
}

} // namespace QtSupport
