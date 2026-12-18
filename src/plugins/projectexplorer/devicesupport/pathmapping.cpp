// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "pathmapping.h"

#include <utils/algorithm.h>
#include <utils/macroexpander.h>

#ifdef WITH_TESTS
#include <QTest>
#endif

using namespace Utils;

namespace ProjectExplorer {

/*!
    Splits \a entry into the host path and the device path, without interpreting
    either side as a path, which is what makes it checkable on any host OS.

    An entry is "<host path>" to access at the same place on the device, or
    "<host path>:<device path>" as the docker command line spells it. Splitting
    at the last colon that starts an absolute path keeps "C:\src:/work" working,
    as well as a plain "C:\src". If \a deviceOsType is Windows, the device path
    can start with a drive letter, as in "/home/user/src:D:\work" or
    "C:\src:D:\work".
*/
std::pair<QString, QString> splitPathMappingEntry(const QString &entry, OsType deviceOsType)
{
    const auto isSlash = [](QChar c) { return c == '/' || c == '\\'; };
    for (int i = entry.size() - 1; i > 0; --i) {
        if (entry.at(i) != ':')
            continue;
        // A drive letter's colon is not a separator: "C:/src" is one path, not
        // host "C" mapped to "/src". Only "C:\src" is safe without this.
        if (i == 1 && entry.at(0).isLetter())
            break;
        const QStringView devicePath = QStringView(entry).mid(i + 1);
        // The colon of a drive letter that opens the device path, as in "...:D:/work".
        if (deviceOsType == OsTypeWindows && i >= 3 && entry.at(i - 2) == ':'
            && entry.at(i - 1).isLetter() && !devicePath.isEmpty()
            && isSlash(devicePath.front())) {
            return {entry.left(i - 2), entry.mid(i - 1)};
        }
        if (devicePath.startsWith('/'))
            return {entry.left(i), devicePath.toString()};
        break;
    }
    return {entry, entry};
}

PathMapping parsePathMapping(const QString &entry, OsType deviceOsType)
{
    const auto [hostPath, devicePath] = splitPathMappingEntry(entry, deviceOsType);
    return {FilePath::fromUserInput(hostPath), FilePath::fromUserInput(devicePath)};
}

/*!
    Parses \a entries as the user wrote them for a device of \a deviceOsType. If
    \a expander is given, the macros are expanded before the split, or one
    containing a colon would look like a separator.
*/
PathMappings parsePathMappings(
    const QStringList &entries, OsType deviceOsType, MacroExpander *expander)
{
    return Utils::transform(entries, [deviceOsType, expander](const QString &entry) {
        return parsePathMapping(expander ? expander->expand(entry) : entry, deviceOsType);
    });
}

/*!
    Returns where \a hostPath shows up on the device, for a mapping in
    \a mappings that names a different device path. Empty when no such mapping
    covers it, leaving the caller with the plain path. The way back is
    mappedHostPath().
*/
FilePath mappedDevicePath(const PathMappings &mappings, const FilePath &hostPath)
{
    for (const PathMapping &mapping : mappings) {
        if (mapping.hostPath == mapping.devicePath)
            continue; // Accessible where it already is, nothing to translate.
        if (hostPath == mapping.hostPath)
            return mapping.devicePath;
        if (hostPath.isChildOf(mapping.hostPath))
            return mapping.devicePath.pathAppended(hostPath.relativeChildPath(mapping.hostPath).path());
    }
    return {};
}

/*!
    Returns where the path of \a devicePath comes from on the host, the way back
    from mappedDevicePath(). Empty when no mapping in \a mappings covers it.
*/
FilePath mappedHostPath(const PathMappings &mappings, const FilePath &devicePath)
{
    const FilePath path = FilePath::fromString(devicePath.path());
    for (const PathMapping &mapping : mappings) {
        if (path == mapping.devicePath)
            return mapping.hostPath;
        if (path.isChildOf(mapping.devicePath))
            return mapping.hostPath.pathAppended(path.relativeChildPath(mapping.devicePath).path());
    }
    return {};
}

bool isMappedHostPath(const PathMappings &mappings, const FilePath &hostPath)
{
    return Utils::anyOf(mappings, [&hostPath](const PathMapping &mapping) {
        return hostPath == mapping.hostPath || hostPath.isChildOf(mapping.hostPath);
    });
}

#ifdef WITH_TESTS
namespace Internal {

// splitPathMappingEntry() decides where an entry is cut, without interpreting
// either half as a path. That keeps these cases meaningful on any host: a
// Windows entry can be checked from Linux and the other way round.
class PathMappingTest : public QObject
{
    Q_OBJECT

private slots:
    void testSplitEntry_data()
    {
        QTest::addColumn<QString>("entry");
        QTest::addColumn<int>("deviceOsType");
        QTest::addColumn<QString>("hostPath");
        QTest::addColumn<QString>("devicePath");

        const int linuxOs = OsTypeLinux;
        const int windowsOs = OsTypeWindows;

        QTest::newRow("plain unix path")
            << "/home/user/src" << linuxOs << "/home/user/src" << "/home/user/src";
        QTest::newRow("mapped unix path")
            << "/home/user/src:/work" << linuxOs << "/home/user/src" << "/work";
        QTest::newRow("plain windows path") << "C:\\src" << linuxOs << "C:\\src" << "C:\\src";
        QTest::newRow("mapped windows path") << "C:\\src:/work" << linuxOs << "C:\\src" << "/work";
        QTest::newRow("windows forward slashes")
            << "C:/src:/work" << linuxOs << "C:/src" << "/work";
        // A drive letter's colon is not a separator, whichever slash follows it.
        QTest::newRow("windows forward slashes, unmapped")
            << "C:/src" << linuxOs << "C:/src" << "C:/src";
        QTest::newRow("drive root") << "D:/" << linuxOs << "D:/" << "D:/";
        // A relative device path is not one, so the whole entry is the host side.
        QTest::newRow("relative right side")
            << "/home/user:work" << linuxOs << "/home/user:work" << "/home/user:work";
        QTest::newRow("trailing colon")
            << "/home/user:" << linuxOs << "/home/user:" << "/home/user:";
        // Only the last colon that opens an absolute path splits.
        QTest::newRow("colon in host path")
            << "/odd:name:/work" << linuxOs << "/odd:name" << "/work";
        QTest::newRow("empty") << "" << linuxOs << "" << "";

        // A Windows device has drive letters on its side, too.
        QTest::newRow("unix to windows device")
            << "/home/user/src:D:/work" << windowsOs << "/home/user/src" << "D:/work";
        QTest::newRow("windows to windows device")
            << "C:\\src:D:\\work" << windowsOs << "C:\\src" << "D:\\work";
        QTest::newRow("windows to windows device, forward slashes")
            << "C:/src:D:/work" << windowsOs << "C:/src" << "D:/work";
        QTest::newRow("windows device drive root")
            << "/home/user/src:D:/" << windowsOs << "/home/user/src" << "D:/";
        QTest::newRow("windows device, plain windows path")
            << "C:\\src" << windowsOs << "C:\\src" << "C:\\src";
        QTest::newRow("windows device, mapped to unix path")
            << "C:\\src:/work" << windowsOs << "C:\\src" << "/work";
        // A drive letter needs a path after it, like the slash on a Unix device.
        QTest::newRow("bare drive letter")
            << "/home/user/src:D:" << windowsOs << "/home/user/src:D:" << "/home/user/src:D:";
        QTest::newRow("relative drive path")
            << "/home/user/src:D:work" << windowsOs << "/home/user/src:D:work"
            << "/home/user/src:D:work";
        // Other devices have no drive letters, so a single letter is a name.
        QTest::newRow("single letter, windows device")
            << "/odd:e:/work" << windowsOs << "/odd" << "e:/work";
        QTest::newRow("single letter, unix device")
            << "/odd:e:/work" << linuxOs << "/odd:e" << "/work";
    }

    void testSplitEntry()
    {
        QFETCH(QString, entry);
        QFETCH(int, deviceOsType);
        QFETCH(QString, hostPath);
        QFETCH(QString, devicePath);

        const auto [actualHostPath, actualDevicePath]
            = splitPathMappingEntry(entry, OsType(deviceOsType));
        QCOMPARE(actualHostPath, hostPath);
        QCOMPARE(actualDevicePath, devicePath);
    }

    // The way in has to agree with the way out, or a file handed to a process on
    // the device and a file read back from it end up at different places.
    void testMappedDevicePath_data()
    {
        QTest::addColumn<QString>("mapping");
        QTest::addColumn<QString>("hostPath");
        QTest::addColumn<QString>("devicePath");

        QTest::newRow("mapping root") << "/home/user/src:/work" << "/home/user/src" << "/work";
        QTest::newRow("below mapping")
            << "/home/user/src:/work" << "/home/user/src/a/b" << "/work/a/b";
        // One-to-one mappings are left to the caller, which keeps the path as is.
        QTest::newRow("one to one") << "/home/user/src" << "/home/user/src/a" << "";
        QTest::newRow("outside any mapping") << "/home/user/src:/work" << "/elsewhere/a" << "";
    }

    void testMappedDevicePath()
    {
        QFETCH(QString, mapping);
        QFETCH(QString, hostPath);
        QFETCH(QString, devicePath);

        const PathMappings mappings = parsePathMappings({mapping}, OsTypeLinux);
        const FilePath mapped = mappedDevicePath(mappings, FilePath::fromString(hostPath));
        QCOMPARE(mapped.path(), devicePath);
        if (!mapped.isEmpty())
            QCOMPARE(mappedHostPath(mappings, mapped).path(), hostPath);
    }

    void testMappedHostPath_data()
    {
        QTest::addColumn<QString>("mapping");
        QTest::addColumn<int>("deviceOsType");
        QTest::addColumn<QString>("devicePath");
        QTest::addColumn<QString>("hostPath");

        const int linuxOs = OsTypeLinux;
        const int windowsOs = OsTypeWindows;

        QTest::newRow("mapping root")
            << "/home/user/src:/work" << linuxOs << "/work" << "/home/user/src";
        QTest::newRow("below mapping")
            << "/home/user/src:/work" << linuxOs << "/work/a/b" << "/home/user/src/a/b";
        QTest::newRow("one to one")
            << "/home/user/src" << linuxOs << "/home/user/src/a" << "/home/user/src/a";
        // The host side of a mapping is not where it is on the device.
        QTest::newRow("host side") << "/home/user/src:/work" << linuxOs << "/home/user/src/a" << "";
        QTest::newRow("outside any mapping")
            << "/home/user/src:/work" << linuxOs << "/elsewhere/a" << "";
        QTest::newRow("sibling with common prefix")
            << "/home/user/src:/work" << linuxOs << "/works/a" << "";
        QTest::newRow("windows device")
            << "/home/user/src:D:\\work" << windowsOs << "D:/work/a/b" << "/home/user/src/a/b";
        QTest::newRow("windows device drive root")
            << "/home/user/src:D:/" << windowsOs << "D:/a" << "/home/user/src/a";
    }

    void testMappedHostPath()
    {
        QFETCH(QString, mapping);
        QFETCH(int, deviceOsType);
        QFETCH(QString, devicePath);
        QFETCH(QString, hostPath);

        // The device path usually comes with the device's scheme and host.
        const FilePath onDevice = FilePath::fromParts(u"ssh", u"user@host", devicePath);
        const PathMappings mappings = parsePathMappings({mapping}, OsType(deviceOsType));
        QCOMPARE(mappedHostPath(mappings, onDevice).path(), hostPath);
    }

    // The entries are macro-expanded before they are split, so a macro that
    // contains a colon cannot look like a separator.
    void testEntriesAreExpanded()
    {
        MacroExpander expander;
        expander.registerVariable("Dir", {}, [] { return QString("C:/src"); });

        const PathMappings mappings = parsePathMappings({"%{Dir}:/work"}, OsTypeLinux, &expander);
        QCOMPARE(mappings.size(), 1);
        QCOMPARE(mappings.first().hostPath, FilePath::fromUserInput("C:/src"));
        QCOMPARE(mappings.first().devicePath.path(), QString("/work"));
    }

    void testIsMappedHostPath()
    {
        const PathMappings mappings = parsePathMappings({"/home/user/src:/work"}, OsTypeLinux);
        QVERIFY(isMappedHostPath(mappings, FilePath::fromString("/home/user/src")));
        QVERIFY(isMappedHostPath(mappings, FilePath::fromString("/home/user/src/a")));
        QVERIFY(!isMappedHostPath(mappings, FilePath::fromString("/work/a")));
        QVERIFY(!isMappedHostPath(mappings, FilePath::fromString("/home/user/srcs")));
    }
};

QObject *createPathMappingTest()
{
    return new PathMappingTest;
}

} // namespace Internal
#endif // WITH_TESTS

} // namespace ProjectExplorer

#ifdef WITH_TESTS
#include "pathmapping.moc"
#endif
