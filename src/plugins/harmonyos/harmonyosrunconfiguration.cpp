// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyosrunconfiguration.h"

#include "harmonyosconstants.h"
#include "harmonyosdeploystep.h"
#include "harmonyosdevice.h"
#include "harmonyossdk.h"
#include "harmonyossettings.h"
#include "harmonyostr.h"

#include <projectexplorer/buildconfiguration.h>
#include <projectexplorer/buildsystem.h>
#include <projectexplorer/deployconfiguration.h>
#include <projectexplorer/runconfigurationaspects.h>
#include <projectexplorer/projectexplorerconstants.h>
#include <projectexplorer/runconfiguration.h>
#include <projectexplorer/runcontrol.h>

#include <utils/algorithm.h>
#include <utils/elfreader.h>
#include <utils/hostosinfo.h>
#include <utils/qtcassert.h>
#include <utils/qtcprocess.h>
#include <utils/stringutils.h>
#include <utils/temporarydirectory.h>

#include <QtTaskTree/QBarrier>
#include <QtTaskTree/qbarriertask.h>
#include <QtTaskTree/qtasktree.h>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QPointer>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#ifdef WITH_TESTS
#include <QSignalSpy>
#include <QTest>
#endif

#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace ProjectExplorer;
using namespace QtTaskTree;
using namespace Utils;
using namespace std::chrono_literals;

namespace HarmonyOs::Internal {

FilePath deploymentSettings(const FilePath &buildDir, const QString &buildKey);
FilePath generatedProjectDir(const FilePath &buildDir, const QString &buildKey);

QString bundleName(const FilePath &buildDir, const QString &buildKey)
{
    const FilePath appJson = generatedProjectDir(buildDir, buildKey)
                                 .pathAppended("AppScope/app.json5");
    const Result<QByteArray> contents = appJson.fileContents();
    if (!contents)
        return {};
    // The file is JSON5, so drop the comments to not pick up a commented-out entry.
    static const QRegularExpression re("\"bundleName\"\\s*:\\s*\"([^\"]+)\"");
    const QString text = QString::fromUtf8(Utils::removeCommentsFromJson(*contents));
    const QRegularExpressionMatch match = re.match(text);
    return match.hasMatch() ? match.captured(1) : QString();
}

const char deploymentSettingsSuffix[] = "-harmony-deployment-settings.json";

static bool isFetchContentSource(const FilePath &directory)
{
    return directory.fileName().endsWith("-src") && directory.parentDir().fileName() == "_deps";
}

// What harmonydeployqt was told, which is also where it puts what it generates. The file
// sits beside the application target, which is only the top of the build directory when
// the application is the whole project.
FilePath deploymentSettings(const FilePath &buildDir, const QString &buildKey)
{
    const QString name = buildKey + deploymentSettingsSuffix;
    const FilePath top = buildDir.pathAppended(name);
    if (top.exists())
        return top;
    const FilePaths found = buildDir.dirEntries(
        FileFilter({name}, DirFilterFlag::Files, DirIteratorFlag::Subdirectories));
    return Utils::findOrDefault(found, [&buildDir](const FilePath &file) {
        for (FilePath dir = file.parentDir(); dir.isChildOf(buildDir); dir = dir.parentDir()) {
            if (isFetchContentSource(dir))
                return false;
        }
        return true;
    });
}

// Where harmonydeployqt generates the HAP project: beside the application target, which is
// the top of the build directory only when the application is the whole project. Qt
// Creator's own application lives in src/app. Newer Qt versions name the directory in the
// deployment settings; older ones always use harmonyos-build.
static FilePath settingsProjectDir(const FilePath &deploymentSettings)
{
    if (const Result<QByteArray> contents = deploymentSettings.fileContents()) {
        const QString dir = QJsonDocument::fromJson(*contents)
                                .object().value("harmonyos-build-directory").toString();
        if (!dir.isEmpty())
            return FilePath::fromUserInput(dir);
    }
    return deploymentSettings.parentDir().pathAppended("harmonyos-build");
}

FilePath generatedProjectDir(const FilePath &buildDir, const QString &buildKey)
{
    const FilePath settings = deploymentSettings(buildDir, buildKey);
    if (settings.isEmpty())
        return buildDir.pathAppended("harmonyos-build");
    return settingsProjectDir(settings);
}

static FilePaths libraryDirectories(const FilePath &deploymentSettings,
                                    bool withProjectLibraries)
{
    const Result<QByteArray> contents = deploymentSettings.fileContents();
    if (!contents)
        return {};
    const QJsonObject object = QJsonDocument::fromJson(*contents).object();

    FilePaths directories;
    const QString qtLibs = object.value("qtLibsDirectory").toString();
    if (!qtLibs.isEmpty())
        directories.append(FilePath::fromUserInput(qtLibs));
    if (withProjectLibraries) {
        for (const QJsonValue &value : object.value("project-libraries").toArray()) {
            const FilePath library = FilePath::fromUserInput(value.toString());
            if (library.isAbsolutePath())
                directories.append(library.parentDir());
        }
    }
    for (const QJsonValue &value : object.value("extra-libs-dirs").toArray())
        directories.append(FilePath::fromUserInput(value.toString()));
    return Utils::filteredUnique(directories);
}

FilePaths libraryDirectories(const FilePath &deploymentSettings)
{
    return libraryDirectories(deploymentSettings, false);
}

FilePaths packagedLibraryDirectories(const FilePath &deploymentSettings)
{
    return libraryDirectories(deploymentSettings, true);
}

// The library the build produced, which is what a run hands to the runner.
FilePath applicationLibrary(const FilePath &buildDir, const QString &buildKey)
{
    const FilePath settings = deploymentSettings(buildDir, buildKey);
    if (settings.isEmpty())
        return {};
    const Result<QByteArray> contents = settings.fileContents();
    if (!contents)
        return {};
    const QString path = QJsonDocument::fromJson(*contents)
                             .object().value("application-binary").toString();
    return path.isEmpty() ? FilePath() : FilePath::fromUserInput(path);
}

// What the project says its package needs beyond what harmonydeployqt knows about: the
// directories whose contents belong in the package as resource files, and the arguments the
// application has to be started with to find them. Qt Creator itself needs both - see
// src/app/CMakeLists.txt - and nothing else in a HAP can supply them.
HarmonyOsExtras harmonyOsExtras(const FilePath &buildDir, const QString &buildKey)
{
    HarmonyOsExtras extras;
    const FilePath settings = deploymentSettings(buildDir, buildKey);
    if (settings.isEmpty())
        return extras;
    const FilePath file = settings.parentDir().pathAppended(buildKey + "-harmonyos-extras.json");
    const Result<QByteArray> contents = file.fileContents();
    if (!contents)
        return extras;

    const QJsonObject object = QJsonDocument::fromJson(*contents).object();
    for (const QJsonValue &value : object.value("resource-directories").toArray())
        extras.resourceDirectories.append(FilePath::fromUserInput(value.toString()));
    for (const QJsonValue &value : object.value("native-package-files").toArray())
        extras.nativePackageFiles.append(FilePath::fromUserInput(value.toString()));
    for (const QJsonValue &value : object.value("launch-arguments").toArray())
        extras.launchArguments.append(value.toString());
    for (const QJsonValue &value : object.value("launch-schemes").toArray())
        extras.launchSchemes.append(value.toString());
    extras.deviceToolchain = object.value("device-toolchain").toBool();
    return extras;
}

// Lengths no application can have, so what follows one of them is not one.
constexpr quint32 qtAnnouncement = 0xfffffffe;
constexpr quint32 debugAnnouncement = 0xfffffffd;

static void announce(QTcpSocket *socket, quint32 size)
{
    const char header[4] = {char((size >> 24) & 0xff), char((size >> 16) & 0xff),
                            char((size >> 8) & 0xff), char(size & 0xff)};
    socket->write(header, sizeof(header));
}

static void announceText(QTcpSocket *socket, const QByteArray &text)
{
    announce(socket, quint32(text.size()));
    socket->write(text);
}

static bool isFileName(const QString &name)
{
    return !name.contains('/') && !name.contains('\\') && name != "." && name != "..";
}

FilePath findLibrary(const QString &name, const FilePaths &directories)
{
    if (!isFileName(name))
        return {};
    const qsizetype versioned = name.indexOf(".so.");
    for (const FilePath &directory : directories) {
        const FilePath exact = directory.pathAppended(name);
        if (exact.isFile())
            return exact;
        if (versioned < 0)
            continue;
        // The file behind the name, for where the link to it cannot be read, as on the
        // device's shared storage.
        const FilePaths full
            = directory.dirEntries(FileFilter({name + ".*"}, DirFilterFlag::Files));
        if (!full.isEmpty())
            return full.first();
        const FilePath unversioned = directory.pathAppended(name.left(versioned + 3));
        if (unversioned.isFile())
            return unversioned;
    }
    return {};
}

// The QML modules the application imports, as qmlimportscanner listed them when the
// project was configured. Each entry is a list of keys and values.
static QList<QHash<QString, QString>> qmlImportEntries(const FilePath &deploymentSettings)
{
    static const QString suffix = deploymentSettingsSuffix;
    const QString name = deploymentSettings.fileName();
    if (!name.endsWith(suffix))
        return {};
    const FilePath imports = deploymentSettings.parentDir().pathAppended(
        ".qt/qml_imports/" + name.chopped(suffix.size()) + "_conf.cmake");
    const Result<QByteArray> contents = imports.fileContents();
    if (!contents)
        return {};
    static const QRegularExpression entry(
        "set\\(qml_import_scanner_import_\\d+ \"([^\"]*)\"\\)");
    static const QStringList keywords{"CLASSNAME", "COMPONENTS", "LINKTARGET", "NAME", "PATH",
                                      "PLUGIN", "PLUGINISOPTIONAL", "PREFER", "RELATIVEPATH",
                                      "SCRIPTS", "TYPE", "VERSION"};
    QList<QHash<QString, QString>> entries;
    for (const QRegularExpressionMatch &match : entry.globalMatch(QString::fromUtf8(*contents))) {
        QHash<QString, QString> values;
        QString keyword;
        for (const QString &field : match.captured(1).split(';')) {
            if (keywords.contains(field))
                keyword = field;
            else if (!keyword.isEmpty() && !values.contains(keyword))
                values.insert(keyword, field);
        }
        entries.append(values);
    }
    return entries;
}

class Qmldir
{
public:
    QString module;
    QString plugin;
    bool isPluginOptional = false;
};

static Qmldir readQmldir(const FilePath &directory)
{
    const Result<QByteArray> contents = directory.pathAppended("qmldir").fileContents();
    if (!contents)
        return {};
    static const QRegularExpression module("^\\s*module\\s+(\\S+)",
                                           QRegularExpression::MultilineOption);
    static const QRegularExpression plugin("^\\s*(optional\\s+)?plugin\\s+(\\S+)",
                                           QRegularExpression::MultilineOption);
    const QString text = QString::fromUtf8(*contents);
    const QRegularExpressionMatch pluginMatch = plugin.match(text);
    return {module.match(text).captured(1), pluginMatch.captured(2),
            pluginMatch.hasCaptured(1)};
}

static Result<FilePath> pluginFile(const FilePath &directory, const QString &pluginName,
                                   bool isOptional)
{
    if (pluginName.isEmpty())
        return FilePath();
    if (!isFileName(pluginName)) {
        return ResultError(Tr::tr("The QML module in \"%1\" names the plugin \"%2\", which is "
                                  "not a file name.")
                               .arg(directory.toUserOutput(), pluginName));
    }
    const FilePath file = directory.pathAppended("lib" + pluginName + ".so");
    if (file.isFile())
        return file;
    if (isOptional)
        return FilePath();
    return ResultError(Tr::tr("The QML module in \"%1\" needs the plugin \"%2\", which is not "
                              "there.")
                           .arg(directory.toUserOutput(), file.fileName()));
}

static Result<QList<QmlModule>> importedQmlModules(const FilePath &deploymentSettings)
{
    QList<QmlModule> modules;
    for (const QHash<QString, QString> &entry : qmlImportEntries(deploymentSettings)) {
        const QString path = entry.value("PATH");
        const QString relativePath = entry.value("RELATIVEPATH");
        if (path.isEmpty() || relativePath.isEmpty())
            continue;
        const FilePath directory = FilePath::fromUserInput(path);
        const Result<FilePath> plugin = pluginFile(directory, entry.value("PLUGIN"),
                                                   entry.contains("PLUGINISOPTIONAL"));
        if (!plugin)
            return ResultError(plugin.error());
        modules.append({directory, relativePath, *plugin});
    }
    return modules;
}

static FilePaths deploymentSettingsFiles(const FilePath &directory)
{
    return directory.dirEntries({{QString("*") + deploymentSettingsSuffix}, DirFilterFlag::Files});
}

static Result<QList<QmlModule>> directoryQmlModule(const FilePath &directory)
{
    const Qmldir qmldir = readQmldir(directory);
    if (qmldir.module.isEmpty())
        return QList<QmlModule>();
    const Result<FilePath> plugin = pluginFile(directory, qmldir.plugin, qmldir.isPluginOptional);
    if (!plugin)
        return ResultError(plugin.error());
    return QList<QmlModule>{{directory, QString(qmldir.module).replace('.', '/'), *plugin}};
}

static Result<QList<QmlModule>> applicationQmlModules(const FilePath &directory,
                                                      const FilePaths &generatedProjects)
{
    static const QStringList skipped{".qt", "CMakeFiles", ".cmake"};
    Result<QList<QmlModule>> modules = directoryQmlModule(directory);
    if (!modules)
        return modules;
    const FilePaths children
        = directory.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot);
    for (const FilePath &child : children) {
        const QString name = child.fileName();
        if (child.isSymLink() || skipped.contains(name) || name.endsWith("_autogen")
            || isFetchContentSource(child)
            || name.startsWith("harmonyos-build") || generatedProjects.contains(child)) {
            continue;
        }
        const Result<QList<QmlModule>> below = deploymentSettingsFiles(child).isEmpty()
            ? applicationQmlModules(child, generatedProjects)
            : directoryQmlModule(child);
        if (!below)
            return below;
        *modules += *below;
    }
    return modules;
}

FilePaths qmlPlugins(const FilePath &deploymentSettings)
{
    FilePaths plugins;
    for (const QHash<QString, QString> &entry : qmlImportEntries(deploymentSettings)) {
        const QString path = entry.value("PATH");
        const QString plugin = entry.value("PLUGIN");
        if (path.isEmpty() || plugin.isEmpty())
            continue;
        const FilePath file = FilePath::fromUserInput(path).pathAppended("lib" + plugin + ".so");
        if (file.isFile())
            plugins.append(file);
    }
    return plugins;
}

Result<QList<QmlModule>> qmlModules(const FilePath &deploymentSettings)
{
    const Result<QList<QmlModule>> imported = importedQmlModules(deploymentSettings);
    if (!imported)
        return imported;
    const FilePath root = deploymentSettings.parentDir();
    const FilePaths generatedProjects = Utils::transform(deploymentSettingsFiles(root),
                                                         settingsProjectDir);
    const Result<QList<QmlModule>> own = applicationQmlModules(root, generatedProjects);
    if (!own)
        return own;
    QHash<QString, FilePath> ownDirectories;
    for (const QmlModule &module : *own) {
        if (const FilePath other = ownDirectories.value(module.relativePath); !other.isEmpty()) {
            return ResultError(Tr::tr("Both \"%1\" and \"%2\" hold the QML module %3. Remove "
                                      "the one that is out of date.")
                                   .arg(other.toUserOutput(), module.directory.toUserOutput(),
                                        QString(module.relativePath).replace('/', '.')));
        }
        ownDirectories.insert(module.relativePath, module.directory);
    }
    return Utils::filtered(*imported, [&ownDirectories](const QmlModule &module) {
               return !ownDirectories.contains(module.relativePath);
           })
           + *own;
}

// The plugin the platform is asked for by name, which on this platform is the only platform
// plugin the device can use: the others in that directory are for displays it does not have.
FilePath platformPlugin(const FilePath &deploymentSettings)
{
    const Result<QByteArray> contents = deploymentSettings.fileContents();
    if (!contents)
        return {};
    const QString plugins = QJsonDocument::fromJson(*contents)
                                .object().value("qtPluginsDirectory").toString();
    if (plugins.isEmpty())
        return {};
    const FilePath platform = FilePath::fromUserInput(plugins)
                                  .pathAppended("platforms/libqohos.so");
    return platform.isFile() ? platform : FilePath();
}

// The QML plugins come along with the platform plugin. The runner registers them all as
// static plugins, which the QML engine finds by the module they provide.
FilePaths qtPlugins(const FilePath &deploymentSettings)
{
    const FilePath platform = platformPlugin(deploymentSettings);
    if (platform.isEmpty())
        return {};
    return FilePaths{platform} + qmlPlugins(deploymentSettings);
}

QtLibraries qtLibraries(const FilePath &library, const FilePaths &directories,
                        const FilePaths &plugins)
{
    if (directories.isEmpty())
        return {};
    QSet<QString> met;
    FilePaths pending{library};
    pending.append(plugins);
    QList<QtLibrary> found;
    for (const FilePath &plugin : plugins) {
        found.append({plugin.parentDir().fileName() + '/' + plugin.fileName(), plugin});
    }
    while (!pending.isEmpty()) {
        const FilePath binary = pending.takeFirst();
        for (const QString &name : ElfReader(binary).neededLibraries()) {
            if (met.contains(name))
                continue;
            met.insert(name);
            const FilePath file = findLibrary(name, directories);
            if (file.isEmpty())
                continue;
            found.append({name, file});
            pending.append(file);
        }
    }
    if (found.isEmpty())
        return {};
    Utils::sort(found, [](const QtLibrary &first, const QtLibrary &second) {
        return first.name < second.name;
    });

    QCryptographicHash hash(QCryptographicHash::Sha1);
    for (const QtLibrary &entry : found) {
        hash.addData(QString("%1 %2 %3").arg(entry.name).arg(entry.file.fileSize())
                         .arg(entry.file.lastModified().toMSecsSinceEpoch()).toUtf8());
    }
    return {QString::fromLatin1(hash.result().toHex().left(16)), found};
}

// Where the runner keeps a file, relative to the directory of its Qt. It puts plugins where
// Qt does not look for them.
static QString cachedPath(const QString &name)
{
    return name.contains('/') ? "registered/" + name : name;
}

QList<QtLibrary> missingLibraries(const QtLibraries &qt, const QString &listing)
{
    QHash<QString, qint64> present;
    for (const QString &line : listing.split('\n', Qt::SkipEmptyParts)) {
        const qsizetype space = line.indexOf(' ');
        bool ok = false;
        const qint64 size = line.left(space).toLongLong(&ok);
        if (space <= 0 || !ok)
            continue;
        QString name = line.mid(space + 1).trimmed();
        if (name.startsWith("./"))
            name = name.mid(2);
        present.insert(name, size);
    }
    return Utils::filtered(qt.files, [&present](const QtLibrary &entry) {
        return present.value(cachedPath(entry.name), -1) != entry.file.fileSize();
    });
}

// One channel, from the runner's connection to the end of the application it runs. The
// runner is read when it asks rather than when the run starts, so a rebuild between runs
// needs no new package, and it holds the channel open for as long as the application runs
// and reports over it what it did, which belongs in the application's own output.
//
// The libraries go first, because only the runner knows which of them it needs: it is
// offered the whole set by name and size and answers, one letter per library, what it can
// neither get from the platform nor find where an earlier run of the same set left it.
class Handover final : public QObject
{
public:
    Handover(QTcpSocket *socket, const FilePath &library, const QtLibraries &qt,
             RunControl *runControl, RunnerHold *hold = nullptr, QBarrier *held = nullptr)
        : QObject(socket)
        , m_socket(socket)
        , m_library(library)
        , m_qt(qt)
        , m_runControl(runControl)
        , m_hold(hold)
        , m_held(held)
    {
        connect(socket, &QTcpSocket::readyRead, this, &Handover::read);
        connect(socket, &QTcpSocket::disconnected, this, &Handover::reportEnd);
        if (m_qt.files.isEmpty())
            serveApplication();
        else
            offerLibraries();
    }

private:
    void offerLibraries()
    {
        announce(m_socket, qtAnnouncement);
        announceText(m_socket, m_qt.tag.toUtf8());
        announce(m_socket, quint32(m_qt.files.size()));
        for (const QtLibrary &entry : m_qt.files) {
            announceText(m_socket, entry.name.toUtf8());
            announce(m_socket, quint32(entry.file.fileSize()));
        }
        m_expected = m_qt.files.size();
    }

    bool serveLibraries()
    {
        qint64 sent = 0;
        int count = 0;
        for (qsizetype index = 0; index < m_qt.files.size(); ++index) {
            if (m_answer.at(index) != 'S')
                continue;
            const FilePath &file = m_qt.files.at(index).file;
            const Result<QByteArray> contents = file.fileContents();
            if (!contents) {
                m_runControl->postMessage(contents.error(), ErrorMessageFormat);
                m_socket->disconnectFromHost();
                return false;
            }
            if (contents->size() != file.fileSize()) {
                m_runControl->postMessage(
                    Tr::tr("\"%1\" changed while it was being handed over.")
                        .arg(file.toUserOutput()), ErrorMessageFormat);
                m_socket->disconnectFromHost();
                return false;
            }
            m_socket->write(*contents);
            sent += contents->size();
            ++count;
        }
        if (count == 0) {
            m_runControl->postMessage(Tr::tr("The runner has the %1 libraries it needs.")
                                          .arg(m_qt.files.size()), NormalMessageFormat);
            return true;
        }
        m_runControl->postMessage(Tr::tr("Handed %1 of %2 libraries to the runner (%3 MB). "
                                         "It keeps them for the next run.")
                                      .arg(count).arg(m_qt.files.size())
                                      .arg(sent / (1024 * 1024)), NormalMessageFormat);
        return true;
    }

    void serveApplication()
    {
        const Result<QByteArray> contents = m_library.fileContents();
        if (!contents) {
            m_runControl->postMessage(contents.error(), ErrorMessageFormat);
            m_socket->disconnectFromHost();
            return;
        }
        if (m_hold)
            announce(m_socket, debugAnnouncement);
        const quint32 size = quint32(contents->size());
        announce(m_socket, size);
        m_socket->write(*contents);
        m_runControl->postMessage(
            Tr::tr("Handed \"%1\" to the runner (%2 bytes).").arg(m_library.fileName()).arg(size),
            NormalMessageFormat);
    }

    void read()
    {
        static const QRegularExpression returned("^runner: main\\(\\) returned (-?\\d+)$");
        static const QRegularExpression crashed("^runner: crashed with (SIG[A-Z]+)$");
        if (m_expected > 0) {
            m_answer += m_socket->read(m_expected - m_answer.size());
            if (m_answer.size() < m_expected)
                return;
            m_expected = 0;
            if (!serveLibraries())
                return;
            serveApplication();
        }
        m_text += m_socket->readAll();
        const qsizetype end = m_text.lastIndexOf('\n') + 1;
        const QString text = QString::fromUtf8(m_text.left(end));
        m_text.remove(0, end);
        for (const QString &line : text.split('\n', Qt::SkipEmptyParts)) {
            if (line == "runner: staged, start again")
                m_staged = true;
            else if (line.startsWith("runner: calling main()"))
                m_called = true;
            else if (const QRegularExpressionMatch match = returned.match(line); match.hasMatch())
                m_returned = match.captured(1).toInt();
            else if (const QRegularExpressionMatch match = crashed.match(line); match.hasMatch())
                m_crash = match.captured(1);
            if (m_hold)
                readHold(line);
            m_runControl->postMessage(line, StdOutFormat);
        }
    }

    // The channel closes with the process, so one that dies before the application's
    // main() returned, a crash on the way out included, takes the exit code with it.
    void reportEnd()
    {
        read();
        if (m_hold && !m_staged)
            m_hold->ended = true;
        if (!m_text.isEmpty()) {
            m_runControl->postMessage(QString::fromUtf8(m_text), StdOutFormat);
            m_text.clear();
        }
        if (m_returned) {
            m_runControl->setLastExitCode(*m_returned);
            m_runControl->postMessage(Tr::tr("The application \"%1\" exited with code %2.")
                                          .arg(m_library.fileName())
                                          .arg(*m_returned),
                                      NormalMessageFormat);
        } else if (!m_crash.isEmpty()) {
            m_runControl->postMessage(Tr::tr("The application \"%1\" crashed with %2.")
                                          .arg(m_library.fileName(), m_crash),
                                      ErrorMessageFormat);
        } else if (m_called) {
            m_runControl->postMessage(Tr::tr("The application ended before its main() "
                                             "returned. Its exit code is not known."),
                                      NormalMessageFormat);
        }
    }

    void readHold(const QString &line)
    {
        static const QRegularExpression mapped("^runner: mapped (\\S+) slide (0x[0-9a-f]+)$");
        static const QRegularExpression holding("^runner: holding pid (\\d+) slide (0x[0-9a-f]+)$");
        if (const QRegularExpressionMatch match = mapped.match(line); match.hasMatch()) {
            const QString name = match.captured(1);
            const auto entry = std::find_if(m_qt.files.begin(), m_qt.files.end(),
                                            [&name](const QtLibrary &entry) {
                return entry.file.fileName() == name;
            });
            if (entry != m_qt.files.end())
                m_hold->slides.append({entry->file, match.captured(2)});
        } else if (const QRegularExpressionMatch match = holding.match(line); match.hasMatch()) {
            m_hold->pid = match.captured(1).toLongLong();
            m_hold->slides.append({m_library, match.captured(2)});
            m_held->advance();
        } else if (line == "runner: released by the debugger") {
            m_hold->released = true;
        } else if (line.startsWith("runner: the debug server did not start listening")) {
            // The runner goes on without the debugger, which would only wait for it.
            m_runControl->postMessage(Tr::tr("The runner cannot start the debug server."),
                                      ErrorMessageFormat);
            m_runControl->initiateStop();
        }
    }

private:
    QTcpSocket * const m_socket;
    const FilePath m_library;
    const QtLibraries m_qt;
    RunControl * const m_runControl;
    RunnerHold * const m_hold;
    QBarrier * const m_held;
    qsizetype m_expected = 0;
    QByteArray m_answer;
    QByteArray m_text;
    // Whether the runner took the Qt and ended the start it took it in, which is what a
    // runner without a Qt of its own does: the platform does not wait for the time a Qt
    // takes to arrive.
    bool m_staged = false;
    bool m_called = false;
    std::optional<int> m_returned;
    QString m_crash;
};

class HarmonyOsRunConfiguration final : public RunConfiguration
{
public:
    HarmonyOsRunConfiguration(BuildConfiguration *bc, Id id)
        : RunConfiguration(bc, id)
    {}
};

class HarmonyOsBuildDeviceRunConfiguration final : public RunConfiguration
{
public:
    HarmonyOsBuildDeviceRunConfiguration(BuildConfiguration *bc, Id id)
        : RunConfiguration(bc, id)
    {
        executable.setDeviceSelector(kit(), ExecutableAspect::RunDevice);
        executable.setLabelText(Tr::tr("Executable on device:"));
        executable.setPlaceHolderText(Tr::tr("Path on the device not set"));

        setUpdater([this] {
            const BuildTargetInfo bti = buildTargetInfo();
            executable.setExecutable(bti.targetFilePath);
            workingDir.setDefaultWorkingDirectory(bti.targetFilePath.parentDir());
        });
    }

    ExecutableAspect executable{this};
    ArgumentsAspect arguments{this};
    WorkingDirectoryAspect workingDir{this};
};

class HarmonyOsBuildDeviceRunConfigurationFactory final : public RunConfigurationFactory
{
public:
    HarmonyOsBuildDeviceRunConfigurationFactory()
    {
        registerRunConfiguration<HarmonyOsBuildDeviceRunConfiguration>(
            Constants::HARMONYOS_BUILD_RUNCONFIG_ID);
        addSupportedTargetDeviceType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
        setDecorateDisplayNames(true);
    }
};

// An installed application is a single instance, so a run that holds it has to end before
// the next one can start.
static QPointer<RunControl> &channelHolder()
{
    static QPointer<RunControl> holder;
    return holder;
}

static auto stopEarlierRun(RunControl *runControl)
{
    return [runControl](QBarrier &barrier) {
        RunControl * const earlier = std::exchange(channelHolder(), runControl);
        if (!earlier || earlier == runControl || earlier->isStopped())
            return SetupResult::StopWithSuccess;
        runControl->postMessage(Tr::tr("Stopping \"%1\" before starting this run.")
                                    .arg(earlier->displayName()), NormalMessageFormat);
        QObject::connect(earlier, &RunControl::stopped, &barrier, &QBarrier::advance);
        QObject::connect(earlier, &QObject::destroyed, &barrier, &QBarrier::advance);
        // After the barrier has started, which a stop that ends at once would precede.
        QMetaObject::invokeMethod(earlier, &RunControl::initiateStop, Qt::QueuedConnection);
        return SetupResult::Continue;
    };
}

/*!
    \internal
    The end of the connection with an installed application that stays in Qt Creator.

    An installed application cannot be started with output and Stop the way a process is:
    Qt Creator is a sandboxed application itself, so it opens a listener on the device's own
    loopback and starts the package with \c{aa start -U} and a URI of the scheme it declares,
    \c{<scheme>://run/<port>/<token>}.
    The template's ability hands the URI and a key to a native helper, which connects to
    the port and answers with an HMAC-SHA256 proof over \c{app:<port>/<token>}. Qt Creator
    verifies it, replies with its own proof over \c{creator:<port>/<token>} followed by the
    launch arguments as a JSON array and a NUL, and the helper then sends \c R and relays the
    application's standard output and error. A \c S from Qt Creator ends the application.

    The key is 32 random bytes made at deployment and held in hex, which is what the package
    carries. Another process on the device can reach the port, so nothing is trusted before
    the proof: the listener serves one peer, closes after it, and keeps at most a few
    connections that have not proven anything, dropping the oldest for a new one.
*/
class InstalledRunChannel final : public QTcpServer
{
    Q_OBJECT

public:
    static constexpr std::chrono::milliseconds defaultAuthenticationTimeout = 2s;
    static constexpr std::chrono::milliseconds defaultStopTimeout = 3s;

    InstalledRunChannel(const QByteArray &key, const QByteArray &arguments,
                        std::chrono::milliseconds authenticationTimeout
                        = defaultAuthenticationTimeout,
                        std::chrono::milliseconds stopTimeout = defaultStopTimeout)
        : m_key(key), m_arguments(arguments), m_authenticationTimeout(authenticationTimeout)
        , m_stopTimeout(stopTimeout)
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = nextPendingConnection())
                accept(socket);
        });
    }

    static constexpr int maxUnauthenticatedPeers = 64;

    bool listenOnLoopback()
    {
        if (!QTcpServer::listen(QHostAddress::LocalHost))
            return false;
        m_port = serverPort();
        return true;
    }

    quint16 port() const { return m_port; }
    QByteArray token() const { return m_token; }
    bool ready() const { return m_ready; }

    QByteArray proof(const QByteArray &role) const
    {
        const QByteArray message = role + QByteArray::number(port()) + '/' + m_token;
        return QMessageAuthenticationCode::hash(message, QByteArray::fromHex(m_key),
                                                QCryptographicHash::Sha256);
    }

    void stop()
    {
        if (!m_peer || !m_ready) {
            close();
            if (m_peer)
                m_peer->abort();
            const QList<QPointer<QTcpSocket>> pending = m_unauthenticated;
            for (const QPointer<QTcpSocket> &socket : pending) {
                if (socket)
                    socket->abort();
            }
            return;
        }

        m_peer->write(&stopCommand, sizeof(stopCommand));
        m_peer->flush();
        QTimer::singleShot(m_stopTimeout, m_peer.data(), [this, peer = m_peer] {
            if (peer && peer->state() != QAbstractSocket::UnconnectedState) {
                emit stopTimedOut();
                peer->abort();
            }
        });
    }

signals:
    void peerReady();
    void peerDisconnected();
    void output(const QByteArray &bytes);
    void stopTimedOut();

private:
    void accept(QTcpSocket *socket)
    {
        if (m_peer) {
            socket->abort();
            socket->deleteLater();
            return;
        }
        while (m_unauthenticated.size() >= maxUnauthenticatedPeers) {
            if (const QPointer<QTcpSocket> oldest = m_unauthenticated.takeFirst())
                oldest->abort();
        }
        m_unauthenticated.append(socket);

        auto timeout = new QTimer(socket);
        timeout->setSingleShot(true);
        timeout->start(m_authenticationTimeout);
        connect(timeout, &QTimer::timeout, socket, &QTcpSocket::abort);
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            m_unauthenticated.removeAll(socket);
            if (m_peer == socket)
                emit peerDisconnected();
            socket->deleteLater();
        });
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, timeout] {
            read(socket, timeout);
        });
    }

    static bool sameProof(const QByteArray &received, const QByteArray &expected)
    {
        unsigned difference = 0;
        for (qsizetype i = 0; i < expected.size(); ++i)
            difference |= uchar(received.at(i)) ^ uchar(expected.at(i));
        return difference == 0;
    }

    void read(QTcpSocket *socket, QTimer *timeout)
    {
        if (m_peer != socket) {
            const QByteArray expected = proof("app:");
            if (socket->bytesAvailable() < expected.size())
                return;
            if (m_peer || !sameProof(socket->read(expected.size()), expected)) {
                socket->abort();
                return;
            }
            m_unauthenticated.removeAll(socket);
            m_peer = socket;
            close();
            socket->write(proof("creator:") + m_arguments + '\0');
        }
        if (!m_ready) {
            if (socket->bytesAvailable() == 0)
                return;
            if (socket->read(1) != "R") {
                socket->abort();
                return;
            }
            timeout->stop();
            m_ready = true;
            emit peerReady();
        }
        const QByteArray bytes = socket->readAll();
        if (!bytes.isEmpty())
            emit output(bytes);
    }

    static constexpr char stopCommand = 'S';
    const QByteArray m_token = randomHex(16);
    const QByteArray m_key;
    const QByteArray m_arguments;
    const std::chrono::milliseconds m_authenticationTimeout;
    const std::chrono::milliseconds m_stopTimeout;
    QPointer<QTcpSocket> m_peer;
    QList<QPointer<QTcpSocket>> m_unauthenticated;
    quint16 m_port = 0;
    bool m_ready = false;
};

class InstalledLaunch
{
public:
    InstalledRunInfo info;
    QByteArray argumentJson;
};

class InstalledRunSettings
{
public:
    FilePath abilityAssistant = FilePath::fromString(Constants::HARMONYOS_ABILITY_ASSISTANT);
    std::chrono::milliseconds forceStopTimeout = 5s;
    std::chrono::milliseconds startTimeout = 10s;
    std::chrono::milliseconds connectTimeout = 10s;
    std::chrono::milliseconds authenticationTimeout
        = InstalledRunChannel::defaultAuthenticationTimeout;
    std::chrono::milliseconds stopTimeout = InstalledRunChannel::defaultStopTimeout;
};

static QStringList startAbilityArguments(const QString &bundle)
{
    return {"start",
            "-a", Constants::HARMONYOS_ABILITY_NAME,
            "-b", bundle,
            "-m", Constants::HARMONYOS_MODULE_NAME};
}

static ExecutableItem localForceStopTask(const InstalledRunSettings &settings,
                                         const std::function<QString()> &bundle,
                                         const std::function<void()> &onFailed = {})
{
    const auto onSetup = [abilityAssistant = settings.abilityAssistant, bundle](Process &process) {
        process.setCommand({abilityAssistant, {"force-stop", bundle()}});
    };
    const auto onDone = [onFailed](const Process &process, DoneWith result) {
        // aa exits with 0 also when it reports an error.
        if (result != DoneWith::Cancel && onFailed
            && !process.allOutput().contains("force stop process successfully")) {
            onFailed();
        }
        return DoneResult::Success;
    };
    return ProcessTask(onSetup, onDone).withTimeout(settings.forceStopTimeout, onFailed)
           || successItem;
}

static void reportForceStopFailed(RunControl *runControl)
{
    runControl->postMessage(Tr::tr("Cannot end the application with \"aa force-stop\"."),
                            ErrorMessageFormat);
}

ExecutableItem endInstalledApplicationTask(RunControl *runControl, const Storage<QString> &bundle)
{
    return localForceStopTask({}, [bundle] { return *bundle; },
                              [runControl] { reportForceStopFailed(runControl); });
}

static Result<InstalledLaunch> installedLaunch(RunControl *runControl)
{
    BuildConfiguration *const current = runControl->buildConfiguration();
    if (!current)
        return ResultError(Tr::tr("The run has no build configuration."));
    const Result<InstalledRunInfo> info = installedRunInfo(current);
    if (!info)
        return ResultError(info.error());
    const QStringList arguments
        = harmonyOsExtras(current->buildDirectory(), current->activeBuildKey()).launchArguments
          + runControl->commandLine().splitArguments();
    const QByteArray argumentJson
        = QJsonDocument(QJsonArray::fromStringList(arguments)).toJson(QJsonDocument::Compact);
    constexpr qsizetype maxArgumentBytes = 64 * 1024;
    if (argumentJson.size() >= maxArgumentBytes)
        return ResultError(Tr::tr("The application's launch arguments are too long."));
    return InstalledLaunch{*info, argumentJson};
}

static Group assistedRunRecipe(RunControl *runControl, InstalledRun run,
                               const std::function<Result<InstalledLaunch>()> &prepareLaunch,
                               const InstalledRunSettings &settings,
                               const std::function<void(bool)> &setLeftToEnd = {})
{
    const bool debugged = run == InstalledRun::Debugged;
    const Storage<InstalledRunInfo> launch;
    const Storage<QUrl> startUrl;
    const Storage<bool> startAttempted;
    const Storage<bool> startFailed;
    const Storage<bool> stopUnanswered;
    const Storage<std::unique_ptr<InstalledRunChannel>> channel;
    const Storage<QStringDecoder> decoder;
    const Storage<bool> canceled;
    const Storage<QObject> cancelScope;
    const QStoredBarrier connected;
    const QStoredBarrier disconnected;

    const auto bundle = [launch] { return launch->bundleName; };
    const auto onStartSetup = [abilityAssistant = settings.abilityAssistant, launch, startUrl,
                               startAttempted, setLeftToEnd](Process &process) {
        *startAttempted = true;
        if (setLeftToEnd)
            setLeftToEnd(true);
        process.setCommand({abilityAssistant, startAbilityArguments(launch->bundleName)
                                                  + QStringList{"-U", startUrl->toString()}});
    };
    const auto onStartDone = [abilityAssistant = settings.abilityAssistant, runControl, canceled,
                              startFailed](const Process &process, DoneWith result) {
        if (result == DoneWith::Cancel || *canceled)
            return DoneResult::Error;
        const QString answer = process.allOutput().trimmed();
        if (answer.contains("start ability successfully"))
            return DoneResult::Success;
        *startFailed = true;
        const QString reason = answer.isEmpty()
                                   ? process.exitMessage({abilityAssistant, {"start"}})
                                   : answer;
        runControl->postMessage(Tr::tr("\"aa start\" failed: %1").arg(reason),
                                ErrorMessageFormat);
        if (answer.isEmpty()) {
            runControl->postMessage(
                Tr::tr("Qt Creator may need ohos.permission.CUSTOM_SANDBOX to run aa."),
                ErrorMessageFormat);
        }
        return DoneResult::Error;
    };
    const auto onStartTimedOut = [runControl, canceled, startFailed] {
        if (*canceled)
            return;
        *startFailed = true;
        runControl->postMessage(Tr::tr("\"aa start\" did not answer."), ErrorMessageFormat);
    };

    const auto onConnectDone = [runControl, canceled](DoneWith result) {
        if (result != DoneWith::Error || *canceled)
            return;
        runControl->postMessage(
            Tr::tr("The installed application did not connect. Check that the application starts "
                   "on the device, and deploy it again if another package or another installation "
                   "of Qt Creator replaced it on the device."), ErrorMessageFormat);
    };
    const auto onConnected = [runControl, channel, canceled, debugged] {
        if (!(*channel)->ready()) {
            if (!*canceled) {
                runControl->postMessage(Tr::tr("The installed application could not start with "
                                               "output and Stop enabled."), ErrorMessageFormat);
            }
            return SetupResult::StopWithError;
        }
        if (!*canceled && !debugged)
            runControl->reportStarted();
        return SetupResult::Continue;
    };
    const auto onForceStopFailed = [runControl, startFailed] {
        if (!*startFailed)
            reportForceStopFailed(runControl);
    };

    return Group {
        launch, startUrl, startAttempted, startFailed, stopUnanswered, channel, decoder,
        canceled, cancelScope, connected, disconnected,
        onGroupSetup([=] {
            bool *const cancelRequested = canceled.activeStorage();
            auto *const server = channel.activeStorage();
            QBarrier *const started = connected.activeStorage();
            QObject::connect(runControl, &RunControl::canceled, cancelScope.activeStorage(),
                             [cancelRequested, server, started] {
                if (std::exchange(*cancelRequested, true) || !*server)
                    return;
                (*server)->stop();
                if (!(*server)->ready()) {
                    QMetaObject::invokeMethod(server->get(), [started] { started->advance(); },
                                              Qt::QueuedConnection);
                }
            });
        }),
        QBarrierTask(stopEarlierRun(runControl)),
        Group {
            onGroupSetup([canceled] {
                return *canceled ? SetupResult::StopWithSuccess : SetupResult::Continue;
            }),
            QSyncTask([=] {
                const Result<InstalledLaunch> prepared = prepareLaunch();
                if (!prepared) {
                    runControl->postMessage(prepared.error(), ErrorMessageFormat);
                    return false;
                }
                *launch = prepared->info;
                auto server = std::make_unique<InstalledRunChannel>(
                    launch->key, prepared->argumentJson, settings.authenticationTimeout,
                    settings.stopTimeout);
                if (!server->listenOnLoopback()) {
                    runControl->postMessage(Tr::tr("Cannot listen for application output: %1.")
                                                .arg(server->errorString()), ErrorMessageFormat);
                    return false;
                }
                QBarrier *const started = connected.activeStorage();
                QBarrier *const ended = disconnected.activeStorage();
                InstalledRunChannel *const receiver = server.get();
                QObject::connect(receiver, &InstalledRunChannel::peerReady, receiver,
                                 [started] { started->advance(); }, Qt::QueuedConnection);
                QObject::connect(receiver, &InstalledRunChannel::peerDisconnected, receiver,
                                 [receiver, started, ended] {
                    if (receiver->ready())
                        ended->advance();
                    else
                        started->advance();
                }, Qt::QueuedConnection);
                QObject::connect(receiver, &InstalledRunChannel::stopTimedOut, receiver,
                                 [runControl, debugged,
                                  unanswered = stopUnanswered.activeStorage()] {
                    *unanswered = true;
                    if (debugged)
                        return;
                    runControl->postMessage(
                        Tr::tr("The installed application did not stop in time. Ending it "
                               "with aa."), NormalMessageFormat);
                });
                *decoder = QStringDecoder(QStringDecoder::Utf8);
                auto *const outputDecoder = decoder.activeStorage();
                QObject::connect(receiver, &InstalledRunChannel::output, receiver,
                                 [runControl, outputDecoder](const QByteArray &bytes) {
                    runControl->postMessage((*outputDecoder)(bytes), StdOutFormat, false);
                });

                startUrl->setScheme(launch->scheme);
                startUrl->setHost("run");
                startUrl->setPath(QString("/%1/%2").arg(server->port())
                                      .arg(QString::fromLatin1(server->token())));
                *channel = std::move(server);
                return true;
            }),
            Group {
                stopOnSuccess,
                Group {
                    Group {
                        parallel,
                        stopOnSuccessOrError,
                        barrierAwaiterTask(connected),
                        Group {
                            localForceStopTask(settings, bundle),
                            ProcessTask(onStartSetup, onStartDone)
                                .withTimeout(settings.startTimeout, onStartTimedOut),
                            Group {
                                timeoutTask(settings.connectTimeout),
                                onGroupDone(onConnectDone)
                            }
                        }
                    },
                    Group {
                        onGroupSetup(onConnected),
                        barrierAwaiterTask(disconnected),
                        QSyncTask([stopUnanswered, setLeftToEnd] {
                            if (!*stopUnanswered && setLeftToEnd)
                                setLeftToEnd(false);
                            return !*stopUnanswered;
                        })
                    }
                },
                Group {
                    onGroupSetup([canceled, startAttempted] {
                        return *canceled && !*startAttempted ? SetupResult::StopWithSuccess
                                                             : SetupResult::Continue;
                    }),
                    localForceStopTask(settings, bundle, onForceStopFailed),
                    QSyncTask([canceled, setLeftToEnd] {
                        if (setLeftToEnd)
                            setLeftToEnd(false);
                        return *canceled;
                    })
                }
            }
        }
    };
}

Group installedRunRecipe(RunControl *runControl, InstalledRun run,
                         const std::function<void(bool)> &setLeftToEnd)
{
    return assistedRunRecipe(
        runControl, run, [runControl] { return installedLaunch(runControl); }, {}, setLeftToEnd);
}

bool isPlainExecutable(const FilePath &library, const FilePath &target)
{
    return library.isEmpty() && !target.isEmpty() && !target.fileName().endsWith(".so");
}

QString thisDeviceDeploymentName()
{
    return Tr::tr("Install on this device");
}

QString selectThisDeviceDeployment()
{
    return Tr::tr("An application built for this device runs as an installed package. "
                  "Select the \"%1\" deploy configuration.")
        .arg(thisDeviceDeploymentName());
}

Result<> checkApplicationLibrary(const FilePath &library)
{
    if (!library.isEmpty())
        return ResultOk;
    return ResultError(Tr::tr("The build has no deployment settings that name an application "
                              "library, so there is nothing to package. Only CMake projects "
                              "configured with the kit's Qt write them."));
}

std::optional<Result<FilePath>> installedApplicationLibrary(RunControl *runControl)
{
    if (!HostOsInfo::isHarmonyHost())
        return {};
    const BuildConfiguration *const bc = runControl->buildConfiguration();
    if (!bc)
        return {};
    const FilePath library = applicationLibrary(bc->buildDirectory(), bc->activeBuildKey());
    if (isPlainExecutable(library, runControl->targetFilePath()))
        return {};
    if (!isThisDeviceDeployment(bc))
        return ResultError(selectThisDeviceDeployment());
    if (const Result<> ready = checkApplicationLibrary(library); !ready)
        return ResultError(ready.error());
    return library;
}

static std::optional<Group> buildDeviceRunRecipe(RunControl *runControl)
{
    const std::optional<Result<FilePath>> library = installedApplicationLibrary(runControl);
    if (!library)
        return {};
    if (!*library)
        return runControl->errorTask(library->error());
    return installedRunRecipe(runControl);
}

Result<> checkQtcHostAvailable()
{
    const FilePath host = FilePath::fromString(Constants::HARMONYOS_HOST_PATH);
    if (host.isExecutableFile())
        return ResultOk;
    return ResultError(
        Tr::tr("Running or debugging an application that was built on the device requires "
               "\"%1\", which is only available in a Qt Creator installation on the device.")
            .arg(host.toUserOutput()));
}

CommandLine hostedCommandLine(const CommandLine &inferior, int gatePort)
{
    CommandLine cmd{FilePath::fromString(Constants::HARMONYOS_HOST_PATH),
                    {QString::number(gatePort), inferior.executable().path()}};
    cmd.addArgs(inferior.arguments(), CommandLine::Raw);
    return cmd;
}

void setupHostedProcess(Process &process, RunControl *runControl, int gatePort)
{
    process.setCommand(hostedCommandLine(runControl->commandLine(), gatePort));
    // The Qt the binary was built against is where its runpath says, but that Qt needs
    // the third-party libraries the application package would bring.
    Environment env = runControl->environment();
    if (const FilePath packages = settings().additionalPackages(); !packages.isEmpty())
        env.set("QTC_QT_HOST_LIBS", packages.pathAppended("lib").path());
    else
        env.unset("QTC_QT_HOST_LIBS");
    process.setEnvironment(env);
    process.setWorkingDirectory(FilePath::fromString(runControl->workingDirectory().path()));
}

class HarmonyOsBuildDeviceRunWorkerFactory final : public RunWorkerFactory
{
public:
    HarmonyOsBuildDeviceRunWorkerFactory()
    {
        setId("HarmonyOsBuildDeviceRunWorkerFactory");
        setRecipeProducer([](RunControl *runControl) -> Group {
            if (const std::optional<Group> recipe = buildDeviceRunRecipe(runControl))
                return *recipe;
            // Only the device Qt Creator runs on refuses to execute what it built.
            const CommandLine command = runControl->commandLine();
            if (!HostOsInfo::isHarmonyHost() || command.isEmpty()
                || !command.executable().isLocal()) {
                return runControl->processRecipe(runControl->processTask());
            }
            if (const Result<> host = checkQtcHostAvailable(); !host)
                return runControl->errorTask(host.error());
            return runControl->processRecipe(
                [runControl](Process &process) { setupHostedProcess(process, runControl, 0); });
        });
        addSupportedRunMode(ProjectExplorer::Constants::NORMAL_RUN_MODE);
        addSupportedRunConfig(Constants::HARMONYOS_BUILD_RUNCONFIG_ID);
        addSupportedDeviceType(Constants::HARMONYOS_BUILD_DEVICE_TYPE);
    }
};

class HarmonyOsRunConfigurationFactory final : public RunConfigurationFactory
{
public:
    HarmonyOsRunConfigurationFactory()
    {
        registerRunConfiguration<HarmonyOsRunConfiguration>(Constants::HARMONYOS_RUNCONFIG_ID);
        addSupportedTargetDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
        setDecorateDisplayNames(true);
    }
};

Group forceStopTask(const HdcCommand &command, const QString &bundle)
{
    const auto onSetup = [command, bundle](Process &process) {
        process.setCommand(command({"shell", "aa", "force-stop", bundle}));
        Sdk::setupHdcProcess(process);
    };
    return ProcessTask(onSetup) || successItem;
}

// The pid in what "pidof" printed: empty when there is no process, nothing when hdc failed,
// which it reports on stdout as well.
static std::optional<QString> pidFromAnswer(const QString &output)
{
    const QString answer = output.trimmed();
    bool isNumber = false;
    answer.toLongLong(&isNumber);
    if (isNumber || answer.isEmpty())
        return answer;
    return {};
}

ExecutableItem pidOfProcessTask(
    const HdcCommand &command,
    const QString &bundle,
    const std::function<bool(const QString &output)> &onOutput)
{
    const auto onSetup = [command, bundle](Process &process) {
        process.setCommand(command({"shell", "pidof", "-s", bundle}));
        Sdk::setupHdcProcess(process);
    };
    const auto onDone = [onOutput](const Process &process) {
        return onOutput(process.cleanedStdOut());
    };
    return ProcessTask(onSetup, onDone);
}

ExecutableItem pidOfTask(
    const HdcCommand &command,
    const QString &bundle,
    const std::function<bool(const QString &pid)> &onPid)
{
    return pidOfProcessTask(command, bundle, [onPid](const QString &output) {
        return onPid(pidFromAnswer(output).value_or(QString()));
    });
}

ApplicationState applicationState(const QString &pidofOutput, const QString &pid)
{
    const std::optional<QString> now = pidFromAnswer(pidofOutput);
    if (!now)
        return ApplicationState::Unknown;
    return *now == pid ? ApplicationState::Running : ApplicationState::Ended;
}

bool ApplicationPoll::takeAnswer(const QString &pidofOutput, const QString &pid)
{
    switch (applicationState(pidofOutput, pid)) {
    case ApplicationState::Running:
        unanswered = 0;
        seenRunning = true;
        return false;
    case ApplicationState::Ended:
        return true;
    case ApplicationState::Unknown:
        break;
    }
    // A passing hdc failure, such as a server restart, must not end the run.
    deviceLost = ++unanswered >= 5;
    return deviceLost;
}

ExecutableItem untilApplicationGone(
    RunControl *runControl,
    const HdcCommand &command,
    const QString &bundle,
    const Storage<QString> &pid,
    const std::function<void()> &onRunning)
{
    const Storage<ApplicationPoll> poll;
    const auto onOutput = [pid, poll, onRunning](const QString &output) {
        const bool wasSeen = poll->seenRunning;
        const bool isDone = poll->takeAnswer(output, *pid);
        if (onRunning && !wasSeen && poll->seenRunning)
            onRunning();
        return isDone;
    };
    const auto onGone = [runControl, poll] {
        if (!poll->deviceLost)
            return true;
        runControl->postMessage(
            Tr::tr("The device does not answer. The application may still be running."),
            ErrorMessageFormat);
        return false;
    };
    return Group {
        poll,
        Forever {
            stopOnSuccess,
            pidOfProcessTask(command, bundle, onOutput),
            timeoutTask(1s)
        },
        QSyncTask(onGone)
    };
}

void reportApplicationEnded(RunControl *runControl, const QString &bundle)
{
    runControl->postMessage(
        Tr::tr("The application \"%1\" ended. Its exit code is not known.").arg(bundle),
        NormalMessageFormat);
}

Group deviceRunRecipe(RunControl *runControl, const std::optional<RunnerDebugging> &debugging)
{
    const FilePath hdc = Sdk::hdcCommand(settings().sdkLocation());
    if (hdc.isEmpty()) {
        return runControl->errorTask(
            Tr::tr("No HarmonyOS SDK is configured; cannot launch on the device."));
    }

    BuildConfiguration * const bc = runControl->buildConfiguration();
    QTC_ASSERT(bc, return runControl->errorTask(
                        Tr::tr("No build configuration; cannot launch on the device.")));

    const QString bundle = bundleName(bc->buildDirectory(), bc->activeBuildKey());
    if (bundle.isEmpty()) {
        return runControl->errorTask(
            Tr::tr("Could not determine the application bundle name. "
                   "Build and deploy the package first."));
    }

    // Target the run device explicitly so the right one is used when several
    // are connected.
    QString serial;
    if (auto device = std::dynamic_pointer_cast<const HarmonyOsDevice>(runControl->device()))
        serial = device->serialNumber();

    const auto command = [hdc, serial](const QStringList &args) {
        CommandLine cmd{hdc};
        if (!serial.isEmpty())
            cmd.addArgs({"-t", serial});
        cmd.addArgs(args);
        return cmd;
    };

    // Running without installing: the package holds the runner, and this is the
    // channel it asks on. A reverse forward puts this listener on the device's own
    // loopback, and the runner connects to it.
    const bool viaChannel = isRunWithoutInstalling();
    const FilePath library = viaChannel
        ? applicationLibrary(bc->buildDirectory(), bc->activeBuildKey()) : FilePath();
    if (viaChannel && library.isEmpty()) {
        return runControl->errorTask(
            Tr::tr("Could not find the application library to hand to the runner. "
                   "Build and deploy the package first."));
    }

    const FilePath settings
        = deploymentSettings(bc->buildDirectory(), bc->activeBuildKey());
    const QtLibraries qt = viaChannel
        ? qtLibraries(library, libraryDirectories(settings), qtPlugins(settings))
        : QtLibraries();

    const Storage<std::unique_ptr<QTcpServer>> channelStorage;
    const auto openChannel = [channelStorage, runControl, library, qt, debugging] {
        RunnerHold * const hold = debugging ? debugging->hold.activeStorage() : nullptr;
        QBarrier * const held = debugging ? debugging->held.activeStorage() : nullptr;
        auto server = std::make_unique<QTcpServer>();
        if (!server->listen(QHostAddress::LocalHost)) {
            runControl->postMessage(
                Tr::tr("Could not open the channel the runner asks on: %1")
                    .arg(server->errorString()), ErrorMessageFormat);
            return false;
        }
        QTcpServer * const channel = server.get();
        QObject::connect(channel, &QTcpServer::newConnection, channel,
                         [channel, runControl, library, qt, hold, held] {
            while (QTcpSocket * const socket = channel->nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::disconnected,
                                 socket, &QTcpSocket::deleteLater);
                new Handover(socket, library, qt, runControl, hold, held);
            }
        });
        *channelStorage = std::move(server);
        return true;
    };

    // A forward outlives a run that Qt Creator did not get to clean up after, and
    // the port on the device is the one the runner was built to ask, so a leftover
    // has to go before this run can claim it.
    const Storage<QString> staleStorage;
    const QString channelPort = QString("tcp:%1").arg(Constants::HARMONYOS_CHANNEL_PORT);

    const auto onChannelListSetup = [command](Process &process) {
        process.setCommand(command({"fport", "ls"}));
        Sdk::setupHdcProcess(process);
    };
    const auto onChannelListDone = [staleStorage, channelPort](const Process &process) {
        const QStringList lines = process.cleanedStdOut().split('\n', Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            if (!line.contains("[Reverse]"))
                continue;
            const QStringList fields = line.simplified().split(' ');
            const qsizetype at = fields.indexOf(channelPort);
            if (at >= 0 && at + 1 < fields.size())
                *staleStorage = fields.at(at + 1);
        }
    };
    const auto onChannelDropSetup = [command, staleStorage, channelPort](Process &process) {
        if (staleStorage->isEmpty())
            return SetupResult::StopWithSuccess;
        process.setCommand(command({"fport", "rm", channelPort, *staleStorage}));
        Sdk::setupHdcProcess(process);
        return SetupResult::Continue;
    };
    const auto onChannelForwardSetup
        = [command, channelStorage, channelPort](Process &process) {
        if (!*channelStorage)
            return SetupResult::StopWithSuccess;
        const QString host
            = QString("tcp:%1").arg((*channelStorage)->serverPort());
        process.setCommand(command({"rport", channelPort, host}));
        Sdk::setupHdcProcess(process);
        return SetupResult::Continue;
    };
    const auto onChannelForwardDone = [runControl](const Process &process) {
        if (process.allOutput().contains("[Fail]")) {
            runControl->postMessage(
                Tr::tr("Could not offer the application to the device: %1")
                    .arg(process.allOutput().trimmed()), ErrorMessageFormat);
        }
    };

    const auto channelGroup = [=] {
        if (!viaChannel)
            return Group { nullItem };
        return Group {
            finishAllAndSuccess,
            staleStorage,
            QSyncTask(openChannel),
            ProcessTask(onChannelListSetup, onChannelListDone),
            ProcessTask(onChannelDropSetup),
            ProcessTask(onChannelForwardSetup, onChannelForwardDone)
        };
    };

    // What the runner's cache lacks of the Qt goes there before the start, not over the
    // channel: a runner without a Qt of its own takes one while the platform is waiting
    // for the ability, and a Qt takes longer than the platform waits. hdc can neither
    // create a directory for a single file nor delete one, but a directory it sends
    // lands in whatever is already there.
    const Storage<QList<QtLibrary>> missingStorage;
    const Storage<std::unique_ptr<TemporaryDirectory>> stageStorage;
    const QString cache = QString("qtcrun/qt/") + qt.tag;

    const auto onCacheListSetup = [command, bundle, cache](Process &process) {
        // The sandbox as the shell sees it, for the device's one user.
        process.setCommand(command(
            {"shell", QString("cd /data/app/el2/100/base/%1/files/%2 && "
                              "find . -type f -exec stat -c '%s %n' {} +")
                          .arg(bundle, cache)}));
    };
    const auto onCacheListDone = [missingStorage, qt](const Process &process, DoneWith) {
        *missingStorage = missingLibraries(qt, process.cleanedStdOut());
        return DoneResult::Success;
    };
    const auto onStageSetup = [command, bundle, qt, missingStorage, stageStorage,
                               runControl](Process &process) {
        if (missingStorage->isEmpty())
            return SetupResult::StopWithSuccess;
        auto stage = std::make_unique<TemporaryDirectory>("qtc-harmonyos-qt-XXXXXX");
        const FilePath root = stage->path().pathAppended("qtcrun");
        qint64 size = 0;
        for (const QtLibrary &entry : *missingStorage) {
            const FilePath link = root.pathAppended("qt/" + qt.tag + '/'
                                                      + cachedPath(entry.name));
            Result<> linked = link.parentDir().ensureWritableDir();
            if (linked)
                linked = entry.file.createSymLink(link);
            if (!linked) {
                runControl->postMessage(linked.error(), ErrorMessageFormat);
                return SetupResult::StopWithError;
            }
            size += entry.file.fileSize();
        }
        runControl->postMessage(Tr::tr("Handing %1 of %2 libraries to the runner "
                                       "(%3 MB). It keeps them for the next run.")
                                    .arg(missingStorage->size()).arg(qt.files.size())
                                    .arg(size / (1024 * 1024)), NormalMessageFormat);
        process.setCommand(command({"file", "send", "-b", bundle, root.nativePath(),
                                    "data/storage/el2/base/files/"}));
        Sdk::setupHdcProcess(process);
        *stageStorage = std::move(stage);
        return SetupResult::Continue;
    };
    const auto onStageDone = [runControl](const Process &process) {
        if (!process.allOutput().contains("[Fail]"))
            return DoneResult::Success;
        runControl->postMessage(Tr::tr("Could not hand the Qt to the runner: %1")
                                    .arg(process.allOutput().trimmed()),
                                ErrorMessageFormat);
        return DoneResult::Error;
    };

    const auto stageGroup = [=] {
        if (qt.files.isEmpty())
            return Group { nullItem };
        return Group {
            missingStorage,
            stageStorage,
            ProcessTask(onCacheListSetup, onCacheListDone),
            ProcessTask(onStageSetup, onStageDone)
        };
    };

    // What the application has to be started with. The platform plugin turns this
    // Want parameter into the arguments main() gets, so a HAP needs no launch
    // script and the project's own build is what says which ones it needs.
    const QStringList launchArguments
        = harmonyOsExtras(bc->buildDirectory(), bc->activeBuildKey()).launchArguments;

    const auto onStartSetup = [command, bundle, launchArguments](Process &process) {
        QStringList arguments = QStringList{"shell", "aa"} + startAbilityArguments(bundle);
        if (!launchArguments.isEmpty()) {
            const QByteArray json = QJsonDocument(
                QJsonArray::fromStringList(launchArguments)).toJson(QJsonDocument::Compact);
            // hdc hands the whole line to a shell on the device, which would eat the
            // quotes the JSON is made of and leave the platform plugin with something
            // it cannot parse - and an application that dies in onCreate.
            arguments << "--ps" << "io.qt.appArgsJson"
                      << '\'' + QString::fromUtf8(json) + '\'';
        }
        process.setCommand(command(arguments));
    };

    // "aa start" returns as soon as the ability was launched, so it cannot stand in
    // for the application's lifetime. Follow the application's hilog output instead:
    // that keeps the run alive, feeds the application output pane, and lets the run
    // be stopped. Polling for the process is still needed because hilog keeps
    // waiting once the process is gone.
    const Storage<QString> pidStorage;

    const auto storePid = [pidStorage](const QString &pid) {
        *pidStorage = pid;
        return !pid.isEmpty();
    };

    const auto onLogSetup = [command, pidStorage](Process &process) {
        process.setCommand(command({"shell", "hilog", "-P", *pidStorage}));
    };

    // Under the debugger the runner holds the application once it is mapped, and the
    // debugger takes over from there.
    const auto heldGroup = [=] {
        if (!debugging)
            return Group { nullItem };
        return Group {
            barrierAwaiterTask(debugging->held).withTimeout(30s),
            onGroupDone([runControl](DoneWith result) {
                if (result != DoneWith::Success) {
                    runControl->postMessage(Tr::tr("The runner did not hold the application "
                                                   "for the debugger."), ErrorMessageFormat);
                }
            })
        };
    };
    // The debugger reports the start of a debug run.
    const ProcessTask logTask
        = runControl->processTaskWithModifier(onLogSetup, {.reportsExit = false});

    return Group {
        pidStorage,
        channelStorage,
        channelGroup(),
        forceStopTask(command, bundle),
        stageGroup(),
        // However the run ends, Stop included, the application ends with it.
        Group {
            continueOnError,
            Group {
                ProcessTask(onStartSetup),
                pidOfTask(command, bundle, storePid),
                heldGroup(),
                Group {
                    parallel,
                    stopOnSuccessOrError,
                    debugging ? Group { logTask } : runControl->processRecipe(logTask),
                    Group {
                        untilApplicationGone(runControl, command, bundle, pidStorage),
                        // Through the channel, the runner reports how the application ended.
                        viaChannel ? nullItem : QSyncTask([runControl, bundle] {
                            reportApplicationEnded(runControl, bundle);
                        })
                    }
                }
            }.withCancel(runControl->canceler()),
            forceStopTask(command, bundle)
        },
        onGroupDone([command, channelPort, channelStorage] {
            if (*channelStorage) {
                Process::startDetached(command(
                    {"fport", "rm", channelPort,
                     QString("tcp:%1").arg((*channelStorage)->serverPort())}));
            }
        })
    };
}

class HarmonyOsRunWorkerFactory final : public RunWorkerFactory
{
public:
    HarmonyOsRunWorkerFactory()
    {
        setId("HarmonyOsRunWorkerFactory");
        setRecipeProducer([](RunControl *runControl) {
            return deviceRunRecipe(runControl);
        });
        addSupportedRunMode(ProjectExplorer::Constants::NORMAL_RUN_MODE);
        addSupportedRunConfig(Constants::HARMONYOS_RUNCONFIG_ID);
        addSupportedDeviceType(Constants::HARMONYOS_DEVICE_TYPE);
    }
};

void setupHarmonyOsRunSupport()
{
    static HarmonyOsRunConfigurationFactory theHarmonyOsRunConfigurationFactory;
    static HarmonyOsRunWorkerFactory theHarmonyOsRunWorkerFactory;
    static HarmonyOsBuildDeviceRunConfigurationFactory theBuildDeviceRunConfigurationFactory;
    static HarmonyOsBuildDeviceRunWorkerFactory theBuildDeviceRunWorkerFactory;
}

#ifdef WITH_TESTS
class QueuedRun
{
public:
    QueuedRun()
    {
        const auto onRunSetup = [this](QBarrier &barrier) {
            if (!canceledSpy.isEmpty())
                return SetupResult::StopWithSuccess;
            ++starts;
            running = &barrier;
            return SetupResult::Continue;
        };
        control.setRunRecipe({
            QBarrierTask(stopEarlierRun(&control)),
            QBarrierTask(onRunSetup)
        });
    }

    void end() { running->advance(); }

    RunControl control{ProjectExplorer::Constants::NORMAL_RUN_MODE};
    QSignalSpy canceledSpy{&control, &RunControl::canceled};
    QPointer<QBarrier> running;
    int starts = 0;
};

enum class FakeApplication {
    StaysAway,
    DropsBeforeReady,
    StoppedBeforeReady,
    Ends,
    EndsOnStop,
    IgnoresStop
};
enum class StopDuring { Nothing, FirstForceStop, Start };

class HarmonyOsInstalledRunTest final : public QObject
{
    Q_OBJECT

private:
    static constexpr std::chrono::milliseconds slowAuthenticationTimeout = 1min;

private slots:
    void testAssistedRun_data()
    {
        QTest::addColumn<InstalledRun>("run");
        QTest::addColumn<QByteArray>("onForceStop");
        QTest::addColumn<QByteArray>("onStart");
        QTest::addColumn<FakeApplication>("application");
        QTest::addColumn<StopDuring>("stopDuring");
        QTest::addColumn<InstalledRunSettings>("settings");
        QTest::addColumn<DoneWith>("result");
        QTest::addColumn<std::optional<int>>("forceStops");
        QTest::addColumn<QStringList>("messages");

        const InstalledRun plain = InstalledRun::Plain;
        const InstalledRun debugged = InstalledRun::Debugged;
        const QByteArray ended = "echo 'force stop process successfully.'";
        const QByteArray started = "echo 'start ability successfully.'";
        const QByteArray refused = "echo 'error: refused'";
        const QByteArray hangs = "exec sleep 600";
        const QByteArray firstHangs
            = "[ $(wc -l < \"$calls\") -eq 1 ] && exec sleep 600\n" + refused;

        InstalledRunSettings patient;
        patient.forceStopTimeout = 1h;
        patient.startTimeout = 1h;
        patient.connectTimeout = 1h;
        patient.authenticationTimeout = 1h;
        patient.stopTimeout = 1h;
        InstalledRunSettings shortStart = patient;
        shortStart.startTimeout = 0ms;
        InstalledRunSettings shortConnect = patient;
        shortConnect.connectTimeout = 0ms;
        InstalledRunSettings shortStop = patient;
        shortStop.stopTimeout = 0ms;
        InstalledRunSettings shortStops = shortStop;
        shortStops.forceStopTimeout = 0ms;

        const std::optional<int> once = 1;
        const std::optional<int> twice = 2;
        const std::optional<int> notCounted;

        const QString notStopped = "did not stop in time";
        const QString notEnded = "Cannot end the application";
        const QString startFailed = "\"aa start\" failed: error: refused";

        QTest::newRow("application answers Stop")
            << plain << ended << started << FakeApplication::EndsOnStop << StopDuring::Nothing
            << patient << DoneWith::Success << once << QStringList();
        QTest::newRow("application ends")
            << plain << ended << started << FakeApplication::Ends << StopDuring::Nothing
            << patient << DoneWith::Success << once << QStringList();
        QTest::newRow("Stop unanswered")
            << plain << ended << started << FakeApplication::IgnoresStop << StopDuring::Nothing
            << shortStop << DoneWith::Success << twice << QStringList{notStopped};
        QTest::newRow("Stop unanswered, debugged")
            << debugged << ended << started << FakeApplication::IgnoresStop << StopDuring::Nothing
            << shortStop << DoneWith::Success << twice << QStringList();
        QTest::newRow("Stop unanswered, force-stop refused")
            << plain << refused << started << FakeApplication::IgnoresStop << StopDuring::Nothing
            << shortStop << DoneWith::Success << twice << QStringList{notStopped, notEnded};
        QTest::newRow("Stop unanswered, force-stop hangs")
            << plain << hangs << started << FakeApplication::IgnoresStop << StopDuring::Nothing
            << shortStops << DoneWith::Success << notCounted
            << QStringList{notStopped, notEnded};
        QTest::newRow("start refused")
            << plain << ended << refused << FakeApplication::StaysAway << StopDuring::Nothing
            << patient << DoneWith::Error << twice << QStringList{startFailed};
        QTest::newRow("start and force-stop refused")
            << plain << refused << refused << FakeApplication::StaysAway << StopDuring::Nothing
            << patient << DoneWith::Error << twice << QStringList{startFailed};
        QTest::newRow("start fails without output")
            << plain << ended << QByteArray("exit 1") << FakeApplication::StaysAway
            << StopDuring::Nothing << patient << DoneWith::Error << twice
            << QStringList{"\"aa start\" failed: ", "ohos.permission.CUSTOM_SANDBOX"};
        QTest::newRow("start does not answer")
            << plain << ended << hangs << FakeApplication::StaysAway << StopDuring::Nothing
            << shortStart << DoneWith::Error << twice
            << QStringList{"\"aa start\" did not answer"};
        QTest::newRow("start does not answer, force-stop refused")
            << plain << refused << hangs << FakeApplication::StaysAway << StopDuring::Nothing
            << shortStart << DoneWith::Error << twice
            << QStringList{"\"aa start\" did not answer"};
        QTest::newRow("application does not connect")
            << plain << ended << started << FakeApplication::StaysAway << StopDuring::Nothing
            << shortConnect << DoneWith::Error << twice << QStringList{"did not connect"};
        QTest::newRow("application drops before it is ready")
            << plain << ended << started << FakeApplication::DropsBeforeReady
            << StopDuring::Nothing << patient << DoneWith::Error << twice
            << QStringList{"could not start with output and Stop enabled"};
        QTest::newRow("Stop during the first force-stop")
            << plain << firstHangs << started << FakeApplication::StaysAway
            << StopDuring::FirstForceStop << patient << DoneWith::Success << once << QStringList();
        QTest::newRow("Stop during the start")
            << plain << ended << hangs << FakeApplication::StaysAway << StopDuring::Start
            << patient << DoneWith::Success << twice << QStringList();
        QTest::newRow("Stop during the handshake")
            << plain << ended << started << FakeApplication::StoppedBeforeReady
            << StopDuring::Nothing << patient << DoneWith::Success << twice << QStringList();
    }

    void testAssistedRun()
    {
        if (HostOsInfo::isWindowsHost())
            QSKIP("The stand-in for aa is a shell script.");

        QFETCH(InstalledRun, run);
        QFETCH(QByteArray, onForceStop);
        QFETCH(QByteArray, onStart);
        QFETCH(FakeApplication, application);
        QFETCH(StopDuring, stopDuring);
        QFETCH(InstalledRunSettings, settings);
        QFETCH(DoneWith, result);
        QFETCH(std::optional<int>, forceStops);
        QFETCH(QStringList, messages);

        TemporaryDirectory directory("harmonyos-assisted-run");
        QVERIFY(directory.isValid());
        const FilePath callsFile = directory.filePath("calls");
        settings.abilityAssistant = directory.filePath("aa");
        const Result<qint64> written = settings.abilityAssistant.writeFileContents(
            "#!/bin/sh\n[ \"$1\" = probe ] && exit 0\n"
            "calls='" + callsFile.path().toUtf8() + "'\necho \"$*\" >> \"$calls\"\n"
            "case \"$1\" in\nforce-stop)\n" + onForceStop + "\n;;\nstart)\n" + onStart
            + "\n;;\nesac\n");
        if (!written)
            QFAIL(qPrintable(written.error()));
        QVERIFY(settings.abilityAssistant.setPermissions(QFile::ReadOwner | QFile::WriteOwner
                                                         | QFile::ExeOwner));
        const auto standInRuns = [&settings] {
            Process process;
            process.setCommand({settings.abilityAssistant, {"probe"}});
            process.runBlocking();
            return process.result() == ProcessResult::FinishedWithSuccess;
        };
        // A process forked by another thread can briefly hold the script open for writing.
        QTRY_VERIFY(standInRuns());
        const auto calls = [callsFile](const QByteArray &command) {
            QByteArrayList lines = callsFile.fileContents().value_or(QByteArray()).split('\n');
            lines.removeLast();
            return Utils::filtered(lines, [command](const QByteArray &line) {
                return line.split(' ').constFirst() == command;
            });
        };

        const InstalledLaunch launch{{"com.example.hello", "example", "00ff"}, R"(["argument"])"};
        RunControl runControl(ProjectExplorer::Constants::NORMAL_RUN_MODE);
        QSignalSpy startedSpy(&runControl, &RunControl::started);
        QString output;
        QStringList posted;
        connect(&runControl, &RunControl::appendMessage, &runControl,
                [&](const QString &message, OutputFormat format) {
            if (format == StdOutFormat)
                output += message;
            else
                posted += message;
        });

        QTest::failOnWarning(QRegularExpression("Nested execution of handlers"));
        std::optional<DoneWith> done;
        QList<bool> leftToEndChanges;
        QTaskTree taskTree(assistedRunRecipe(
            &runControl, run, [launch] { return Result<InstalledLaunch>(launch); }, settings,
            [&leftToEndChanges](bool left) { leftToEndChanges += left; }));
        connect(&taskTree, &QTaskTree::done, &taskTree, [&done](DoneWith doneWith) {
            done = doneWith;
        });
        taskTree.start();

        if (stopDuring == StopDuring::FirstForceStop) {
            QTRY_COMPARE(calls("force-stop").size(), 1);
            runControl.initiateStop();
        } else if (stopDuring == StopDuring::Start) {
            QTRY_COMPARE(calls("start").size(), 1);
            runControl.initiateStop();
        }

        QTcpSocket socket;
        if (application != FakeApplication::StaysAway) {
            QTRY_COMPARE(calls("start").size(), 1);
            const QByteArray start = calls("start").constFirst();
            const QByteArray prefix = QByteArray("start -a ") + Constants::HARMONYOS_ABILITY_NAME
                                      + " -b com.example.hello -m "
                                      + Constants::HARMONYOS_MODULE_NAME + " -U example://run/";
            QVERIFY2(start.startsWith(prefix), start.constData());
            const QByteArray challenge = start.sliced(prefix.size());
            socket.connectToHost(QHostAddress::LocalHost,
                                 challenge.left(challenge.indexOf('/')).toUShort());
            QTRY_COMPARE(socket.state(), QAbstractSocket::ConnectedState);
            socket.write(QMessageAuthenticationCode::hash(
                QByteArray("app:" + challenge), QByteArray::fromHex(launch.info.key),
                QCryptographicHash::Sha256));
            const QByteArray argumentsFrame = launch.argumentJson + '\0';
            QByteArray reply;
            QTRY_VERIFY((reply += socket.readAll()).endsWith(argumentsFrame));

            if (application == FakeApplication::DropsBeforeReady) {
                socket.abort();
            } else if (application == FakeApplication::StoppedBeforeReady) {
                runControl.initiateStop();
            } else {
                socket.write("Rhello\n");
                QTRY_COMPARE(output, QString("hello\n"));
                if (run == InstalledRun::Plain)
                    QTRY_COMPARE(startedSpy.size(), 1);
                if (application == FakeApplication::Ends) {
                    socket.disconnectFromHost();
                } else {
                    runControl.initiateStop();
                    if (application == FakeApplication::EndsOnStop) {
                        QTRY_VERIFY(socket.bytesAvailable() > 0);
                        QCOMPARE(socket.readAll(), QByteArray("S"));
                        socket.disconnectFromHost();
                    }
                }
            }
        }

        QTRY_VERIFY(done);
        QCOMPARE(*done, result);
        QCOMPARE(posted.size(), messages.size());
        for (qsizetype i = 0; i < messages.size(); ++i)
            QVERIFY2(posted.at(i).contains(messages.at(i)), qPrintable(posted.at(i)));
        const bool ready = !output.isEmpty();
        QCOMPARE(startedSpy.size(), ready && run == InstalledRun::Plain ? 1 : 0);
        if (forceStops) {
            QCOMPARE(calls("force-stop"),
                     QByteArrayList(*forceStops, "force-stop com.example.hello"));
            QVERIFY(callsFile.fileContents().value_or(QByteArray()).startsWith("force-stop "));
        }
        if (stopDuring == StopDuring::FirstForceStop)
            QVERIFY(calls("start").isEmpty());
        const QList<bool> startedAndEnded{true, false};
        QCOMPARE(leftToEndChanges,
                 stopDuring == StopDuring::FirstForceStop ? QList<bool>() : startedAndEnded);
    }

    void testPlainExecutable_data()
    {
        QTest::addColumn<FilePath>("library");
        QTest::addColumn<FilePath>("target");
        QTest::addColumn<bool>("isPlain");

        const FilePath library = FilePath::fromString("/build/libapp.so");
        QTest::newRow("executable") << FilePath() << FilePath::fromString("/build/app") << true;
        QTest::newRow("library target") << FilePath() << library << false;
        QTest::newRow("application") << library << library << false;
        QTest::newRow("no target") << FilePath() << FilePath() << false;
    }

    void testPlainExecutable()
    {
        QFETCH(FilePath, library);
        QFETCH(FilePath, target);
        QFETCH(bool, isPlain);
        QCOMPARE(isPlainExecutable(library, target), isPlain);
    }

    void testRunsDoNotOverlap()
    {
        QueuedRun first;
        QueuedRun second;
        QueuedRun third;
        first.control.initiateStart();
        QCOMPARE(first.starts, 1);

        second.control.initiateStart();
        third.control.initiateStart();
        QTRY_COMPARE(first.canceledSpy.count(), 1);
        QTRY_COMPARE(second.canceledSpy.count(), 1);
        QVERIFY(second.control.isRunning());
        QCOMPARE(third.starts, 0);

        first.end();
        QTRY_COMPARE(third.starts, 1);
        QCOMPARE(second.starts, 0);
        QVERIFY(second.control.isStopped());
        third.end();
    }

    void testStopWhileWaitingForTheEarlierRun()
    {
        QueuedRun first;
        QueuedRun second;
        first.control.initiateStart();
        second.control.initiateStart();
        QTRY_COMPARE(first.canceledSpy.count(), 1);

        second.control.initiateStop();
        QVERIFY(second.control.isRunning());
        first.end();
        QTRY_VERIFY(second.control.isStopped());
        QCOMPARE(second.starts, 0);
    }

    void testProofUsesTheRawKeyBytes()
    {
        const QByteArray keyBytes = QByteArray::fromHex(
            "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
        InstalledRunChannel channel(keyBytes.toHex(), R"([])");
        QVERIFY(channel.listenOnLoopback());

        const QByteArray challenge = QByteArray::number(channel.port()) + '/' + channel.token();
        const QByteArray appMessage = QByteArray("app:") + challenge;
        const QByteArray creatorMessage = QByteArray("creator:") + challenge;
        QCOMPARE(channel.proof("app:"),
                 QMessageAuthenticationCode::hash(appMessage, keyBytes,
                                                  QCryptographicHash::Sha256));
        QCOMPARE(channel.proof("creator:"),
                 QMessageAuthenticationCode::hash(creatorMessage, keyBytes,
                                                  QCryptographicHash::Sha256));
    }

    void testOutputAndStop()
    {
        InstalledRunChannel channel("packaged key", R"(["argument"])", slowAuthenticationTimeout);
        QVERIFY(channel.listenOnLoopback());
        QByteArray output;
        bool connected = false;
        connect(&channel, &InstalledRunChannel::peerReady, &channel, [&] { connected = true; });
        connect(&channel, &InstalledRunChannel::output, &channel,
                [&](const QByteArray &bytes) { output += bytes; });

        QTcpSocket stranger;
        stranger.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(stranger.state(), QAbstractSocket::ConnectedState);
        const QByteArray invalidProof(channel.proof("app:").size(), 'x');
        QCOMPARE(stranger.write(invalidProof), invalidProof.size());
        QTRY_COMPARE(stranger.state(), QAbstractSocket::UnconnectedState);
        QVERIFY(!connected);
        QVERIFY(output.isEmpty());

        QTcpSocket app;
        app.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(app.state(), QAbstractSocket::ConnectedState);
        const auto connectedChild = [&channel]() -> QTcpSocket * {
            for (QTcpSocket *const child : channel.findChildren<QTcpSocket *>()) {
                if (child->state() == QAbstractSocket::ConnectedState)
                    return child;
            }
            return nullptr;
        };
        QTRY_VERIFY(connectedChild());
        const auto peer = connectedChild();
        QSignalSpy fragment(peer, &QTcpSocket::readyRead);
        const QByteArray proof = channel.proof("app:");
        const QByteArray first = proof.left(proof.size() / 2);
        QCOMPARE(app.write(first), first.size());
        QTRY_COMPARE(fragment.size(), 1);
        const QByteArray rest = proof.sliced(first.size());
        QCOMPARE(app.write(rest), rest.size());
        const QByteArray reply = channel.proof("creator:") + R"(["argument"])" + '\0';
        QTRY_COMPARE(app.bytesAvailable(), reply.size());
        QCOMPARE(app.readAll(), reply);
        QVERIFY(!connected);
        QCOMPARE(app.write("Rhello\n"), qint64(7));
        QTRY_COMPARE(output, QByteArray("hello\n"));
        QVERIFY(connected);

        channel.stop();
        QTRY_VERIFY(app.bytesAvailable() > 0);
        QCOMPARE(app.readAll(), QByteArray("S"));
    }

    void testReadyAndOutputInOneChunk()
    {
        InstalledRunChannel channel("packaged key", R"([])", slowAuthenticationTimeout);
        QVERIFY(channel.listenOnLoopback());
        QSignalSpy ready(&channel, &InstalledRunChannel::peerReady);
        QByteArray output;
        connect(&channel, &InstalledRunChannel::output, &channel,
                [&](const QByteArray &bytes) { output += bytes; });

        QTcpSocket app;
        app.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(app.state(), QAbstractSocket::ConnectedState);
        const QByteArray request = channel.proof("app:") + "Rfirst\nsecond\n";
        QCOMPARE(app.write(request), request.size());
        QTRY_COMPARE(ready.size(), 1);
        QTRY_COMPARE(output, QByteArray("first\nsecond\n"));
    }

    void testServesOnePeer()
    {
        InstalledRunChannel channel("packaged key", R"([])", slowAuthenticationTimeout);
        QVERIFY(channel.listenOnLoopback());
        QTcpSocket app;
        app.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(app.state(), QAbstractSocket::ConnectedState);
        QCOMPARE(app.write(channel.proof("app:")), channel.proof("app:").size());
        QTRY_VERIFY(app.bytesAvailable() > 0);

        QTcpSocket second;
        second.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(second.state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(second.error(), QAbstractSocket::ConnectionRefusedError);
    }

    void testStopBeforeReadyEndsThePeer()
    {
        InstalledRunChannel channel("packaged key", R"([])", slowAuthenticationTimeout);
        QVERIFY(channel.listenOnLoopback());
        QSignalSpy disconnected(&channel, &InstalledRunChannel::peerDisconnected);
        QTcpSocket app;
        app.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(app.state(), QAbstractSocket::ConnectedState);
        QCOMPARE(app.write(channel.proof("app:")), channel.proof("app:").size());
        QTRY_VERIFY(app.bytesAvailable() > 0);

        channel.stop();
        QTRY_COMPARE(disconnected.size(), 1);
        QVERIFY(!channel.ready());
        QTRY_COMPARE(app.state(), QAbstractSocket::UnconnectedState);
    }

    void testStopBeforeAuthenticationEndsPendingPeers()
    {
        InstalledRunChannel channel("packaged key", R"([])", slowAuthenticationTimeout);
        QVERIFY(channel.listenOnLoopback());
        QTcpSocket app;
        app.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(app.state(), QAbstractSocket::ConnectedState);
        QTRY_COMPARE(channel.findChildren<QTcpSocket *>().size(), 1);

        channel.stop();
        QTRY_COMPARE(app.state(), QAbstractSocket::UnconnectedState);
        QVERIFY(!channel.ready());
    }

    void testSilentPeerIsDroppedAfterTheAuthenticationTimeout()
    {
        InstalledRunChannel channel("packaged key", R"([])", 50ms);
        QVERIFY(channel.listenOnLoopback());
        QTcpSocket silent;
        silent.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(silent.state(), QAbstractSocket::ConnectedState);
        QTRY_COMPARE(silent.state(), QAbstractSocket::UnconnectedState);
        QVERIFY(!channel.ready());
    }

    void testOldestUnauthenticatedPeerIsDropped()
    {
        InstalledRunChannel channel("packaged key", R"([])", slowAuthenticationTimeout);
        QVERIFY(channel.listenOnLoopback());
        std::vector<std::unique_ptr<QTcpSocket>> silent;
        for (int i = 0; i < InstalledRunChannel::maxUnauthenticatedPeers; ++i) {
            silent.push_back(std::make_unique<QTcpSocket>());
            silent.back()->connectToHost(QHostAddress::LocalHost, channel.port());
            QTRY_COMPARE(silent.back()->state(), QAbstractSocket::ConnectedState);
            QTRY_COMPARE(channel.findChildren<QTcpSocket *>().size(), i + 1);
        }

        QTcpSocket app;
        app.connectToHost(QHostAddress::LocalHost, channel.port());
        QTRY_COMPARE(app.state(), QAbstractSocket::ConnectedState);
        QTRY_COMPARE(silent.front()->state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(silent.back()->state(), QAbstractSocket::ConnectedState);
        QCOMPARE(app.write(channel.proof("app:")), channel.proof("app:").size());
        QTRY_VERIFY(app.bytesAvailable() > 0);
    }
};

QObject *createHarmonyOsInstalledRunTest()
{
    return new HarmonyOsInstalledRunTest;
}
#endif

} // namespace HarmonyOs::Internal

#include "harmonyosrunconfiguration.moc"
