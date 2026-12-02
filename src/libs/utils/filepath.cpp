// Copyright (C) 2021 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "filepath.h"

#include "algorithm.h"
#include "devicefileaccess.h"
#include "environment.h"
#include "filestreamermanager.h"
#include "fileutils.h"
#include "fsengine/fileiconprovider.h"
#include "hostosinfo.h"
#include "qtcassert.h"
#include "stringtable.h"
#include "textcodec.h"
#include "utilstr.h"

#include <QByteArray>
#include <QDateTime>
#include <QDebug>
#include <QDirIterator>
#include <QFileInfo>
#include <QIcon>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QStringView>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QUrl>

#ifdef Q_OS_WIN
#ifdef QTCREATOR_PCH_H
#define CALLBACK WINAPI
#endif
#include <qt_windows.h>
#include <shlobj.h>
#endif

namespace Utils {

static Q_LOGGING_CATEGORY(fpLog, "qtc.filepath", QtWarningMsg);

static QDir::Filters toQDir(DirFilterFlags f) { return QDir::Filters(f.toInt()); }
[[maybe_unused]] static QDir::SortFlags toQDirSort(DirSortFlags f)
{
    return QDir::SortFlags(static_cast<int>(f));
}

static QDirIterator::IteratorFlags toQDirIterator(DirIteratorFlags f)
{
    return QDirIterator::IteratorFlags(f.toInt());
}

static DeviceFileHooks &deviceFileHooks()
{
    static DeviceFileHooks theDeviceHooks;
    return theDeviceHooks;
}

void DeviceFileHooks::setupDeviceFileHooks(const DeviceFileHooks &hooks)
{
    static bool wasAlreadySet = false;
    QTC_ASSERT(!wasAlreadySet, return);
    wasAlreadySet = true;
    deviceFileHooks() = hooks;
}

static void logError(const QString &context, const QString &errorMsg)
{
    qCDebug(fpLog) << context << ":" << errorMsg;
}

static bool isWindowsDriveLetter(QChar ch)
{
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

/*!
    \class Utils::FilePath
    \inmodule QtCreator

    \brief The FilePath class is an abstraction for handles to objects
    in a (possibly remote) file system, similar to a URL or, in the local
    case, a path to a file or directory.

    Ideally, all of \QC code should use FilePath for this purpose,
    but for historic reasons there are still large parts using QString.

    FilePaths are internally stored as triple of strings, with one
    part ("scheme") identifying an access method, a second part ("host")
    a file system (e.g. a host) and a third part ("path") identifying
    a (potential) object on the systems.

    FilePath follows the Unix paradigm of "everything is a file":
    There is no conceptional difference between FilePaths referring
    to plain files or directories.

    A FilePath is implicitly associated with an operating system via its
    host part. The path part of a FilePath is internally stored
    with forward slashes, independent of the associated OS.

    The path parts of FilePaths associated with Windows (and macOS,
    unless selected otherwise in the settings) are compared case-insensitively
    to each other.
    Note that comparisons for equivalence generally need out-of-band
    knowledge, as there may be multiple FilePath representations for
    the same file (e.g. different access methods may lead to the same
    file).

    There are several conversions between FilePath and other string-like
    representations:

    \list

    \li FilePath::fromUserInput()

        Convert string-like data from sources originating outside of
        \QC, e.g. from human input in GUI controls, from environment
        variables and from command-line parameters to \QC.

        The input can contain both slashes and backslashes and will
        be parsed and normalized.

    \li FilePath::nativePath()

        Converts the FilePath to the slash convention of the associated
        OS and drops the scheme and host parts.

        This is useful to interact with the facilities of the associated
        OS, e.g. when passing this FilePath as an argument to a command
        executed on the associated OS.

        \note The FilePath passed as executable to a CommandLine is typically
        not touched by user code. The Process will use it to determine
        the remote system and apply the necessary conversions internally.

    \li FilePath::toFSPathString()

        Converts the FilePath to a [drive:]/__qtc_devices__/scheme/host/path
        string.

        The result works in most cases also with remote setups and QDir/QFileInfo
        but is slower than direct FilePath use and should only be used when
        proper porting to FilePath is too difficult, or not possible, e.g.
        when external Qt based libraries are used that do not use FilePath.

    \li FilePath::toUserOutput()

        Converts the FilePath to the slash convention of the associated
        OS and retains the scheme and host parts.

        This is rarely useful for remote paths as there is practically
        no consumer of this style.

    \li FilePath::displayName()

        Converts the FilePath to the slash convention of the associated
        OS and adds the scheme and host as a " on <device>" suffix.

        This is useful for static user-facing output in the GUI.

    \li FilePath::fromVariant(), FilePath::toVariant()

        These are used to interface QVariant-based API, e.g.
        settings or item model (internal) data.

    \li FilePath::toUrlishString()

        Converts the FilePath to a scheme://host/path string.

        Mostly used in legacy code and for debugging reasons.

        In almost all cases, use of one of the more specialized conversion
        above is more appropriate.

    \endlist

    Conversion of string-like data should always happen at the outer boundary
    of \QC code, using \c fromUserInput() for in-bound communication,
    and depending on the medium \c nativePath() or \c displayName() for out-bound
    communication.

    Communication with QVariant based Qt API should use \c fromVariant() and
    \c toVariant().

    Uses of \c toUrlishString() should be phased out by transforming
    code from QString based file path to FilePath. An exception here are
    fragments of paths of a FilePath that are later used with \c pathAppended()
    or similar which should be kept as QString.

    UNC paths will retain their "//" begin, and are recognizable by this.
*/

FilePath::FilePath()
{
}

/*!
   Constructs a FilePath from \a info.
*/
FilePath FilePath::fromFileInfo(const QFileInfo &info)
{
    return FilePath::fromString(info.absoluteFilePath());
}

/*!
   Returns a QFileInfo.
*/
QFileInfo FilePath::toFileInfo() const
{
    return QFileInfo(toFSPathString());
}

/*!
    Constructs a FilePath from \a variant.

    \sa toVariant()
*/
FilePath FilePath::fromVariant(const QVariant &variant)
{
    return fromSettings(variant); // FIXME: Use variant.value<FilePath>()
}

/*!
    Constructs a FilePath from \a url.

    \sa toUrl()
*/
FilePath FilePath::fromUrl(const QUrl &url)
{
    FilePath result;
    if (url.isLocalFile())
        return FilePath::fromString(doCleanPath(url.toLocalFile()));

    const QString host = [&] {
        // <user>:<password>@<host>:<port>
        const QString port = url.port() > 0 ? QString::number(url.port()) : QString();
        QString result = url.userName();
        if (!url.password().isEmpty())
            result += ':' + url.password();
        if (!result.isEmpty())
            result += '@';
        result += url.host();
        if (!port.isEmpty())
            result += ':' + port;
        return result;
    }();

    return FilePath::fromParts(url.scheme(), host, url.path());
}

/*!
    Constructs a FilePath from the \a scheme, \a host, and \a path parts.

    \sa scheme(), host(), path()
*/
FilePath FilePath::fromParts(const QStringView scheme, const QStringView host, const QStringView path)
{
    FilePath result;
    result.setParts(scheme, host, path);
    return result;
}

/*!
    Constructs a local FilePath with only the path part set to \a path.
    The scheme and host parts are left empty.
*/
FilePath FilePath::fromPathPart(const QStringView path)
{
    FilePath result;
    result.m_data = path.toString();
    result.m_pathLen = path.size();
    return result;
}

/*!
    Constructs a local FilePath by joining the given path \a components with '/'.

    If \a components is empty, an empty FilePath is returned.
    If the first component is '/', the resulting path will be absolute.

    \sa pathComponents()
*/
FilePath FilePath::fromPathComponents(const QList<QStringView> &components)
{
    auto it = components.cbegin();
    if (it == components.cend())
        return FilePath();

    QString path;
    if (components.front() == '/') {
        path = '/';
        ++it;
    }
    for (; it != components.cend(); ++it) {
        path += *it;
        if (it + 1 != components.cend())
            path += '/';
    }

    return FilePath::fromPathPart(path);
}

/*!
    Returns the current working directory as a FilePath.
*/
FilePath FilePath::currentWorkingPath()
{
    return FilePath::fromString(QDir::currentPath());
}

/*!
    Returns \c true if this path is a filesystem root
    (for example, "/" on Unix or "C:/" on Windows).
*/
bool FilePath::isRootPath() const
{
    if (!isLocal()) {
        const QStringView path = pathView();
        if (osType() != OsTypeWindows)
            return path == u"/";

        // A path is a root exactly when it consists of nothing but its root part,
        // that is, a drive root ("c:/"), a bare drive ("c:") or a UNC share root.
        // The drive letter is always the first path character (see setFromString()),
        // never preceded by a slash, so rootLength() alone captures all cases.
        return !path.isEmpty() && rootLength(path) == path.size();
    }

    return QDir(path()).isRoot();
}

/*!
    Returns \c true if this path refers to a Qt resource file,
    that is, if it has the "qrc" scheme or its path starts with ':'.
*/
bool FilePath::isResourceFile() const
{
    if (scheme() == u"qrc")
        return true;
    if (!isLocal())
        return false;
    return pathView().startsWith(':');
}

QString FilePath::encodedHost() const
{
    QString result = host().toString();
    result.replace('%', "%25");
    result.replace('/', "%2f");
    return result;
}

static QString decodeHost(QString host)
{
    return host.replace("%25", "%").replace("%2f", "/");
}

/*!
    Returns a QString for passing through QString based APIs.

    \note This is obsolete API and should be replaced by extended use
    of proper \c FilePath, or, in case this is not possible by \c toFSPathString().

    This uses a scheme://host/path setup and is, together with
    fromString, used to pass FilePath through \c QString using
    code paths.

    The result is not useful for use with \c QDir and \c QFileInfo
    and gets destroyed by some operations like \c QFileInfo::canonicalFile.

    \sa toFSPathString()
*/
QString FilePath::toUrlishString() const
{
    if (scheme() == u"unc") {
        // Reconstitute the UNC path with the server from the host part.
        QString result(QLatin1String("//"));
        result += host();
        result += path();
        return result;
    }

    if (isLocal())
        return path();

    if (pathView().isEmpty())
        return scheme() + "://" + encodedHost();

    if (isRelativePath())
        return scheme() + "://" + encodedHost() + "/./" + pathView();
    if (isWindowsDriveLetter(pathView().at(0)))
        return scheme() + "://" + encodedHost() + "/" + pathView();
    return scheme() + "://" + encodedHost() + pathView();
}

/*!
 * Returns \c true if this file path compares equal to \a other case-sensitively.
 * This is relevant on semi-case sensitive systems like Windows with NTFS.
 * \sa {https://bugreports.qt.io/browse/QTCREATORBUG-30846}{QTCREATORBUG-30846}
 */
bool FilePath::equalsCaseSensitive(const FilePath &other) const
{
    return pathView().compare(other.pathView(), Qt::CaseSensitive) == 0 && host() == other.host()
           && scheme() == other.scheme();
}

/*!
    \class Utils::FilePathWatcher
    \inmodule QtCreator

    \brief The FilePathWatcher class watches a file at a path for editing,
    renaming, or deletion.
*/

/*!
    Returns a FilePathWatcher for each given path.

    The returned FilePathWatcher emits its signal when the file at this path
    is modified, renamed, or deleted. The signal is emitted in the calling thread.
    If called from a non-main thread, it might take a while until the signal
    starts to be emitted.

    \sa FilePathWatcher
*/
std::vector<Result<std::unique_ptr<FilePathWatcher>>> FilePath::watch(const FilePaths &paths)
{
    if (paths.isEmpty())
        return {};

    using WatchResult = std::vector<Result<std::unique_ptr<FilePathWatcher>>>;
    if (paths.size() == 1) {
        const Result<DeviceFileAccessPtr> access = paths.front().fileAccess();
        if (access)
            return {(*access)->watch(paths)};
        return {};
    }

    WatchResult allResults;
    allResults.reserve(paths.size());
    // Sort into device file access instances, so we can call watch() in bulk on them
    std::unordered_map<DeviceFileAccessPtr, FilePaths> accesses;
    for (const FilePath &path : paths) {
        const Result<DeviceFileAccessPtr> access = path.fileAccess();
        if (access)
            accesses[*access].append(path);
    }
    for (const auto &fileAccess : accesses) {
        WatchResult results = fileAccess.first->watch(fileAccess.second);
        for (auto &result : results)
            allResults.push_back(std::move(result));
    }
    return allResults;
}

/*!
    \deprecated Use FilePaths::watch() or static FilePath::watch() instead.
*/
Utils::Result<std::unique_ptr<FilePathWatcher>> FilePath::watch() const
{
    std::vector<Result<std::unique_ptr<FilePathWatcher>>> watches = FilePath::watch({*this});
    QTC_ASSERT(
        !watches.empty(),
        return ResultError(
            Tr::tr("Internal DeviceFileAccess error: watch() did not return a result.")));
    return std::move(watches.at(0));
}

void FilePath::openTerminal(const Environment &env) const
{
    deviceFileHooks().openTerminal(*this, env);
}

/*!
    Returns a copy with interned data.
*/
FilePath FilePath::intern() const
{
    FilePath result = *this;
    result.m_data = StringTable::insert(m_data);
    return result;
}

bool FilePath::supportsAtomicSaveFile() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    return (*access)->supportsAtomicSaveFile(*this);
}

bool FilePath::supportsRemoving() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    return (*access)->supportsRemovingFiles();
}

/*!
    Returns a QString for passing on to QString based APIs.

    This uses a /__qtc_devices__/host/path setup.

    This works in most cases also with remote setups and QDir/QFileInfo etc.
    but is slower than direct FilePath use and should only be used when
    proper porting to FilePath is too difficult, or not possible, e.g.
    when external Qt based libraries are used that do not use FilePath.

    \sa fromUserInput()
*/
QString FilePath::toFSPathString() const
{
    const QStringView s = scheme();

    // Schemes the local file system resolves directly are rendered as plain
    // local paths, not __qtc_devices__ entries, so the result is usable with
    // QFile/QFileInfo without a detour through the file system engine.
    if (s.isEmpty() || s == u"file")
        return path();
    if (s == u"qrc") {
        QString result(QLatin1Char(':'));
        result += path();
        return result;
    }
    if (s == u"unc") {
        QString result(QLatin1String("//"));
        result += host();
        result += path();
        return result;
    }

    if (pathView().isEmpty())
        return specialRootPath() + '/' + scheme() + '/' + encodedHost();

    if (isRelativePath())
        return specialRootPath() + '/' + scheme() + '/' + encodedHost() + "/./" + pathView();
    // A drive-letter path ("c:/...") has no leading slash, so insert the separator
    // that divides host and path, mirroring toUrlishString().
    if (isWindowsDriveLetter(pathView().at(0)))
        return specialRootPath() + '/' + scheme() + '/' + encodedHost() + '/' + pathView();
    return specialRootPath() + '/' + scheme() + '/' + encodedHost() + pathView();
}

/*!
    Returns this FilePath as QUrl.
*/
QUrl FilePath::toUrl() const
{
    if (isLocal())
        return QUrl::fromLocalFile(toFSPathString());
    QUrl url;
    url.setScheme(scheme().toString());

    QStringView h = host();
    const auto portSeparatorIdx = h.lastIndexOf(u':');
    url.setHost(h.left(portSeparatorIdx).toString());
    if (portSeparatorIdx >= 0)
        url.setPort(h.mid(portSeparatorIdx + 1).toInt());

    url.setPath(path());
    return url;
}

/*!
    Returns a QString to display to the user, including the device prefix.

    Converts the separators to the native format of the system
    this path belongs to.
*/
QString FilePath::toUserOutput() const
{
    QString tmp = toUrlishString();
    if (!isLocal())
        return tmp;

    if (osType() == OsTypeWindows)
        tmp.replace('/', '\\');
    return tmp;
}

/*!
    Returns a QString to pass to target system native commands, without the device prefix.

    Converts the separators to the native format of the system
    this path belongs to.
*/

QString FilePath::nativePath() const
{
    QString data;
    if (scheme() == u"unc") {
        // Reconstitute the UNC path: the server lives in the host part.
        data = QLatin1String("//");
        data += host();
        data += path();
    } else {
        data = path();
    }
    if (osType() == OsTypeWindows)
        data.replace('/', '\\');
    return data;
}

/*!
    Returns the last path component (the file name) as a QStringView, without any directory path.

    \sa fileName()
*/
QStringView FilePath::fileNameView() const
{
    const QStringView fp = pathView();
    return fp.mid(fp.lastIndexOf('/') + 1);
}

/*!
    Returns the last path component (the file name) as a QString, without any directory path.

    \sa fileNameView(), baseName(), suffix()
*/
QString FilePath::fileName() const
{
    return fileNameView().toString();
}

/*!
    Returns the file name with the \a pathComponents leading directory components included.
    \list
        \li If \a pathComponents is 0, only the file name is returned.
        \li If \a pathComponents is -1, the full path is returned.
        \li If there are fewer path components than \a pathComponents,
            the full URL-ish string is returned.
    \endlist
*/
QString FilePath::fileNameWithPathComponents(int pathComponents) const
{
    QString fullPath = path();

    if (pathComponents < 0)
        return fullPath;
    const QChar slash = QLatin1Char('/');
    int i = fullPath.lastIndexOf(slash);
    if (pathComponents == 0 || i == -1)
        return fullPath.mid(i + 1);
    int component = i + 1;
    // skip adjacent slashes
    while (i > 0 && fullPath.at(--i) == slash)
        ;
    while (i >= 0 && --pathComponents >= 0) {
        i = fullPath.lastIndexOf(slash, i);
        component = i + 1;
        while (i > 0 && fullPath.at(--i) == slash)
            ;
    }

    if (i > 0 && fullPath.lastIndexOf(slash, i) != -1)
        return fullPath.mid(component);

    // If there are no more slashes before the found one, return the entire string
    return toUrlishString();
}

/*!
    Returns the base name of the file without the path.

    The base name consists of all characters in the file up to
    (but not including) the first '.' character.
*/
QString FilePath::baseName() const
{
    const QString &name = fileName();
    return name.left(name.indexOf('.'));
}

/*!
    Returns the complete base name of the file without the path.

    The complete base name consists of all characters in the file up to
    (but not including) the last '.' character. In case of ".ui.qml"
    it will be treated as one suffix.
*/
QString FilePath::completeBaseName() const
{
    const QString &name = fileName();
    if (name.endsWith(".ui.qml"))
        return name.left(name.size() - QString(".ui.qml").size());
    return name.left(name.lastIndexOf('.'));
}

/*!
    Returns the suffix (extension) of the file as QStringView.

    The suffix consists of all characters in the file after
    (but not including) the last '.'. In case of ".ui.qml" it will
    be treated as one suffix.
*/
QStringView FilePath::suffixView() const
{
    const QStringView name = fileNameView();
    if (name.endsWith(u".ui.qml"))
        return u"ui.qml";
    const int index = name.lastIndexOf('.');
    if (index >= 0)
        return name.mid(index + 1);
    return {};
}

/*!
   Returns the suffix (extension) of the file.

    The suffix consists of all characters in the file after
    (but not including) the last '.'. In case of ".ui.qml" it will
    be treated as one suffix.

    \sa suffixView()
*/
QString FilePath::suffix() const
{
    return suffixView().toString();
}

/*!
    Returns whether the suffix (extension) of the file is \a suffix, compared
    with the case sensitivity \a cs.

    The suffix is given without the leading '.'. The case sensitivity of the
    file system the path lives on is not taken into account, pass
    \c Qt::CaseInsensitive where it matters.

    \sa suffixView()
*/
bool FilePath::hasSuffix(QStringView suffix, Qt::CaseSensitivity cs) const
{
    return suffixView().compare(suffix, cs) == 0;
}

/*!
   Returns the complete suffix (extension) of the file.

    The complete suffix consists of all characters in the file after
    (but not including) the first '.'.
*/
QString FilePath::completeSuffix() const
{
    const QString &name = fileName();
    const int index = name.indexOf('.');
    if (index >= 0)
        return name.mid(index + 1);
    return {};
}

/*!
    Returns the path split into its components at '/' boundaries.

    On Windows paths, the drive letter (for example "C:") and root slash
    are returned as separate leading components.

    An initial '/' is returned as a single '/' component.

    \sa fromPathComponents()
*/
QList<QStringView> FilePath::pathComponents() const
{
    QList<QStringView> result;
    QStringView path = pathView();
    int start = 0;

    if (osType() == OsTypeWindows && startsWithDriveLetter()) {
        start = 2;
        result.append(path.mid(0, 2));
        if (path.size() == 2)
            return result;
        else if (path.at(2) == '/') {
            result.append(path.mid(2, 1));
            start = 3;
        }
    }

    while (start < path.size()) {
        int end = path.indexOf('/', start);
        if (end == -1)
            end = path.size();
        // Consider "/" as a path component
        if (end == 0)
            result.append(path.mid(start, 1));
        else
            result.append(path.mid(start, end - start));
        start = end + 1;
    }
    return result;
}

/*!
    Returns the scheme part of the FilePath, such as "docker" or "ssh".

    Returns an empty QStringView for local paths.

    \sa host(), path(), fromParts()
*/
QStringView FilePath::scheme() const
{
    return QStringView{m_data}.mid(m_pathLen, m_schemeLen);
}

/*!
    Returns the host part of the FilePath, identifying the remote file system.

    Returns an empty QStringView for local paths.

    \sa scheme(), path(), fromParts()
*/
QStringView FilePath::host() const
{
    return QStringView{m_data}.mid(m_pathLen + m_schemeLen, m_hostLen);
}

/*!
    Returns the path part of the FilePath as a QStringView, using forward slashes.

    \sa path(), scheme(), host()
*/
QStringView FilePath::pathView() const
{
    return QStringView(m_data.constData(), m_pathLen);
}

/*!
    Returns the path part of the FilePath as a QString, using forward slashes.

    \sa pathView(), scheme(), host()
*/
QString FilePath::path() const
{
    if (m_schemeLen == 0 && m_hostLen == 0)
        return m_data;

    return pathView().toString();
}

/*!
    \fn void FilePath::setParts(const QStringView scheme, const QStringView host, const QStringView path);

    Sets the scheme, host, and path parts of this FilePath to \a scheme, \a host, and \a path.

    \sa fromParts(), scheme(), host(), path()
*/
void FilePath::setParts(const QStringView scheme, const QStringView host, QStringView path)
{
    QTC_CHECK(!scheme.contains('/'));

    if (path.length() >= 3 && path[0] == '/' && path[1] == '.' && path[2] == '/')
        path = path.mid(3);

    m_hash = 0;

    // The equivalent of:
    //   m_data = path.toString() + scheme.toString() + host.toString();
    // but with less copying.
    // Note: The QStringBuilder optimization does not currently work in this case.
    m_schemeLen = scheme.size();
    m_hostLen = host.size();
    m_pathLen = path.size();
    m_data.resize(0);
    m_data.reserve(m_schemeLen + m_hostLen + m_pathLen);
    m_data.append(path);
    m_data.append(scheme);
    m_data.append(host);
}

/*!
    Re-uses or creates a directory at this location.

    Returns a successful \c Result<> if the directory exists and is writable afterwards,
    or an error result describing why the directory could not be created or accessed.

    \sa createDir()
*/
Result<> FilePath::ensureWritableDir() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->ensureWritableDirectory(*this);
}

/*!
    Creates the file at this path if it does not already exist.

    Returns \c true if the file exists or was successfully created, \c false otherwise.
*/
bool FilePath::ensureExistingFile() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<> res = (*access)->ensureExistingFile(*this);
    if (!res) {
        logError("ensureExistingFile", res.error());
        return false;
    }
    return true;
}

/*!
    Returns a bool indicating on whether a process with this FilePath's
    native path is likely to start.

    This is equivalent to \l isExecutableFile() in general.
    On Windows, it might append various suffixes depending on
    \a matchScope.
*/
std::optional<FilePath> FilePath::refersToExecutableFile(MatchScope matchScope) const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const auto res = (*access)->refersToExecutableFile(*this,  matchScope);
    if (!res) {
        logError("refersToExecutableFile", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the temporary directory for the device this path belongs to.

    For local paths, this is equivalent to \c QDir::tempPath().
    For remote devices, the \c TMPDIR, \c TEMP, or \c TMP environment variables
    are checked in order, and "/tmp" is used as a fallback on non-Windows devices.
*/
Result<FilePath> FilePath::tmpDir() const
{
    if (!isLocal()) {
        const Result<Environment> env = deviceEnvironmentWithError();
        if (!env)
            return ResultError(env.error());

        if (env->hasKey("TMPDIR"))
            return withNewPath(env->value("TMPDIR")).cleanPath();
        if (env->hasKey("TEMP"))
            return withNewPath(env->value("TEMP")).cleanPath();
        if (env->hasKey("TMP"))
            return withNewPath(env->value("TMP")).cleanPath();

        if (osType() != OsTypeWindows)
            return withNewPath("/tmp");
        return ResultError(
            Tr::tr("Could not find temporary directory on device %1").arg(displayName()));
    }

    return FilePath::fromUserInput(QDir::tempPath());
}

/*!
    Creates a new temporary file using this path as a template.

    Returns the path of the created temporary file on success, or an error result.
    The caller is responsible for deleting the file when no longer needed.
*/
Result<FilePath> FilePath::createTempFile() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->createTempFile(*this);
}

/*!
    Creates a new temporary directory using this path as a template.

    Returns the path of the created temporary directory on success, or an error result.
    The caller is responsible for removing the directory when no longer needed.
*/
Result<FilePath> FilePath::createTempDir() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->createTempDir(*this);
}

/*!
    Returns \c true if the file at this path has more than one hard link.
*/
bool FilePath::hasHardLinks() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->hasHardLinks(*this);
    if (!res)
        logError("hasHardlinks", res.error());
    return res.has_value() ? *res : false;
}

/*!
    \brief Creates a directory in this location.

    Returns true if the directory could be created, false if not,
    even if it existed before.

    \sa ensureWritableDir()
*/
bool FilePath::createDir() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<> res = (*access)->createDirectory(*this);
    return res.has_value();
}

/*!
    Returns the entries of the directory matching \a filter, optionally sorted by \a sort.

    \sa iterateDirectory()
*/
FilePaths FilePath::dirEntries(const FileFilter &filter, DirSortFlags sort) const
{
    FilePaths result;

    iterateDirectory(
        [&result](const FilePath &path) { result.append(path); return IterationPolicy::Continue; },
        filter
     );

    // FIXME: Not all flags supported here.
    const DirSortFlags sortBy = (sort & DirSortFlag::SortByMask);

    using Predicate = std::function<bool(const FilePath &, const FilePath &)>;

    std::function<void(FilePaths &, Predicate)> sortWithFolders =
        [](FilePaths &result, Predicate predicate) { Utils::sort(result, predicate); };

    if ((sort & DirSortFlag::DirsFirst) != DirSortFlag{}) {
        sortWithFolders = [](FilePaths &result, Predicate predicate) {
            Predicate folderFilter = [predicate](const FilePath &path1, const FilePath &path2) {
                if (path1.isDir() && !path2.isDir())
                    return true;
                if (!path1.isDir() && path2.isDir())
                    return false;
                return predicate(path1, path2);
            };
            Utils::sort(result, folderFilter);
        };
    }

    if (sortBy == DirSortFlag::Name) {
        sortWithFolders(result, [](const FilePath &path1, const FilePath &path2) {
            return path1.fileName() < path2.fileName();
        });
    } else if (sortBy == DirSortFlag::Time) {
        sortWithFolders(result, [](const FilePath &path1, const FilePath &path2) {
            return path1.lastModified() < path2.lastModified();
        });
    }

    if (sort != DirSortFlag::NoSort && (sort & DirSortFlag::Reversed) != DirSortFlag{})
        std::reverse(result.begin(), result.end());

    return result;
}

/*!
    Returns the entries of the directory matching \a filters.

    \sa iterateDirectory()
*/
FilePaths FilePath::dirEntries(DirFilterFlags filters) const
{
    return dirEntries(FileFilter({}, filters));
}

// When searching for executables, also match names carrying the target OS executable suffix,
// so e.g. "qmake" finds "qmake.exe" on a Windows device. Additive, and applied only to plain
// (wildcard-free) names that do not already carry the suffix; a no-op on OSes without an
// executable suffix.
static FileFilter augmentExecutableNameFilters(const FileFilter &filter, OsType osType)
{
    if (!filter.fileFilters.testFlag(DirFilterFlag::Executable) || filter.nameFilters.isEmpty())
        return filter;

    QStringList names = filter.nameFilters;
    for (const QString &name : filter.nameFilters) {
        if (name.contains('*') || name.contains('?') || name.contains('['))
            continue;
        const QString withSuffix = OsSpecificAspects::withExecutableSuffix(osType, name);
        if (withSuffix != name && !names.contains(withSuffix))
            names.append(withSuffix);
    }
    if (names.size() == filter.nameFilters.size())
        return filter;
    return FileFilter(names, filter.fileFilters, filter.iteratorFlags);
}

/*!
    Runs \a callBack on each directory entry matching the \a filter.
*/

Result<> FilePath::iterateDirectory(const IterateDirCallback &callBack, const FileFilter &filter) const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->iterateDirectory(*this, callBack, augmentExecutableNameFilters(filter, osType()));
}

/*!
    Runs \a callBack on each directory entry matching \a filter in each of the \a dirs.

    Every directory in \a dirs is visited even if some fail; the first error
    encountered is returned, or success if all directories were iterated.

    \sa iterateDirectory()
*/
Result<> FilePath::iterateDirectories(const FilePaths &dirs,
                                      const IterateDirCallback &callBack,
                                      const FileFilter &filter)
{
    Result<> result;
    for (const FilePath &dir : dirs) {
        if (const Result<> res = dir.iterateDirectory(callBack, filter); !res && result)
            result = res;
    }
    return result;
}

/*!
    Reads and returns the contents of the file.

    If \a maxSize is not -1, at most \a maxSize bytes are read.
    Reading starts at byte position \a offset.

    Returns an error result if the file could not be read.

    \sa writeFileContents()
*/
Result<QByteArray> FilePath::fileContents(qint64 maxSize, qint64 offset) const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->fileContents(*this, maxSize, offset);
}

/*!
    Ensures that \a other is reachable from this device.

    For local paths, this succeeds only if \a other is also local.
    For remote paths, the device hook is invoked to set up any required connection.

    Returns a successful \c Result<> if \a other is reachable, or an error result otherwise.
*/
Result<> FilePath::ensureReachable(const FilePath &other) const
{
    if (!isLocal()) {
        QTC_ASSERT(
            deviceFileHooks().ensureReachable, return ResultError(Tr::tr("No device hook set.")));
        return deviceFileHooks().ensureReachable(*this, other);
    }
    if (other.isLocal())
        return ResultOk;

    return ResultError(Tr::tr("Cannot reach remote path \"%1\".").arg(other.toUserOutput()));
}

/*!
    Writes \a data to the file, replacing any existing content.

    Returns the number of bytes written on success, or an error result.

    \sa fileContents()
*/
Result<qint64> FilePath::writeFileContents(const QByteArray &data) const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->writeFileContents(*this, data);
}

/*!
    Asynchronously copies this file to \a target, invoking \a cont on completion.

    Returns a handle that can be used to cancel the operation.

    \sa asyncRead(), asyncWrite()
*/
FileStreamHandle FilePath::asyncCopy(const Continuation<> &cont, const FilePath &target) const
{
    return FileStreamerManager::copy(cont, *this, target);
}

/*!
    Asynchronously reads this file, invoking \a cont with the file contents on completion.

    Returns a handle that can be used to cancel the operation.

    \sa asyncWrite(), asyncCopy()
*/
FileStreamHandle FilePath::asyncRead(const Continuation<QByteArray> &cont) const
{
    return FileStreamerManager::read(cont, *this);
}

/*!
    Asynchronously writes \a data to this file, invoking \a cont with the number of bytes
    written on completion.

    Returns a handle that can be used to cancel the operation.

    \sa asyncRead(), asyncCopy()
*/
FileStreamHandle FilePath::asyncWrite(const Continuation<qint64> &cont, const QByteArray &data) const
{
    return FileStreamerManager::write(cont, *this, data);
}

/*!
    Returns \c true if this path refers to the local file system (no scheme, or the scheme "file").
*/
bool FilePath::isLocal() const
{
    return m_schemeLen == 0 || scheme() == u"file" || scheme() == u"unc";
}

/*!
    Returns \c true if \a other refers to the same device (scheme and host) as this path.
*/
bool FilePath::isSameDevice(const FilePath &other) const
{
    if (isLocal() != other.isLocal())
        return false;
    if (isLocal() && other.isLocal())
        return true;

    QTC_ASSERT(deviceFileHooks().isSameDevice, return true);
    return deviceFileHooks().isSameDevice(*this, other);
}

/*!
    Returns \c true if \a other refers to the same file as this path.

    Two paths can refer to the same file even if they are not equal strings, for example
    when one uses a symlink or a different access method. This function uses the device's
    file ID for comparison when the paths differ.

    \sa isSameExecutable(), isSameDevice()
*/
bool FilePath::isSameFile(const FilePath &other) const
{
    if (!isSameDevice(other))
        return false;

    // Early exit if the paths are exactly the same.
    if (pathView().compare(other.pathView(), Qt::CaseSensitive) == 0)
        return true;

    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> isSame = (*access)->isSameFile(*this, other);
    if (!isSame) {
        logError("isSameFile", isSame.error());
        return false;
    }
    return *isSame;
}

static FilePaths appendExeExtensions(const FilePath &executable,
                                     FilePath::MatchScope matchScope)
{
    FilePaths result = {executable};
    const QStringView suffix = executable.suffixView();
    if (executable.osType() == OsTypeWindows && suffix.isEmpty()) {
        switch (matchScope) {
            case FilePath::ExactMatchOnly:
                break;
            case FilePath::WithExeSuffix:
                result.append(executable.stringAppended(".exe"));
                break;
            case FilePath::WithBatSuffix:
                result.append(executable.stringAppended(".bat"));
                break;
            case FilePath::WithExeOrBatSuffix:
                result.append(executable.stringAppended(".exe"));
                result.append(executable.stringAppended(".bat"));
                break;
            case FilePath::WithAnySuffix: {
                // Check all the executable extensions on windows:
                // PATHEXT is only used if the executable has no extension.
                // PATHEXT comes from the host, so it is only meaningful on a Windows host; for a
                // Windows target reached from another host, fall back to the conventional set.
                static const QStringList hostExtensions = Environment::systemEnvironment()
                    .expandedValueForKey("PATHEXT").split(';', Qt::SkipEmptyParts);
                static const QStringList defaultExtensions
                    = {".com", ".exe", ".bat", ".cmd", ".vbs", ".vbe", ".js", ".jse",
                       ".wsf", ".wsh", ".msc"};
                const QStringList &extensions
                    = hostExtensions.isEmpty() ? defaultExtensions : hostExtensions;
                for (const QString &ext : extensions)
                    result.append(executable.stringAppended(ext.toLower()));
                break;
            }
            default:
                break;
        }
    }
    return result;
}

/*!
    Returns \c true if \a other refers to the same executable as this path,
    considering possible platform-specific suffixes such as ".exe" or ".bat".

    \sa isSameFile()
*/
bool FilePath::isSameExecutable(const FilePath &other) const
{
    if (*this == other)
        return true;

    if (!isSameDevice(other))
        return false;

    const FilePaths exe1List = appendExeExtensions(*this, WithAnySuffix);
    const FilePaths exe2List = appendExeExtensions(other, WithAnySuffix);
    for (const FilePath &f1 : exe1List) {
        for (const FilePath &f2 : exe2List) {
            if (f1.isSameFile(f2))
                return true;
        }
    }
    return false;
}

/*!
    Returns an empty FilePath if this is not a symbolic link.
*/
FilePath FilePath::symLinkTarget() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<FilePath> res = (*access)->symLinkTarget(*this);
    if (!res) {
        logError("symLinkTarget", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns a copy of this path with the platform-specific executable suffix appended,
    such as ".exe" on Windows.
*/
FilePath FilePath::withExecutableSuffix() const
{
    return withNewPath(OsSpecificAspects::withExecutableSuffix(osType(), path()));
}

/*!
    Returns a copy of this path with \a suffix appended to the path string verbatim.

    Use this for appending suffixes like file extensions. For directory appending, use
    \c pathAppended() or \c operator/() instead.

*/
FilePath FilePath::withSuffix(const QString &suffix) const
{
    return withNewPath(path() + suffix);
}

static bool startsWithWindowsDriveLetterAndSlash(QStringView path)
{
    return path.size() > 2 && path[1] == ':' && path[2] == '/' && isWindowsDriveLetter(path[0]);
}

static bool startsWithWindowsDriveLetter(QStringView path)
{
    if (path.size() > 2 && startsWithWindowsDriveLetterAndSlash(path))
        return true;
    return path.size() == 2 && path[1] == ':' && isWindowsDriveLetter(path[0]);
}

// Drive-letter and root handling is centralized in the helpers above and in
// rootLength() below. They share two invariants of the internally stored path:
//   - separators are always forward slashes, and
//   - a Windows drive letter, if present, is the very first character of the
//     path, never preceded by a slash (canonicalized in setFromString()).
// These helpers are deliberately OS-agnostic (they never consult osType(), which
// is a potentially expensive device hook for remote paths). The trade-off is that
// "C:/..." is classified as absolute even for paths associated with non-Windows
// systems; in practice such paths do not occur.

static bool isAbsolutePathHelper(QStringView path)
{
    if (path.startsWith('/'))
        return true;
    if (startsWithWindowsDriveLetterAndSlash(path))
        return true;
    if (path.startsWith(':')) // QRC
        return true;
    return false;
}

int FilePath::rootLength(const QStringView path)
{
    if (path.size() == 0)
        return 0;

    if (path.size() == 1)
        return path[0] == '/' ? 1 : 0;

    if (path[0] == '/' && path[1] == '/') { // UNC, FIXME: Incomplete
        if (path.size() == 2)
            return 2; // case deviceless UNC root - assuming there's such a thing.
        const int pos = path.indexOf('/', 2);
        if (pos == -1)
            return path.size(); // case   //localhost
        return pos + 1;     // case   //localhost/*
    }

    if (startsWithWindowsDriveLetterAndSlash(path))
        return 3; // FIXME-ish: same assumption as elsewhere: we assume "x:/" only ever appears as root
    if (path.size() == 2 && startsWithWindowsDriveLetter(path))
        return 2;

    if (path[0] == '/')
        return 1;

    return 0;
}

int FilePath::schemeAndHostLength(const QStringView path)
{
    static const QLatin1String colonSlashSlash("://");

    const int sep = path.indexOf(colonSlashSlash);
    if (sep == -1)
        return 0;

    const int pos = path.indexOf('/', sep + 3);
    if (pos == -1) // Just   scheme://host
        return path.size();

    return pos + 1;  // scheme://host/ plus something
}

static QString normalizePathSegmentHelper(const QString &name, bool normalizeMacroContainingPaths)
{
    const int len = name.size();

    if (len == 0)
        return name;

    if (name.contains("%{") && !normalizeMacroContainingPaths)
        return name;

    int i = len - 1;
    QVarLengthArray<char16_t> outVector(len);
    int used = len;
    char16_t *out = outVector.data();
    const ushort *p = reinterpret_cast<const ushort *>(name.data());
    const ushort *prefix = p;
    int up = 0;

    const int prefixLength = name.at(0) == u'/' ? 1 : 0;

    p += prefixLength;
    i -= prefixLength;

    // replicate trailing slash (i > 0 checks for emptiness of input string p)
    // except for remote paths because there can be /../ or /./ ending
    if (i > 0 && p[i] == '/') {
        out[--used] = '/';
        --i;
    }

    while (i >= 0) {
        if (p[i] == '/') {
            --i;
            continue;
        }

        // remove current directory
        if (p[i] == '.' && (i == 0 || p[i - 1] == '/')) {
            --i;
            continue;
        }

        // detect up dir
        if (i >= 1 && p[i] == '.' && p[i - 1] == '.' && (i < 2 || p[i - 2] == '/')) {
            ++up;
            i -= i >= 2 ? 3 : 2;
            continue;
        }

        // prepend a slash before copying when not empty
        if (!up && used != len && out[used] != '/')
            out[--used] = '/';

        // skip or copy
        while (i >= 0) {
            if (p[i] == '/') {
                --i;
                break;
            }

            // actual copy
            if (!up)
                out[--used] = p[i];
            --i;
        }

        // decrement up after copying/skipping
        if (up)
            --up;
    }

    // Indicate failure when ".." are left over for an absolute path.
    //    if (ok)
    //        *ok = prefixLength == 0 || up == 0;

    // add remaining '..'
    while (up) {
        if (used != len && out[used] != '/') // is not empty and there isn't already a '/'
            out[--used] = '/';
        out[--used] = '.';
        out[--used] = '.';
        --up;
    }

    bool isEmpty = used == len;

    if (prefixLength) {
        if (!isEmpty && out[used] == '/') {
            // Even though there is a prefix the out string is a slash. This happens, if the input
            // string only consists of a prefix followed by one or more slashes. Just skip the slash.
            ++used;
        }
        for (int i = prefixLength - 1; i >= 0; --i)
            out[--used] = prefix[i];
    } else {
        if (isEmpty) {
            // After resolving the input path, the resulting string is empty (e.g. "foo/.."). Return
            // a dot in that case.
            out[--used] = '.';
        } else if (out[used] == '/') {
            // After parsing the input string, out only contains a slash. That happens whenever all
            // parts are resolved and there is a trailing slash ("./" or "foo/../" for example).
            // Prepend a dot to have the correct return value.
            out[--used] = '.';
        }
    }

    // If path was not modified return the original value
    if (used == 0)
        return name;
    return QString::fromUtf16(out + used, len - used);
}

QString doCleanPath(const QString &input_, bool normalizeMacroContainingPaths /*= false*/)
{
    QString input = input_;
    if (input.contains('\\'))
        input.replace('\\', '/');

    if (input.startsWith("//?/")) {
        input = input.mid(4);
        if (input.startsWith("UNC/"))
            input = '/' + input.mid(3); // trick it into reporting two slashs at start
    }

    int prefixLen = 0;
    const int shLen = FilePath::schemeAndHostLength(input);
    if (shLen > 0) {
        prefixLen = shLen + FilePath::rootLength(input.mid(shLen));
    } else {
        prefixLen = FilePath::rootLength(input);
        if (prefixLen > 0 && input.at(prefixLen - 1) == '/')
            --prefixLen;
    }

    // We need to preserve a leading ./ for remote paths.
    bool reAddDotSlash = false;

    QString path = input.mid(prefixLen);
    if (shLen > 0 && path.startsWith("./"))
        reAddDotSlash = true;

    path = normalizePathSegmentHelper(path, normalizeMacroContainingPaths);

    if (reAddDotSlash) {
        if (!path.startsWith("./"))
            path.prepend("./");
        else
            QTC_CHECK(false);
    }

    // Strip away last slash except for root directories
    if (path.size() > 1 && path.endsWith(u'/'))
        path.chop(1);

    return input.left(prefixLen) + path;
}

/*!
    Finds the parent directory of the file path.

    Returns an empty file path if the file path is already
    a root level directory.

    Returns a file path with the last segment removed.
*/
FilePath FilePath::parentDir() const
{
    const QString basePath = path();
    if (basePath.isEmpty())
        return {};

    const QString path = basePath
                         + (basePath.endsWith('/') ? QLatin1String("..") : QLatin1String("/.."));

    bool normalizeMacroContainingPaths = false;

    if (path.contains("%{")) {
        if (exists())
            normalizeMacroContainingPaths = true;
        else
            return withNewPath(path);
    }

    const QString parent = doCleanPath(path, normalizeMacroContainingPaths);
    if (parent == path)
        return *this;

    return withNewPath(parent);
}

/*!
    Returns the absolute path of the parent directory of this path.

    If this is a relative path, it is resolved against the current working directory first.

    \sa absoluteFilePath(), parentDir()
*/
FilePath FilePath::absolutePath() const
{
    if (isLocal() && isEmpty())
        return *this;
    const FilePath parentPath = isAbsolutePath()
                                    ? parentDir()
                                    : FilePath::currentWorkingPath().resolvePath(*this).parentDir();
    return parentPath.isEmpty() ? *this : parentPath;
}

/*!
    Returns an absolute version of this path, resolving "." and ".." components.

    If this path is already absolute, it is cleaned and returned as-is.
    If this path is relative, it is resolved against the current working directory.

    \sa absolutePath(), cleanPath()
*/
FilePath FilePath::absoluteFilePath() const
{
    if (isAbsolutePath())
        return cleanPath();
    if (isLocal() && isEmpty())
        return cleanPath();

    return FilePath::currentWorkingPath().resolvePath(*this);
}

const QString &FilePath::specialRootName()
{
    static const QString rootName = "__qtc_devices__";
    return rootName;
}

const QString &FilePath::specialRootPath()
{
    static const QString rootPath = HostOsInfo::root().path() + u"__qtc_devices__";
    return rootPath;
}

const QString &FilePath::specialDeviceRootName()
{
    static const QString deviceRootName = "device";
    return deviceRootName;
}

const QString &FilePath::specialDeviceRootPath()
{
    static const QString deviceRootPath = HostOsInfo::root().path() + u"__qtc_devices__/device";
    return deviceRootPath;
}

FilePath FilePath::normalizedPathName() const
{
    FilePath result = *this;
    if (isLocal()) // FIXME: Assumes no remote Windows and Mac for now.
        result.setParts(scheme(), host(), FileUtils::normalizedPathName(path()));
    return result;
}

/*!
    Converts the file path to the slash convention of the associated
    OS and adds the scheme and host as a " on <device>" suffix.

    This is useful for static user-facing output in the GUI.

    If \a args is not empty, it is added to the output after the file path:
    "<path> <args> on <device>".
*/
QString FilePath::displayName(const QString &args) const
{
    QString deviceName;
    if (!isLocal()) {
        QTC_ASSERT(deviceFileHooks().deviceDisplayName, return nativePath());
        deviceName = deviceFileHooks().deviceDisplayName(*this);
    }

    const QString fullPath = nativePath();

    if (args.isEmpty()) {
        if (deviceName.isEmpty())
            return fullPath;

        return Tr::tr("%1 on %2", "File on device").arg(fullPath, deviceName);
    }

    if (deviceName.isEmpty())
        return fullPath + ' ' + args;

    return Tr::tr("%1 %2 on %3", "File and args on device")
            .arg(fullPath, args, deviceName);
}

QIcon FilePath::icon() const
{
    if (isRootPath()) {
        if (deviceFileHooks().deviceIcon)
            return deviceFileHooks().deviceIcon(*this);
    }
    return FileIconProvider::icon(*this);
}

/*!
    \fn FilePath FilePath::fromString(const QString &filepath)

    Constructs a FilePath from \a filepath

    \a filepath is not checked for validity. It can be given in the following forms:

    \list
    \li  /some/absolute/local/path
    \li  some/relative/path
    \li  scheme://host/absolute/path
    \li  scheme://host/./relative/path    \note the ./ is verbatim part of the path
    \endlist

    Some decoding happens when parsing the \a filepath
    A sequence %25 present in the host part is replaced by % in the host name,
    a sequence %2f present in the host part is replaced by / in the host name.

    The path part might consist of several parts separated by /, independent
    of the platform or file system.

    To create FilePath objects from strings possibly containing backslashes as
    path separator, use \c fromUserInput.

    \sa toFSPathString, toUserOutput, fromUserInput
*/
FilePath FilePath::fromString(const QString &filepath)
{
    FilePath fn;
    fn.setFromString(filepath);
    return fn;
}

void FilePath::setPath(QStringView path)
{
    setParts(scheme(), host(), path);
}

void FilePath::setFromString(const QString &fileNameStr)
{
    QStringView fileNameView = QStringView{fileNameStr};

    static const QStringView qtcDevSlash(u"__qtc_devices__/");
    static const QStringView colonSlashSlash(u"://");

#if 1
    // FIXME: Remove below once the calling code is adjusted
    QString dummy;
    const QString *effective = &fileNameStr;
    if (fileNameView.contains(u'\\')) {
        QTC_CHECK(false);
        dummy = fileNameStr;
        dummy.replace('\\', '/');
        effective = &dummy;
        fileNameView = dummy;
    }
#endif

    const auto setDirectly = [&]{
        m_data = *effective;
        m_schemeLen = 0;
        m_hostLen = 0;
        m_pathLen = effective->size();
    };

    const QChar slash('/');

    bool startsWithQtcSlashDev = false;
    QStringView withoutQtcDeviceRoot = fileNameView;
    if (fileNameView.startsWith(slash) && fileNameView.mid(1).startsWith(qtcDevSlash)) {
        startsWithQtcSlashDev = true;
        withoutQtcDeviceRoot = withoutQtcDeviceRoot.mid(1 + qtcDevSlash.size());
    } else if (fileNameView.size() > 3 && isWindowsDriveLetter(fileNameView.at(0))
               && fileNameView.at(1) == ':' && fileNameView.mid(3).startsWith(qtcDevSlash)) {
        startsWithQtcSlashDev = true;
        withoutQtcDeviceRoot = withoutQtcDeviceRoot.mid(3 + qtcDevSlash.size());
    }

    if (startsWithQtcSlashDev) {
        const int firstSlash = withoutQtcDeviceRoot.indexOf(slash);

        if (firstSlash != -1) {
            const QString scheme = withoutQtcDeviceRoot.left(firstSlash).toString();
            const int secondSlash = withoutQtcDeviceRoot.indexOf(slash, firstSlash + 1);
            const QString host = decodeHost(
                withoutQtcDeviceRoot.mid(firstSlash + 1, secondSlash - firstSlash - 1).toString());
            if (secondSlash != -1) {
                QStringView path = withoutQtcDeviceRoot.mid(secondSlash);
                // Canonicalize to the drive-letter-first form, as for the
                // "scheme://host/c:/..." case below: the slash separating host
                // and path is not part of the path.
                if (path.size() > 1 && path[0] == '/' && startsWithWindowsDriveLetter(path.mid(1)))
                    path = path.mid(1);
                setParts(scheme, host, path);
                return;
            }

            setParts(scheme, host, u"/");
            return;
        }

        setDirectly();
        return;
    }

    const int firstSlash = fileNameView.indexOf(slash);
    const int schemeEnd = fileNameView.indexOf(colonSlashSlash);
    if (schemeEnd != -1 && schemeEnd < firstSlash) {
        // This is a pseudo Url, we can't use QUrl here sadly.
        const QStringView scheme = fileNameView.left(schemeEnd);
        int hostEnd = fileNameView.indexOf(slash, schemeEnd + 3);
        const QString host = decodeHost(
                    fileNameView.mid(schemeEnd + 3, hostEnd - schemeEnd - 3).toString());

        // Canonicalize the path part to the drive-letter-first form: the slash that
        // separates host and path in "scheme://host/c:/..." is a Url separator, not
        // part of the path, so the stored path becomes "c:/..." rather than "/c:/...".
        // All drive-letter reasoning (rootLength(), isAbsolutePath(), isRootPath())
        // relies on this: a drive letter is never preceded by a slash.
        QStringView path = fileNameView.mid(hostEnd);
        if (!path.isEmpty() && path[0] == '/' && startsWithWindowsDriveLetter(path.mid(1)))
            hostEnd++;

        setParts(scheme, host, hostEnd != -1 ? fileNameView.mid(hostEnd) : QStringView());
        return;
    }

    if (fileNameView.startsWith(u"/./")) {
        setParts({}, {}, fileNameView.mid(3));
        return;
    }

    // UNC paths "//server/share/..." map to the "unc" scheme with the server
    // in the host part. The Win32 namespaces "//?/..." (extended-length) and
    // "//./..." (devices) are not network shares, so they stay plain paths.
    if (fileNameView.size() > 2 && fileNameView[0] == slash && fileNameView[1] == slash
            && fileNameView[2] != slash && fileNameView[2] != '?' && fileNameView[2] != '.') {
        const int hostEnd = fileNameView.indexOf(slash, 2);
        const QStringView host = hostEnd == -1 ? fileNameView.mid(2)
                                               : fileNameView.mid(2, hostEnd - 2);
        const QStringView path = hostEnd == -1 ? QStringView(u"/") : fileNameView.mid(hostEnd);
        setParts(u"unc", host, path);
        return;
    }

    setDirectly();
}

Result<DeviceFileAccessPtr> FilePath::fileAccess() const
{
    if (isLocal())
        return DesktopDeviceFileAccess::instance();

    if (!deviceFileHooks().fileAccess) {
        // Happens during startup and in tst_fsengine
        QTC_CHECK(false);
        return DesktopDeviceFileAccess::instance();
    }

    return deviceFileHooks().fileAccess(*this);
}

bool FilePath::hasFileAccess() const
{
    const Result<DeviceFileAccessPtr> access = fileAccess();
    return access.has_value();
}

FilePathInfo FilePath::filePathInfo() const
{
    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<FilePathInfo> res = (*access)->filePathInfo(*this);
    if (!res) {
        logError("filePathInfo", res.error());
        return {};
    }
    return *res;
}

/*!
   Returns a bool indicating whether a file or directory with this FilePath exists.
*/
bool FilePath::exists() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->exists(*this);
    if (!res) {
        logError("exists", res.error());
        return false;
    }
    return *res;
}

/*!
    Returns a bool indicating whether this is an executable file.
*/
bool FilePath::isExecutableFile() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isExecutableFile(*this);
    if (!res) {
        logError("isExecutableFile", res.error());
        return false;
    }
    return *res;
}

/*!
    Returns a bool indicating whether this is a writable directory.
*/
bool FilePath::isWritableDir() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isWritableDirectory(*this);
    if (!res) {
        logError("isWritableDir", res.error());
        return false;
    }
    return *res;
}

/*!
    Returns a bool indicating whether this is a writable file.
*/
bool FilePath::isWritableFile() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isWritableFile(*this);
    if (!res) {
        logError("isWritableFile", res.error());
        return false;
    }
    return *res;
}

bool FilePath::isReadableFile() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isReadableFile(*this);
    if (!res) {
        logError("isReadableFile", res.error());
        return false;
    }
    return *res;
}

bool FilePath::isReadableDir() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isReadableDirectory(*this);
    if (!res) {
        logError("isReadableDir", res.error());
        return false;
    }
    return *res;
}

bool FilePath::isFile() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isFile(*this);
    if (!res) {
        logError("isFile", res.error());
        return false;
    }
    return *res;
}

bool FilePath::isDir() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isDirectory(*this);
    if (!res) {
        logError("isDir", res.error());
        return false;
    }
    return *res;
}

bool FilePath::isSymLink() const
{
    if (isEmpty())
        return false;

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return false;

    const Result<bool> res = (*access)->isSymLink(*this);
    if (!res) {
        logError("isSymLink", res.error());
        return false;
    }
    return *res;
}

/*!
    Constructs a FilePath from \a filepath. The \a defaultExtension is appended
    to \a filepath if that does not have an extension already.

    \a filepath is not checked for validity.
*/
FilePath FilePath::fromStringWithExtension(const QString &filepath, const QString &defaultExtension)
{
    if (filepath.isEmpty() || defaultExtension.isEmpty())
        return FilePath::fromString(filepath);

    FilePath rc = FilePath::fromString(filepath);
    // Add extension unless user specified something else
    const QChar dot = QLatin1Char('.');
    if (!rc.fileName().contains(dot)) {
        if (!defaultExtension.startsWith(dot))
            rc = rc.stringAppended(dot);
        rc = rc.stringAppended(defaultExtension);
    }
    return rc;
}

/*!
    Constructs a FilePath from \a filePath

    The path \a filePath is cleaned, and a leading \c ~ or \c ~user is replaced
    by the corresponding home directory on the local machine.
*/
FilePath FilePath::fromUserInput(const QString &filePath)
{
    const FilePath result = FilePath::fromString(doCleanPath(filePath));
    if (result.path().startsWith('~')) {
        if (const Result<FilePath> expanded = result.withTildeExpanded())
            return *expanded;
    }
    return result;
}

/*!
    Constructs a FilePath from \a filename with \a filenameSize, which is
    encoded as UTF-8.

   \a filename is not checked for validity.
*/
FilePath FilePath::fromUtf8(const char *filename, int filenameSize)
{
    return FilePath::fromString(QString::fromUtf8(filename, filenameSize));
}

/*!
    Constructs a FilePath from the QVariant \a variant as stored by \c toSettings().

    \sa toSettings(), fromVariant()
*/
FilePath FilePath::fromSettings(const QVariant &variant)
{
    if (variant.typeId() == QMetaType::QUrl) {
        const QUrl url = variant.toUrl();
        return FilePath::fromParts(url.scheme(), url.host(), url.path());
    }

    // The installer sometimes fails and adds "docker:/..." instead of "docker://...
    // So we fix these paths here in those cases.
    QString data = variant.toString();
    if (data.size() > 8 && data.startsWith("docker:/") && data[8] != '/') {
        qWarning() << "Broken path in settings:" << data << ", applying workaround.";
        data.insert(8, '/');
    }

    return FilePath::fromUserInput(data);
}

FilePaths FilePath::fromSettingsList(const QVariant &variant)
{
    return FilePaths::fromSettings(variant);
}

QVariant FilePath::toSettingsList(const FilePaths &filePaths)
{
    return filePaths.toSettings();
}

/*!
    Returns the FilePath as a QVariant suitable for storing in settings.

    \sa fromSettings(), toVariant()
*/
QVariant FilePath::toSettings() const
{
    return toUrlishString();
}

FilePaths FilePaths::fromSettings(const QVariant &variant)
{
    // QVariant(QString).toList() would result in a list of chars
    if (variant.typeId() == QMetaType::QString)
        return FilePaths{FilePath::fromSettings(variant)};
    return FilePaths(transform(variant.toList(), &FilePath::fromSettings));
}

QVariant FilePaths::toSettings() const
{
    return transform(*this, &FilePath::toSettings);
}

FilePaths FilePaths::fromStrings(const QStringList &fileNames)
{
    return transform(fileNames, &FilePath::fromString);
}

FilePaths FilePaths::resolvePaths(const FilePath &anchor, const QStringList &fileNames)
{
    FilePaths result;
    for (const QString &fileName : fileNames)
        result.append(anchor.resolvePath(fileName));
    return result;
}

QStringList FilePaths::toFsPathStrings() const
{
    return transform(*this, &FilePath::toFSPathString);
}

QString FilePaths::toUserOutput(const QString &separator) const
{
    return transform(*this, &FilePath::toUserOutput).join(separator);
}

/*!
    Returns the FilePath as a variant.

    To be used for type-agnostic internal interfaces like storage in
    QAbstractItemModels.
*/
QVariant FilePath::toVariant() const
{
    // FIXME: Use qVariantFromValue
    return toSettings();
}

/*!
    Returns whether FilePath is a child of \a s.
*/
bool FilePath::isChildOf(const FilePath &s) const
{
    if (!s.isSameDevice(*this))
        return false;
    if (s.isEmpty())
        return false;
    const QStringView p = pathView();
    const QStringView sp = s.pathView();
    if (p.size() <= sp.size())
        return false;
    if (!p.startsWith(sp, Qt::CaseInsensitive))
        return false;
    // s is root, '/' was already tested in startsWith
    if (sp.endsWith(QLatin1Char('/')))
        return withNewPath(p.mid(0, sp.size()).toString()) == s;

    // s is a directory, next character should be '/' (/tmpdir is NOT a child of /tmp)
    if (p.at(sp.size()) != QLatin1Char('/'))
        return false;

    return withNewPath(p.mid(0, sp.size()).toString()) == s;
}

/*!
   Returns whether \c path() ends with \a s.
*/
bool FilePath::endsWith(const QString &s, Qt::CaseSensitivity cs) const
{
    return pathView().endsWith(s, cs);
}

/*!
   Returns whether \c path() contains \a s.
*/
bool FilePath::contains(const QString &s, Qt::CaseSensitivity cs) const
{
    return pathView().contains(s, cs);
}

/*!
    Returns \c true if the path starts with a Windows drive letter followed by a colon,
    for example: "C:".
*/
bool FilePath::startsWithDriveLetter() const
{
    QStringView p = pathView();
    return p.size() >= 2 && isWindowsDriveLetter(p[0]) && p.at(1) == ':';
}

/*!
    Returns the relative path from \a parent to this.

    Returns an empty \c FilePath if this is not a child of \a parent.
    The result never starts with "../". If this is not under \a parent,
    use \c relativePathFromDir() instead.

    \sa relativePathFromDir(), isChildOf()
*/
FilePath FilePath::relativeChildPath(const FilePath &parent) const
{
    FilePath res;
    if (isChildOf(parent)) {
        QStringView p = pathView().mid(parent.pathView().size());
        if (p.startsWith('/'))
            p = p.mid(1);
        res.setParts(scheme(), host(), p);
    }
    return res;
}

static QString calcRelativePath(const FilePath &absolutePath, const FilePath &absoluteAnchorPath)
{
    if (absolutePath.isEmpty() || absoluteAnchorPath.isEmpty())
        return QString();

    const auto copy = [](auto &&container) {
        FilePaths result;
        std::copy(std::begin(container), std::end(container), inserter(result));
        return result;
    };

    FilePaths absPathParents = copy(PathAndParents(absolutePath));
    FilePaths absAnchorPathParents = copy(PathAndParents(absoluteAnchorPath));

    auto itAbsPath = absPathParents.rbegin();
    auto itAbsAnchorPath = absAnchorPathParents.rbegin();

    const auto isSame = [&]() {
        return itAbsPath != std::rend(absPathParents)
               && itAbsAnchorPath != std::rend(absAnchorPathParents)
               && *(itAbsPath) == *(itAbsAnchorPath);
    };

    while (isSame()) {
        ++itAbsPath;
        ++itAbsAnchorPath;
    }

    QString relativePath;
    bool addslash = false;
    while (itAbsAnchorPath != absAnchorPathParents.rend()) {
        if (addslash)
            relativePath += '/';
        relativePath += u"..";
        addslash = true;
        ++itAbsAnchorPath;
    }
    while (itAbsPath != absPathParents.rend()) {
        if (addslash)
            relativePath += '/';
        relativePath += itAbsPath->fileNameView();
        addslash = true;
        ++itAbsPath;
    }
    if (relativePath.isEmpty())
        return QString(".");
    return relativePath;
}

/*!
    Returns the relative path of FilePath from the directory \a anchorDir.
    FilePath and anchor directory may be files or directories.

    Example usage:

    \code
        FilePath filePath("/foo/b/ar/file.txt");
        QString relativePath = filePath.relativePathFromDir(FilePath("/foo/c"));
        qDebug() << relativePath;
    \endcode

    The debug output will be \c {"../b/ar/file.txt"}.

    \sa relativeNativePathFromDir()
*/
QString FilePath::relativePathFromDir(const FilePath &anchorDir) const
{
    QTC_ASSERT(isSameDevice(anchorDir), return path());

    const FilePath absPath = absoluteFilePath();
    const FilePath absoluteAnchorPath = anchorDir.absoluteFilePath();

    QString relativeFilePath = calcRelativePath(absPath, absoluteAnchorPath);

    return relativeFilePath;
}

/*!
    Returns the relative path from \a anchorDir to this, using the native path separator of
    the associated OS.

    Example usage:

    \code
        FilePath filePath("C:/foo/b/ar/file.txt");
        QString relativePath = filePath.relativePathFromDir(FilePath("C:\\foo\\c"));
        qDebug() << relativePath;
    \endcode

    The debug output will be \c {"..\b\ar\file.txt"}.

    \sa relativePathFromDir()
*/
QString FilePath::relativeNativePathFromDir(const FilePath &anchorDir) const
{
    QString rel = relativePathFromDir(anchorDir);
    if (osType() == OsTypeWindows)
        rel.replace('/', '\\');
    return rel;
}

/*!
    Returns a path corresponding to \a newPath object on the
    same device as the current object.

    This may involve device-specific translations like converting
    windows style paths to unix style paths with suitable file
    system case or handling of drive letters: C:/dev/src -> /c/dev/src

    Example usage:
    \code
        localDir = FilePath("/tmp/workingdir");
        executable = FilePath::fromUrl("docker://123/bin/ls")
        realDir = executable.withNewMappedPath(localDir)
        assert(realDir == FilePath::fromUrl("docker://123/tmp/workingdir"))
    \endcode
*/
FilePath FilePath::withNewMappedPath(const FilePath &newPath) const
{
    QString path = newPath.path();
    if (Result<DeviceFileAccessPtr> access = fileAccess()) {
        path = (*access)->mapToDevicePath(newPath);
    } else if (deviceFileHooks().configuredDevicePath) {
        // A device without file access, such as one that is not connected,
        // can still tell from its configuration where the path goes.
        const FilePath mapped = deviceFileHooks().configuredDevicePath(*this, newPath);
        if (!mapped.isEmpty())
            path = mapped.path();
    }

    FilePath res;
    res.setParts(scheme(), host(), path);
    return res;
}

/*!
    Returns a path with the \a n characters of the local path removed.
    Example usage:
    \code
        backup = FilePath("/tmp/example.txt.backup");
        real = backup.chopped(7);
        assert(real == FilePath("/tmp/example.txt"))
    \endcode
*/

FilePath FilePath::chopped(int n) const
{
    FilePath res;
    res.setParts(scheme(), host(), path().chopped(n));
    return res;
}

FilePath FilePath::withNewFileName(const QString &newFileName) const
{
    const FilePath parent = parentDir();
    if (parent.path() == ".")
        return FilePath::fromString(newFileName);

    return parent / newFileName;
}

/*!
    Returns a FilePath with local path \a newPath on the same device
    as the current object.

    Example usage:
    \code
        devicePath = FilePath("docker://123/tmp");
        newPath = devicePath.withNewPath("/bin/ls");
        assert(realDir == FilePath::fromUrl("docker://123/bin/ls"))
    \endcode
*/
FilePath FilePath::withNewPath(const QString &newPath) const
{
    FilePath res;
    res.setParts(scheme(), host(), newPath);
    return res;
}

/*!
    Returns a copy of the file path with a leading \c ~ or \c ~user expanded to
    the home directory on the path's own device.

    Unlike fromUserInput(), which always resolves against the local machine,
    this queries the device the path belongs to, so it works for remote paths
    as well. For a path that does not start with a tilde the path is returned
    unchanged.
*/
Result<FilePath> FilePath::withTildeExpanded() const
{
    const QString oldPath = path();
    if (!oldPath.startsWith('~'))
        return *this;

    const int slash = oldPath.indexOf('/');
    const QString user = oldPath.mid(1, slash < 0 ? -1 : slash - 1);
    const QString tail = slash < 0 ? QString() : oldPath.mid(slash);

    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    const Result<QString> home = (*access)->homeDirectory(user);
    if (!home)
        return ResultError(home.error());

    return withNewPath(*home + tail);
}

/*!
    Search for a binary corresponding to this object on each directory entry
    specified by \a dirs matching the \a filter with the \a matchScope of the
    file path.

    Example usage:
    \code
        binary = FilePath::fromUrl("docker://123/./make);
        fullPath = binary.searchInDirectories(binary.deviceEnvironment().path());
        assert(fullPath == FilePath::fromUrl("docker://123/usr/bin/make"))
    \endcode
*/

FilePath FilePath::searchInDirectories(const FilePaths &dirs,
                                       const FilePathPredicate &filter,
                                       MatchScope matchScope) const
{
    if (isEmpty())
        return {};

    if (isAbsolutePath()) {
        const FilePaths execs = appendExeExtensions(*this, matchScope);
        for (const FilePath &filePath : execs) {
            if (filePath.isExecutableFile() && (!filter || filter(filePath)))
                return filePath;
        }
        return {};
    }

    QSet<FilePath> alreadyCheckedDirectories;

    for (const FilePath &dir : dirs) {
        // Compare the initial size of the set with the size after insertion to check
        // if the directory was already checked.
        const int initialCount = alreadyCheckedDirectories.count();
        alreadyCheckedDirectories.insert(dir);
        const bool wasAlreadyChecked = alreadyCheckedDirectories.count() == initialCount;

        if (dir.isEmpty() || wasAlreadyChecked)
            continue;

        // Match the executable suffix of the directory's OS, e.g. ".exe" on a Windows device.
        const FilePaths execs = appendExeExtensions(dir.withNewPath(path()), matchScope);
        for (const FilePath &exe : execs) {
            const FilePath filePath = dir / exe.path();
            if (filePath.isExecutableFile() && (!filter || filter(filePath)))
                return filePath;
        }
    }

    return {};
}

/*!
    Returns all executables matching this file name found in any of the \a dirs,
    optionally filtered by \a filter and with executable suffix handling controlled
    by \a matchScope.

    \sa searchInDirectories(), searchAllInPath()
*/
FilePaths FilePath::searchAllInDirectories(const FilePaths &dirs,
                                           const FilePathPredicate &filter,
                                           MatchScope matchScope) const
{
    if (isEmpty())
        return {};

    FilePaths result;
    if (isAbsolutePath()) {
        const FilePaths execs = appendExeExtensions(*this, matchScope);
        for (const FilePath &filePath : execs) {
            if (filePath.isExecutableFile() && (!filter || filter(filePath)))
                result.append(filePath);
        }
        return result;
    }

    QSet<FilePath> alreadyCheckedDirectories;

    for (const FilePath &dir : dirs) {
        // Compare the initial size of the set with the size after insertion to check
        // if the directory was already checked.
        const int initialCount = alreadyCheckedDirectories.count();
        alreadyCheckedDirectories.insert(dir);
        const bool wasAlreadyChecked = alreadyCheckedDirectories.count() == initialCount;

        if (dir.isEmpty() || wasAlreadyChecked)
            continue;

        // Match the executable suffix of the directory's OS, e.g. ".exe" on a Windows device.
        const FilePaths execs = appendExeExtensions(dir.withNewPath(path()), matchScope);
        for (const FilePath &exe : execs) {
            const FilePath filePath = dir / exe.path();
            if (filePath.isExecutableFile() && (!filter || filter(filePath)))
                result.append(filePath);
        }
    }

    return result;
}

static FilePaths dirsFromPath(const FilePath &anchor,
                              const FilePaths &additionalDirs,
                              FilePath::PathAmending amending)
{
    FilePaths directories = anchor.devicePathEnvironmentVariable();

    if (!additionalDirs.isEmpty()) {
        if (amending == FilePath::AppendToPath)
            directories.append(additionalDirs);
        else
            directories = additionalDirs + directories;
    }

    return directories;
}

/*!
    Searches for this executable in the PATH of the associated device.
*/
FilePath FilePath::searchInPath() const
{
    return searchInPath({});
}

/*!
    Searches for this executable in the PATH of the associated device, augmented with
    \a additionalDirs according to \a amending. Optionally filters results with \a filter
    and handles suffixes according to \a matchScope.

    Returns an empty FilePath if the executable is not found.

    \sa searchAllInPath(), searchInDirectories()
*/
FilePath FilePath::searchInPath(const FilePaths &additionalDirs,
                                PathAmending amending,
                                const FilePathPredicate &filter,
                                MatchScope matchScope) const
{
    if (isAbsolutePath())
        return *this;

    const FilePaths directories = dirsFromPath(*this, additionalDirs, amending);
    return searchInDirectories(directories, filter, matchScope);
}

/*!
    Searches for all executables with this name in the PATH of the associated device.
*/
FilePaths FilePath::searchAllInPath() const
{
    return searchAllInPath({});
}

/*!
    Searches for all executables with this name in the PATH of the associated device,
    augmented with \a additionalDirs according to \a amending. Optionally filters results
    with \a filter and handles suffixes according to \a matchScope.

    \sa searchInPath(), searchAllInDirectories()
*/
FilePaths FilePath::searchAllInPath(const FilePaths &additionalDirs,
                                    PathAmending amending,
                                    const FilePathPredicate &filter,
                                    MatchScope matchScope) const
{
    const FilePaths directories = dirsFromPath(*this, additionalDirs, amending);
    return searchAllInDirectories(directories, filter, matchScope);
}

/*!
    Searches for a file or directory named \a fileName of type \a type in this directory
    and all of its ancestor directories.

    Returns the first match found, or an empty FilePath if none is found.

    \sa searchHereAndInParents(const QStringList &, DirFilterFlag)
*/
FilePath FilePath::searchHereAndInParents(const QString &fileName, DirFilterFlags type) const
{
    return searchHereAndInParents(QStringList{fileName}, type);
}

/*!
    Searches for any file or directory in \a fileNames of type \a type in this directory
    and all of its ancestor directories.

    Returns the first match found, or an empty FilePath if none is found.

    \sa searchHereAndInParents(const QString &, DirFilterFlag)
*/
FilePath FilePath::searchHereAndInParents(const QStringList &fileNames, DirFilterFlags type) const
{
    const bool wantFile = type == DirFilterFlag::Files;
    const bool wantDir = type == DirFilterFlag::Dirs;
    QTC_ASSERT(wantFile || wantDir, return {});

    FilePath file;
    const auto constraint = [wantFile, wantDir, &fileNames, &file](const FilePath &dir) {
        for (const QString &fileName : fileNames) {
            const FilePath candidate = dir.pathAppended(fileName);
            if ((wantFile && candidate.isFile()) || (wantDir && file.isDir())) {
                file = candidate;
                return IterationPolicy::Stop;
            }
        }
        return IterationPolicy::Continue;
    };
    searchHereAndInParents(constraint);
    return file;
}

/*!
    Walks this directory and its ancestor directories, invoking \a constraint on each.

    Iteration stops when \a constraint returns \c IterationPolicy::Stop or the root is reached.
*/
void FilePath::searchHereAndInParents(const std::function<IterationPolicy(const FilePath &)> &constraint) const
{
    QTC_ASSERT(!isEmpty(), return);

    FilePath dir = *this;
    if (!isDir())
        dir = dir.parentDir();

    for (const FilePath &parent : PathAndParents(dir)) {
        if (constraint(parent) == IterationPolicy::Stop)
            break;
    }
}

/*!
    Returns the environment of the device this path belongs to.

    For local paths, this is the system environment. For remote paths, the device's
    environment is queried. Asserts and returns an empty environment on failure.

    \sa deviceEnvironmentWithError()
*/
Environment FilePath::deviceEnvironment() const
{
    Result<Environment> env = deviceEnvironmentWithError();
    QTC_ASSERT_RESULT(env, return {});
    return *env;
}

FilePath FilePath::findCmdExe() const
{
    return findCmdExe(deviceEnvironment());
}

FilePath FilePath::findCmdExe(const Environment &env) const
{
    const FilePath fromComspec = withNewPath(FilePath::fromUserInput(env.value("COMSPEC")).path());
    if (fromComspec.isExecutableFile())
        return fromComspec;
    return withNewPath("cmd.exe").searchInPath();
}

/*!
    Returns whether the device this path belongs to can answer questions about
    files, or the reason why it cannot: the device may be unknown to this
    session, or provide no file access.

    Without this, such a path answers every query with "no": it does not exist,
    it is not a directory, it has no entries. That is indistinguishable from a
    path that is simply not there, and reads as an empty answer rather than as
    "cannot look".

    \sa exists()
*/
Result<> FilePath::checkDeviceAccess() const
{
    const Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());
    return ResultOk;
}

/*!
    Returns the environment of the device this path belongs to, or an error result on failure.

    \sa deviceEnvironment()
*/
Result<Environment> FilePath::deviceEnvironmentWithError() const
{
    if (!isLocal()) {
        QTC_ASSERT(deviceFileHooks().environment, return {});
        return deviceFileHooks().environment(*this);
    }
    return Environment::systemEnvironment();
}

Result<Environment> FilePath::sourcedDeviceEnvironment() const
{
    if (isLocal()) {
        if (HostOsInfo::isAnyUnixHost())
            return getUnixEnvironment(FilePath::fromString("env"), osType(), *this);
        if (HostOsInfo::isWindowsHost())
            return getEnvironmentFromBatFile(*this);
    }
    QTC_ASSERT(deviceFileHooks().sourcedEnvironment, return {});
    return deviceFileHooks().sourcedEnvironment(*this);
}

/*!
    Returns the PATH directories of the device this path belongs to,
    with the scheme and host of this path applied to each entry.
*/
FilePaths FilePath::devicePathEnvironmentVariable() const
{
    FilePaths result = deviceEnvironment().path();
    result.setSchemeAndHost(scheme(), host());
    return result;
}

/*!
    Removes duplicate entries from \a files in-place, preserving order.
*/
void FilePath::removeDuplicates(FilePaths &files)
{
    files = Utils::filteredUnique(files);
}

/*!
    Sorts \a files lexicographically by scheme, then host, then path.
*/
void FilePath::sort(FilePaths &files)
{
    std::sort(files.begin(), files.end(), [](const FilePath &a, const FilePath &b) {
        const int scheme = a.scheme().compare(b.scheme());
        if (scheme != 0)
            return scheme < 0;

        const int host = a.host().compare(b.host());
        if (host != 0)
            return host < 0;

        return a.pathView() < b.pathView();
    });
}

static void join(QString &left, const QString &right)
{
    QStringView r(right);
    if (r.startsWith('/'))
        r = r.mid(1);

    if (!left.endsWith('/'))
        left += '/';
    left += r;
}

/*!
    Returns this path with \a path appended, joined by a '/'.

    Backslashes in \a path are normalized to forward slashes.
    This is equivalent to \c {operator/(path)}.

    \sa stringAppended(), operator/()
*/
FilePath FilePath::pathAppended(const QString &path) const
{
    if (path.isEmpty())
        return *this;

    QString other = path;
    other.replace('\\', '/');

    // FIXME: This should possibly be a QTC_UNEXPECTED later
    // but triggers too often currently.
    if (isEmpty())
        return withNewPath(other);

    QString p = this->path();
    join(p, other);

    return withNewPath(p);
}

/*!
    Returns a re-parsed path with \a str appended directly to the URL-ish string representation,
    without inserting a separator.

    \sa pathAppended()
*/
FilePath FilePath::stringAppended(const QString &str) const
{
    return FilePath::fromString(toUrlishString() + str);
}

/*!
    Returns this path with \a str removed from the end of the path part,
    or \c std::nullopt if the path does not end with \a str.
*/
std::optional<FilePath> FilePath::tailRemoved(const QString &str) const
{
    if (pathView().endsWith(str))
        return withNewPath(pathView().chopped(str.size()).toString());
    return {};
}

/*!
    Returns this path with \a str removed from the beginning of the path part,
    or \c std::nullopt if the path does not start with \a str.
*/
std::optional<FilePath> FilePath::prefixRemoved(const QString &str) const
{
    if (pathView().startsWith(str))
        return withNewPath(pathView().mid(str.size()).toString());
    return {};
}

/*!
    Returns the date and time when this file or directory was last modified.

    Returns an invalid QDateTime if the modification time cannot be determined.
*/
QDateTime FilePath::lastModified() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<QDateTime> res = (*access)->lastModified(*this);
    if (!res) {
        logError("lastModified", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the permissions of this file or directory.

    Returns an empty set of permissions if they cannot be determined.

    \sa setPermissions(), makeWritable()
*/
QFile::Permissions FilePath::permissions() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<QFile::Permissions> res = (*access)->permissions(*this);
    if (!res) {
        logError("permissions", res.error());
        return {};
    }
    return *res;
}

/*!
    Sets the permissions of this file or directory to \a permissions.

    Returns a successful \c Result<> on success, or an error result on failure.

    \sa permissions(), makeWritable()
*/
Result<> FilePath::setPermissions(QFile::Permissions permissions) const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    const Result<> res = (*access)->setPermissions(*this, permissions);
    if (!res)
        logError("setPermissions", res.error());
    return res;
}

/*!
    Adds write permission for the owner of this file.

    Returns a successful \c Result<> on success, or an error result on failure.

    \sa setPermissions(), permissions()
*/
Result<> FilePath::makeWritable() const
{
    return setPermissions(permissions() | QFile::WriteUser);
}

/*!
    Returns the OS type of the device this path belongs to.

    For local paths, returns the host OS type. For remote paths, queries the device's OS type.
*/
OsType FilePath::osType() const
{
    if (isLocal())
        return HostOsInfo::hostOs();

    QTC_ASSERT(deviceFileHooks().osType, return HostOsInfo::hostOs());
    return deviceFileHooks().osType(*this);
}

/*!
    Removes the file at this path.

    Returns a successful \c Result<> on success, or an error result on failure.

    \sa removeRecursively()
*/
Result<> FilePath::removeFile() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->removeFile(*this);
}

/*!
    Removes the file or directory at this path. A directory is removed
    with all its contents.

    Returns a successful \c Result<> if the path does not exist.

    \sa removeFile()
*/
Result<> FilePath::removeRecursively() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->removeRecursively(*this);
}

/*!
    Recursively copies the directory or file at this path to \a target.

    If \a isCanceled is set, it is polled while copying, and the copy stops
    with an error result once it returns \c true. Files copied up to that point
    stay in \a target.

    Returns a successful \c Result<> on success, or an error result on failure.

    \sa copyFile(), renameFile()
*/
Result<> FilePath::copyRecursively(const FilePath &target,
                                   const std::function<bool()> &isCanceled) const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->copyRecursively(*this, target, isCanceled);
}

/*!
    Copies this file to \a target.

    Cross-device copying (that is, between different scheme/host combinations) is handled
    by reading all content and writing it to the target. Returns a successful \c Result<>
    on success, or an error result on failure.

    \sa copyRecursively(), renameFile()
*/
Result<> FilePath::copyFile(const FilePath &target) const
{
    if (!isSameDevice(target)) {
        // FIXME: This does not scale.
        const Result<QByteArray> contents = fileContents();
        if (!contents) {
            return ResultError(
                Tr::tr("Error while trying to copy file: %1").arg(contents.error()));
        }

        const QFile::Permissions perms = permissions();
        const Result<qint64> copyResult = target.writeFileContents(*contents);

        if (!copyResult)
            return ResultError(Tr::tr("Could not copy file: %1").arg(copyResult.error()));

        if (!target.setPermissions(perms)) {
            target.removeFile();
            return ResultError(
                Tr::tr("Could not set permissions on \"%1\"").arg(target.toUrlishString()));
        }

        return ResultOk;
    }

    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->copyFile(*this, target);
}

/*!
    Creates a symbolic link \a symLink pointing to this file path.

    \note On Windows, this function will not work unless you have admin rights
          or developer mode is enabled.
*/
Result<> FilePath::createSymLink(const FilePath &symLink) const
{
    if (!isSameDevice(symLink)) {
        return ResultError(
            Tr::tr(
                "Cannot create symbolic link to \"%1\" at \"%2\": Paths do not refer to the "
                "same device.").arg(toUserOutput(), symLink.toUserOutput()));
    }

    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return ResultError(access.error());

    return (*access)->createSymLink(*this, symLink);
}

/*!
    Moves (renames) this file to \a target.

    If \a target is on the same device, a native rename is used. Otherwise, the file is
    copied and the source is deleted. Returns a successful \c Result<> on success,
    or an error result on failure.

    \sa copyFile(), removeFile()
*/
Result<> FilePath::renameFile(const FilePath &target) const
{
    if (isSameDevice(target)) {
        Result<DeviceFileAccessPtr> access = fileAccess();
        if (!access)
            return ResultError(access.error());

        return (*access)->renameFile(*this, target);
    }

    const Result<> copyResult = copyFile(target);
    if (!copyResult)
        return copyResult;

    const Result<> removeResult = removeFile();
    if (removeResult)
        return ResultOk;

    // If we fail to remove the source file, we remove the target file to return to the
    // original state.
    Result<> rmResult = target.removeFile();
    QTC_CHECK_RESULT(rmResult);
    return ResultError(
        Tr::tr("Failed to move %1 to %2. Removing the source file failed: %3")
            .arg(toUserOutput(), target.toUserOutput(), rmResult.error()));
}

/*!
    Returns the size of the file in bytes, or 0 if the size cannot be determined.
*/
qint64 FilePath::fileSize() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<qint64> res = (*access)->fileSize(*this);
    if (!res) {
        logError("fileSize", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the name of the user owning this file, or an empty string if not available.

    \sa ownerId(), group()
*/
QString FilePath::owner() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<QString> res = (*access)->owner(*this);
    if (!res) {
        logError("owner", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the numeric user ID of the owner of this file, or 0 if not available.

    \sa owner(), groupId()
*/
uint FilePath::ownerId() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<uint> res = (*access)->ownerId(*this);
    if (!res) {
        logError("ownerId", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the name of the group owning this file, or an empty string if not available.

    \sa groupId(), owner()
*/
QString FilePath::group() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<QString> res = (*access)->group(*this);
    if (!res) {
        logError("group", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the numeric group ID of the group owning this file, or 0 if not available.

    \sa group(), ownerId()
*/
uint FilePath::groupId() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<uint> res = (*access)->groupId(*this);
    if (!res) {
        logError("groupId", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns the number of bytes available on the file system containing this path,
    or 0 if the information cannot be determined.
*/
qint64 FilePath::bytesAvailable() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return {};

    const Result<qint64> res = (*access)->bytesAvailable(*this);
    if (!res) {
        logError("bytesAvailable", res.error());
        return {};
    }
    return *res;
}

/*!
    Returns \c true if this file or directory is newer than \a timeStamp.

    For a directory, the check recurses into all contained files and returns \c true if any
    of them is newer than \a timeStamp.
*/
bool FilePath::isNewerThan(const QDateTime &timeStamp) const
{
    if (!exists() || lastModified() > timeStamp)
        return true;
    if (isDir()) {
        const FilePaths dirContents = dirEntries(
            DirFilterFlag::Files | DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
        for (const FilePath &entry : dirContents) {
            if (entry.isNewerThan(timeStamp))
                return true;
        }
    }
    return false;
}

/*!
    \brief Returns the separator of path components for this path.

    Returns the path separator of the path.
*/
QChar FilePath::pathComponentSeparator() const
{
    return osType() == OsTypeWindows ? u'\\' : u'/';
}

/*!
    Returns the PATH list separator for the OS of this path: ';' on Windows, ':' elsewhere.
*/
QChar FilePath::pathListSeparator() const
{
    return osType() == OsTypeWindows ? u';' : u':';
}

/*!
    Returns the text encoding used by processes on the device for standard output.
*/
TextEncoding FilePath::processStdOutEncoding() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return TextEncoding::Utf8; // Good default nowadays.

    return (*access)->processStdOutEncoding(*this);
}

/*!
    Returns the text encoding used by processes on the device for standard error.
*/
TextEncoding FilePath::processStdErrEncoding() const
{
    Result<DeviceFileAccessPtr> access = fileAccess();
    if (!access)
        return TextEncoding::Utf8; // Good default nowadays.

    return (*access)->processStdErrEncoding(*this);
}

/*!
    \brief Recursively resolves symlinks if this is a symlink.

    To resolve symlinks anywhere in the path, see canonicalPath.
    Unlike QFileInfo::canonicalFilePath(), this function will still return the expected deepest
    target file even if the symlink is dangling.

    \note Maximum recursion depth == 16.

    Returns the symlink target file path.
*/
FilePath FilePath::resolveSymlinks() const
{
    FilePath current = *this;
    int links = 16;
    while (links--) {
        const QList<QStringView> components = current.pathComponents();
        FilePath pathToTest;
        bool resolved = false;
        for (const QStringView &component : components) {
            if (pathToTest.isEmpty())
                pathToTest = current.withNewPath(component.toString());
            else
                pathToTest = pathToTest / component.toString();
            if (!resolved) {
                const FilePath target = pathToTest.symLinkTarget();
                if (!target.isEmpty()) {
                    resolved = true;
                    pathToTest = target;
                }
            }
        }
        if (!resolved)
            return current;
        current = pathToTest;
    }
    return current;
}

/*!
    Recursively resolves possibly present symlinks in this file name.

    On Windows, also resolves SUBST and re-mounted NTFS drives.
    Unlike QFileInfo::canonicalFilePath(), this function will not return an empty
    string if path doesn't exist.

    Returns the canonical path.
*/
FilePath FilePath::canonicalPath() const
{
    if (!isLocal()) {
        // FIXME: Not a full solution, but it stays on the right device.
        return *this;
    }

#ifdef Q_OS_WIN
    const HANDLE fileHandle = CreateFile(
                toUserOutput().toStdWString().c_str(),
                FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS,
                nullptr);
    if (fileHandle != INVALID_HANDLE_VALUE) {
        const auto initialBufLen = MAX_PATH + 10;
        std::unique_ptr<TCHAR[]> normalizedPath(new TCHAR[initialBufLen]);
        auto length = GetFinalPathNameByHandleW(
                    fileHandle,
                    normalizedPath.get(),
                    initialBufLen,
                    FILE_NAME_NORMALIZED);
        if (length > initialBufLen) {
            normalizedPath.reset(new TCHAR[length]);
            length = GetFinalPathNameByHandleW(
                fileHandle,
                normalizedPath.get(),
                length,
                FILE_NAME_NORMALIZED);
        }
        CloseHandle(fileHandle);
        if (length > 0)
            return fromUserInput(QString::fromStdWString(std::wstring(normalizedPath.get(), length)));
    }
#endif

    const QString result = toFileInfo().canonicalFilePath();
    if (!result.isEmpty())
        return fromString(result);

    return *this;
}

/*!
    Returns this path with \a str appended as a path component, equivalent to pathAppended().

    \sa pathAppended()
*/
FilePath FilePath::operator/(const QString &str) const
{
    return pathAppended(str);
}

/*!
    Appends \a str as a path component to this path in-place and returns a reference to this.

    \sa pathAppended(), operator/()
*/
FilePath &FilePath::operator/=(const QString &str)
{
    *this = pathAppended(str);
    return *this;
}

/*!
    Resets this FilePath to an empty state, clearing scheme, host, and path.
*/
void FilePath::clear()
{
    *this = {};
}

/*!
    Returns \c true if the path part is empty. The scheme and host are not considered.
*/
bool FilePath::isEmpty() const
{
    return m_pathLen == 0;
}

/*!
    Returns the path with native separators, with the home directory abbreviated to '~' on Unix.

    Equivalent to \c toUserOutput(), but replaces the home directory prefix with '~' on Unix.
*/
QString FilePath::shortNativePath() const
{
    if (HostOsInfo::isAnyUnixHost()) {
        const FilePath home = FileUtils::homePath();
        if (isChildOf(home)) {
            return QLatin1Char('~') + QDir::separator()
                + QDir::toNativeSeparators(relativeChildPath(home).toUrlishString());
        }
    }
    return toUserOutput();
}

/*!
    \brief Checks whether the path is relative.

    Returns true if the path starts neither with a slash, nor with a letter
    and a colon, nor with a colon and a slash.

    \note This is independent of the platform on which \QC currently runs,
    so this does not necessarily match the platform's definition of
    a relative path. Use with care, and try to avoid.

    \sa isAbsolutePath()
*/
bool FilePath::isRelativePath() const
{
    return !isAbsolutePath();
}

/*!
    \brief Checks whether the path is absolute.

    Returns true if the path starts with a slash, or with a letter and a colon,
    or with a colon and a slash.

    \note This is independent of the platform on which \QC currently runs,
    so this does not necessarily match the platform's definition of
    an absolute path. Use with care, and try to avoid.

    \sa isRelativePath()
*/
bool FilePath::isAbsolutePath() const
{
    return isAbsolutePathHelper(pathView());
}

/*!
    \brief Appends the \a tail to this, if the tail is a relative path.

    Returns the tail if the tail is absolute, otherwise this + tail.
*/
FilePath FilePath::resolvePath(const FilePath &tail) const
{
    if (tail.isEmpty())
        return cleanPath();
    if (tail.isRelativePath())
        return pathAppended(tail.path()).cleanPath();
    return tail;
}

/*!
    Appends \a tail to this if \a tail is a relative path, or replaces only the path part
    with \a tail if it is absolute (preserving this path's scheme and host).
*/
FilePath FilePath::resolvePath(const QString &tail) const
{
    if (tail.isEmpty())
        return *this;
    const FilePath clean = FilePath::fromUserInput(tail);
    if (clean.isAbsolutePath())
        return withNewPath(clean.path());
    return pathAppended(clean.path()).cleanPath();
}

/*!
    Returns a FilePath that represents the same file accessible from the local file system,
    or an error result if no such mapping is available.

    For local paths, returns \c *this. For remote paths, the device hook is consulted.
*/
Result<FilePath> FilePath::localSource() const
{
    if (isLocal())
        return *this;

    QTC_ASSERT(deviceFileHooks().localSource,
               return ResultError(Tr::tr("No \"localSource\" device hook set.")));
    return deviceFileHooks().localSource(*this);
}

/*!
    \brief Cleans path part similar to \c QDir::cleanPath().

    \list
    \li directory separators normalized (that is, platform-native
     separators converted to "/") and redundant ones removed, and "."s and ".."s
      resolved (as far as possible).
    \li Symbolic links are kept. This function does not return the
      canonical path, but rather the simplest version of the input.
      For example, "./local" becomes "local", "local/../bin" becomes
      "bin" and "/local/usr/../bin" becomes "/local/bin".
    \endlist
*/
FilePath FilePath::cleanPath() const
{
    return withNewPath(doCleanPath(path()));
}

/*!
    Returns the path with the user's home directory prefix replaced by '~' on Unix,
    equivalent to calling \c toUrlishString() after cleaning.

    On Windows or for remote paths, the \c toUrlishString() result is returned unchanged.
*/
QString FilePath::withTildeHomePath() const
{
    if (osType() == OsTypeWindows)
        return toUrlishString();

    if (!isLocal())
        return toUrlishString();

    static const QString homePath = QDir::homePath();

    QString outPath = cleanPath().absoluteFilePath().path();
    if (outPath.startsWith(homePath))
       return '~' + outPath.mid(homePath.size());

    return toUrlishString();
}

/*!
    Returns the longest common path prefix shared by all paths in this list.

    Returns an empty FilePath if the list is empty or if the paths have different
    scheme or host parts.
*/
FilePath FilePaths::commonPath() const
{
    if (isEmpty())
        return {};

    if (count() == 1)
        return constFirst();

    const FilePath &first = constFirst();
    const FilePaths others = mid(1);
    FilePath result;

    // Common scheme
    const QStringView commonScheme = first.scheme();
    auto sameScheme = [&commonScheme] (const FilePath &fp) {
        return commonScheme == fp.scheme();
    };
    if (!allOf(others, sameScheme))
        return result;
    result.setParts(commonScheme, {}, {});

    // Common host
    const QStringView commonHost = first.host();
    auto sameHost = [&commonHost] (const FilePath &fp) {
        return commonHost == fp.host();
    };
    if (!allOf(others, sameHost))
        return result;
    result.setParts(commonScheme, commonHost, {});

    // Common path
    QString commonPath;
    auto sameBasePath = [&commonPath] (const FilePath &fp) {
        return QString(fp.path() + '/').startsWith(commonPath);
    };
    const QStringList pathSegments = first.path().split('/');
    for (const QString &segment : pathSegments) {
        commonPath += segment + '/';
        if (!allOf(others, sameBasePath))
            return result;
        result.setParts(commonScheme, commonHost, commonPath.chopped(1));
    }

    return result;
}

/*!
    Returns the paths in this list, with each entry removed that refers to the
    same executable as an earlier one.

    A \c /bin symbolically linked to \c /usr/bin, the usual layout in a
    container, otherwise yields every tool in a search path twice.

    \sa FilePath::isSameExecutable()
*/
FilePaths FilePaths::uniqueExecutables() const
{
    FilePaths result;
    for (const FilePath &candidate : *this) {
        const bool known = anyOf(result, [&candidate](const FilePath &other) {
            return other.isSameExecutable(candidate);
        });
        if (!known)
            result.append(candidate);
    }
    return result;
}

/*!
    Sorts the paths in-place using the default less-than comparison.
*/
void FilePaths::sort()
{
    std::sort(begin(), end(), std::less<FilePath>());
}

void FilePaths::mapToDevice(const FilePath &deviceRoot)
{
    for (FilePath &dir : *this)
        dir = deviceRoot.withNewMappedPath(dir);
}

void FilePaths::setSchemeAndHost(const QStringView scheme, const QStringView host)
{
    for (FilePath &fp : *this)
        fp.setParts(scheme, host, fp.path());
}

void FilePaths::setSchemeAndHost(const FilePath &deviceRoot)
{
    setSchemeAndHost(deviceRoot.scheme(), deviceRoot.host());
}

std::vector<Utils::Result<std::unique_ptr<FilePathWatcher>>> FilePaths::watch() const
{
    return FilePath::watch(*this);
}

QTextStream &operator<<(QTextStream &s, const FilePath &fn)
{
    return s << fn.toUrlishString();
}

// FileFilter
FileFilter::FileFilter(const QStringList &nameFilters,
                       DirFilterFlags fileFilters,
                       DirIteratorFlags flags)
    : nameFilters(nameFilters),
      fileFilters(fileFilters),
      iteratorFlags(flags)
{
    QTC_CHECK(this->fileFilters != DirFilterFlag{});
}

QStringList FileFilter::asFindArguments(const QString &path) const
{
    QStringList arguments;

    const QDir::Filters filters = toQDir(fileFilters);
    const QDirIterator::IteratorFlags qIterFlags = toQDirIterator(iteratorFlags);

    if (qIterFlags.testFlag(QDirIterator::FollowSymlinks))
        arguments << "-L";
    else
        arguments << "-H";

    arguments << path;

    if (!qIterFlags.testFlag(QDirIterator::Subdirectories))
        arguments.append({"-maxdepth", "1"});

    QStringList filterOptions;

    if (!(filters & QDir::Hidden))
        filterOptions << "!" << "-name" << ".*";

    QStringList filterFilesAndDirs;
    if (filters.testFlag(QDir::Dirs))
        filterFilesAndDirs << "-type" << "d";
    if (filters.testFlag(QDir::Files)) {
        if (!filterFilesAndDirs.isEmpty())
            filterFilesAndDirs << "-o";
        filterFilesAndDirs << "-type" << "f";
    }

    if (!filters.testFlag(QDir::NoSymLinks)) {
        if (!filterFilesAndDirs.isEmpty())
            filterFilesAndDirs << "-o";
        filterFilesAndDirs << "-type" << "l";
    }

    if (!filterFilesAndDirs.isEmpty())
        filterOptions << "(" << filterFilesAndDirs << ")";

    QStringList accessOptions;
    if (filters & QDir::Readable)
        accessOptions << "-readable";
    if (filters & QDir::Writable) {
        if (!accessOptions.isEmpty())
            accessOptions << "-o";
        accessOptions << "-writable";
    }
    if (filters & QDir::Executable) {
        if (!accessOptions.isEmpty())
            accessOptions << "-o";
        accessOptions << "-executable";
    }

    if (!accessOptions.isEmpty())
        filterOptions << "(" << accessOptions << ")";

    QTC_CHECK(filters ^ QDir::AllDirs);
    QTC_CHECK(filters ^ QDir::Drives);
    QTC_CHECK(filters ^ QDir::NoDot);
    QTC_CHECK(filters ^ QDir::NoDotDot);
    QTC_CHECK(filters ^ QDir::System);

    const QString nameOption = (filters & QDir::CaseSensitive) ? QString{"-name"}
                                                               : QString{"-iname"};
    if (!nameFilters.isEmpty()) {
        bool isFirst = true;
        filterOptions << "(";
        for (const QString &current : nameFilters) {
            if (!isFirst)
                filterOptions << "-o";
            filterOptions << nameOption << current;
            isFirst = false;
        }
        filterOptions << ")";
    }
    arguments << filterOptions;
    return arguments;
}

/*
    This is an optimized version of:

    if (a == b)
        return 1;
    else if (a.compare(b, Qt::CaseInsensitive) == 0)
        return -1;
    else
        return 0;
*/
static int preCompareStrings(const QStringView &a, const QStringView &b)
{
    const qsizetype len = a.size();
    if (len != b.size())
        return 0;

    if (len == 0)
        return 1;

    const QChar *aData = a.constData();
    const QChar *bData = b.constData();

    const qsizetype byteLen = len * sizeof(char16_t);

    // Single memcmp — libc SIMD handles the common "identical" case fastest
    if (std::memcmp(aData, bData, byteLen) == 0)
        return 1;

    // Find first differing char16_t
    const uint64_t *aw = reinterpret_cast<const uint64_t *>(aData);
    const uint64_t *bw = reinterpret_cast<const uint64_t *>(bData);
    const qsizetype wordLen = byteLen / sizeof(uint64_t);
    qsizetype wi = 0;
    while (wi < wordLen && aw[wi] == bw[wi])
        ++wi;

    const qsizetype firstDiffIndex = (wi * sizeof(uint64_t)) / sizeof(char16_t);

    // Inline ASCII case-insensitive comparison for the differing tail as well as the
    // unchecked parts if the length is not divisible by sizeof(uint64_t)
    QStringView remainingA(aData + firstDiffIndex, len - firstDiffIndex);
    QStringView remainingB(bData + firstDiffIndex, len - firstDiffIndex);

    for (; !remainingA.isEmpty(); remainingA = remainingA.mid(1), remainingB = remainingB.mid(1)) {
        char16_t ca = remainingA.first().unicode();
        char16_t cb = remainingB.first().unicode();
        if (ca == cb)
            continue;
        // lower case characters between 'A' and 'Z'
        if (ca >= u'A' && ca <= u'Z')
            ca += 32;
        if (cb >= u'A' && cb <= u'Z')
            cb += 32;
        if (ca != cb) {
            return remainingA.compare(remainingB, Qt::CaseInsensitive) == 0 ? -1 : 0;
        }
    }
    return -1;
}

QTCREATOR_UTILS_EXPORT bool operator==(const FilePath &first, const FilePath &second)
{
    if (!first.isSameDevice(second))
        return false;

    const int equal = preCompareStrings(first.pathView(), second.pathView());

    if (equal >= 0)
        return equal;

    return first.isSameFile(second);
}

QTCREATOR_UTILS_EXPORT bool operator<(const FilePath &first, const FilePath &second)
{
    const bool firstNeedsDevice = !first.isLocal();
    const bool secondNeedsDevice = !second.isLocal();

    // If either needs a device, we have to compare host and scheme first.
    if (firstNeedsDevice || secondNeedsDevice) {
        // Paths needing a device are "larger" than those not needing one.
        if (firstNeedsDevice < secondNeedsDevice)
            return true;
        else if (firstNeedsDevice > secondNeedsDevice)
            return false;

        // First we sort by scheme ...
        const int s = first.scheme().compare(second.scheme());
        if (s != 0)
            return s < 0;

        // than by host ...
        const int h = first.host().compare(second.host());
        if (h != 0)
            return h < 0;
    }

    const int p = first.pathView().compare(second.pathView(), Qt::CaseSensitive);
    return p < 0;
}

QTCREATOR_UTILS_EXPORT bool operator<=(const FilePath &first, const FilePath &second)
{
    return !(second < first);
}

QTCREATOR_UTILS_EXPORT bool operator>(const FilePath &first, const FilePath &second)
{
    return second < first;
}

QTCREATOR_UTILS_EXPORT bool operator>=(const FilePath &first, const FilePath &second)
{
    return !(first < second);
}

QTCREATOR_UTILS_EXPORT size_t qHash(const FilePath &filePath, size_t seed)
{
    Q_UNUSED(seed)

    if (filePath.m_hash == 0)
        filePath.m_hash = qHash(filePath.m_data.toCaseFolded(), 0);

    return filePath.m_hash;
}

QTCREATOR_UTILS_EXPORT size_t qHash(const FilePath &filePath)
{
    return qHash(filePath, 0);
}

QTCREATOR_UTILS_EXPORT QDebug operator<<(QDebug dbg, const FilePath &c)
{
    return dbg << c.toUrlishString();
}

// Explicit rather than implicit, for an exported polymorphic class. Not to move
// the vtable: Q_OBJECT declares metaObject() above, so that stays the key
// function and the vtable stays wherever moc's output for filepath.h is.
FilePathWatcher::~FilePathWatcher() = default;

FilePaths firstPaths(const FilePairs &pairs)
{
    return transform(pairs, &FilePair::first);
}

FilePaths secondPaths(const FilePairs &pairs)
{
    return transform(pairs, &FilePair::second);
}

PathAndParents::PathAndParents(const FilePath &p)
    : m_path(p)
{}

PathAndParents::PathAndParents(const FilePath &p, const FilePath &last)
    : m_path(p)
    , m_lastPath(last)
{
    QTC_CHECK(last.isEmpty() || p == last || p.isChildOf(last));
}

PathAndParents::iterator PathAndParents::begin() const
{
    return iterator(m_path);
}

PathAndParents::iterator PathAndParents::end() const
{
    if (m_lastPath.isEmpty())
        return iterator(FilePath());

    const FilePath &endPath = m_lastPath.parentDir();
    if (endPath == m_lastPath) // Did the user specify "root" as the last path?
        return iterator(FilePath());
    QTC_ASSERT(m_path == m_lastPath || m_path.isChildOf(m_lastPath), return iterator(FilePath()));
    return iterator(endPath);
}

PathAndParents::iterator::iterator(const FilePath &p)
    : current(p)
{}

PathAndParents::iterator &PathAndParents::iterator::operator++()
{
    const FilePath newParent = current.parentDir();
    if (newParent == current)
        current = FilePath(); // Reached the root, stop iterating.
    else if (newParent.endsWith("/.."))
        current = FilePath(); // resolving the parentDir failed, stop iterating.
    else
        current = newParent;
    return *this;
}

PathAndParents::iterator PathAndParents::iterator::operator++(int)
{
    iterator temp = *this;
    ++*this;
    return temp;
}


bool PathAndParents::iterator::operator==(const iterator &other) const
{
    return current == other.current;
}

const FilePath &PathAndParents::iterator::operator*() const
{
    return current;
}

} // namespace Utils
