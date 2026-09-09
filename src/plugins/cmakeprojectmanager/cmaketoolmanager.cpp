// Copyright (C) 2016 Canonical Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cmaketoolmanager.h"

#include "cmakekitaspect.h"
#include "cmakeprojectmanagertr.h"
#include "cmakeprojectconstants.h"
#include "cmakespecificsettings.h"

#include <coreplugin/helpmanager.h>
#include <coreplugin/icore.h>

#include <projectexplorer/buildsystem.h>
#include <projectexplorer/devicesupport/devicemanager.h>
#include <projectexplorer/devicesupport/idevice.h>
#include <projectexplorer/projectmanager.h>
#include <projectexplorer/projecttree.h>
#include <projectexplorer/target.h>

#include <cmakelang/cmakedoc.h>
#include <cmakelang/cmakedocument.h>

#include <rstlang/rstdocument.h>
#include <rstlang/rstmarkdown.h>

#include <utils/algorithm.h>
#include <utils/environment.h>
#include <utils/persistentsettings.h>
#include <utils/qtcassert.h>

#include <nanotrace/nanotrace.h>

#include <QCache>
#include <QCryptographicHash>
#include <QDateTime>
#include <QMutex>
#include <QStandardPaths>

#include <unordered_map>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <winioctl.h>

// taken from qtbase/src/corelib/io/qfilesystemengine_win.cpp
#if !defined(REPARSE_DATA_BUFFER_HEADER_SIZE)
typedef struct _REPARSE_DATA_BUFFER {
    ULONG  ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    union {
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            ULONG  Flags;
            WCHAR  PathBuffer[1];
        } SymbolicLinkReparseBuffer;
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            WCHAR  PathBuffer[1];
        } MountPointReparseBuffer;
        struct {
            UCHAR  DataBuffer[1];
        } GenericReparseBuffer;
    };
} REPARSE_DATA_BUFFER, *PREPARSE_DATA_BUFFER;
#  define REPARSE_DATA_BUFFER_HEADER_SIZE  FIELD_OFFSET(REPARSE_DATA_BUFFER, GenericReparseBuffer)
#endif // !defined(REPARSE_DATA_BUFFER_HEADER_SIZE)

#ifndef FSCTL_SET_REPARSE_POINT
#define FSCTL_SET_REPARSE_POINT CTL_CODE(FILE_DEVICE_FILE_SYSTEM,41,METHOD_BUFFERED,FILE_ANY_ACCESS)
#endif
#endif

using namespace Core;
using namespace ProjectExplorer;
using namespace Utils;

namespace CMakeProjectManager {

#ifdef Q_OS_WIN
static Q_LOGGING_CATEGORY(cmakeToolManagerLog, "qtc.cmake.toolmanager", QtWarningMsg);
#endif

class CMakeToolManagerPrivate
{
public:
    std::unordered_map<FilePath, std::unique_ptr<CMakeTool>> m_toolsForPath;
    std::unordered_map<FilePath, CMakeTool *> m_lookupCache;
    QHash<Id, FilePath> m_legacyExecutables;
    FilePath m_junctionsDir;
    int m_junctionsHashLength = 32;

    CMakeToolManagerPrivate();
};

static CMakeToolManagerPrivate *d = nullptr;
static CMakeToolManager *m_instance = nullptr;

CMakeToolManager *CMakeToolManager::instance()
{
    return m_instance;
}

CMakeToolManager::CMakeToolManager()
{
    qRegisterMetaType<QString *>();

    d = new CMakeToolManagerPrivate;
    const auto deviceChanged = [] { d->m_lookupCache.clear(); };
    connect(DeviceManager::instance(), &DeviceManager::deviceUpdated, this, deviceChanged);
    connect(DeviceManager::instance(), &DeviceManager::deviceRemoved, this, deviceChanged);
}

CMakeToolManager::~CMakeToolManager()
{
    delete d;
}

CMakeKeywords CMakeToolManager::defaultProjectOrDefaultCMakeKeyWords()
{
    if (auto bs = activeBuildSystemForCurrentProject()) {
        CMakeKeywords keywords = CMakeKitAspect::cmakeKeywords(bs->kit());
        if (!keywords.variables.isEmpty())
            return keywords;
    }

    if (auto tool = CMakeToolManager::defaultCMakeTool())
        return tool->keywords();

    return {};
}

// The CMake whose keywords an editor shows: the one the current project is
// configured with, or the default one.
static CMakeTool *keywordTool()
{
    CMakeTool *tool = nullptr;
    if (auto bs = activeBuildSystemForCurrentProject())
        tool = CMakeKitAspect::cmakeTool(bs->kit());
    if (!tool)
        tool = CMakeToolManager::defaultCMakeTool();
    return tool;
}

void CMakeToolManager::readKeywords()
{
    CMakeTool *tool = keywordTool();
    if (!tool)
        return;

    tool->readKeywords().then(m_instance, [] { emit m_instance->keywordsRead(); });
}

std::optional<CMakeKeywords> CMakeToolManager::keywordsIfRead()
{
    if (CMakeTool *tool = keywordTool())
        return tool->keywordsIfRead();

    return {};
}

CMakeTool *CMakeToolManager::defaultCMakeTool()
{
    const IDevice::ConstPtr device = DeviceManager::defaultDesktopDevice();
    if (!device)
        return nullptr;
    return cmakeToolForPath(device->deviceToolPath(Constants::CMAKE_TOOL_ID));
}

CMakeTool *CMakeToolManager::cmakeToolForPath(const FilePath &executable)
{
    if (executable.isEmpty())
        return nullptr;

    if (const auto it = d->m_lookupCache.find(executable); it != d->m_lookupCache.end())
        return it->second;

    const FilePath canonical = CMakeTool::cmakeExecutable(executable);
    CMakeTool *tool = nullptr;
    if (const auto it = d->m_toolsForPath.find(executable); it != d->m_toolsForPath.end()) {
        tool = it->second.get();
    } else if (canonical.isExecutableFile()) {
        auto newTool = std::make_unique<CMakeTool>(DetectionSource::FromSystem,
                                                   CMakeTool::createId());
        newTool->setFilePath(executable);
        newTool->setDisplayName(executable.toUserOutput());
        tool = d->m_toolsForPath.emplace(executable, std::move(newTool)).first->second.get();
        if (!tool->qchFilePath().isEmpty())
            updateDocumentation();
    }
    // A failed lookup on a remote device is cached too, as it costs round-trips.
    if (tool || !executable.isLocal())
        d->m_lookupCache.emplace(executable, tool);
    return tool;
}

FilePath CMakeToolManager::executableForId(const Id id)
{
    return d->m_legacyExecutables.value(id);
}

// Up to Qt Creator 20 a global list of CMake tools was kept in cmaketools.xml, and kits
// referred to its entries by id. Kits are upgraded to hold the executable itself, and the
// tool the user had picked as the default one becomes the one of the desktop device.
Id Internal::readLegacyCMakeTools(const FilePath &settingsFile,
                                  FilePath *firstLocal,
                                  bool fromInstaller)
{
    PersistentSettingsReader reader;
    if (!reader.load(settingsFile))
        return {};
    const Store data = reader.restoreValues();
    const Id defaultId = Id::fromSetting(data.value("CMakeTools.Default"));
    const int count = data.value("CMakeTools.Count", 0).toInt();
    for (int i = 0; i < count; ++i) {
        const Store toolData = storeFromVariant(data.value(numberedKey("CMakeTools.", i)));
        const Id id = Id::fromSetting(toolData.value("Id"));
        // Not canonical: that would reach out to devices that are not connected yet.
        FilePath executable = FilePath::fromSettings(toolData.value("Binary"));
        // The device holds the executable, not a bundle, so that kits can follow it.
        if (executable.isLocal() && executable.isDir() && executable.fileName().endsWith(".app"))
            executable = executable / "Contents/bin/cmake";
        if (!id.isValid() || executable.isEmpty())
            continue;
        const bool autoDetected = fromInstaller || toolData.value("AutoDetected", false).toBool();
        if (autoDetected && executable.isLocal() && !executable.isExecutableFile())
            continue; // Gone: kits that used it follow their build device.
        d->m_legacyExecutables.insert(id, executable);
        if (firstLocal && firstLocal->isEmpty() && executable.isLocal())
            *firstLocal = executable;
    }
    return defaultId;
}

bool Internal::migrateLegacyDefault(const FilePath &installerFile,
                                    const FilePath &userFile,
                                    IDevice &device,
                                    bool alreadyMigrated,
                                    bool retrying)
{
    FilePath userFirst;
    FilePath installerFirst;
    const Id user = readLegacyCMakeTools(userFile, &userFirst);
    // Last, so that the SDK wins for an id both files list, as before Qt Creator 21.
    const Id installer = readLegacyCMakeTools(installerFile, &installerFirst, true);
    if (alreadyMigrated)
        return false;

    // The installer file written by sdktool has no default, the first local tool stood in.
    FilePath executable = CMakeToolManager::executableForId(user.isValid() ? user : installer);
    if (executable.isEmpty()) {
        if (!device.deviceToolPath(Constants::CMAKE_TOOL_ID).isEmpty())
            return false;
        executable = installerFirst.isEmpty() ? userFirst : installerFirst;
    }
    // Gone since it was saved: keep what the device has, and try again at a later start.
    if (executable.isEmpty() || !executable.isLocal() || !executable.isExecutableFile())
        return false;
    if (retrying && !device.deviceToolPath(Constants::CMAKE_TOOL_ID).isEmpty())
        return false; // The device has been set up since, that choice wins.
    device.setDeviceToolPath(Constants::CMAKE_TOOL_ID, executable);
    return true;
}

void CMakeToolManager::migrateLegacyTools()
{
    NANOTRACE_SCOPE("CMakeProjectManager", "CMakeToolManager::migrateLegacyTools");

    const Key migratedKey = "CMakeProjectManager/DeviceToolsMigrated";
    const Key triedKey = "CMakeProjectManager/DeviceToolsMigrationTried";
    const QString fileName = "cmaketools.xml";

    const IDevice::ConstPtr defaultDevice = DeviceManager::defaultDesktopDevice();
    QTC_ASSERT(defaultDevice, return);
    const IDevice::Ptr device = DeviceManager::find(defaultDevice->id());
    QTC_ASSERT(device, return);

    QtcSettings *settings = ICore::settings();
    const bool migrated = settings->value(migratedKey, false).toBool();
    if (Internal::migrateLegacyDefault(ICore::installerResourcePath(fileName),
                                       ICore::userResourcePath(fileName),
                                       *device,
                                       migrated,
                                       settings->value(triedKey, false).toBool())) {
        settings->setValue(migratedKey, true);
    } else if (!migrated) {
        settings->setValue(triedKey, true);
    }
}

void CMakeToolManager::updateDocumentation()
{
    FilePaths docs;
    for (const auto &[executable, tool] : d->m_toolsForPath) {
        if (!tool->qchFilePath().isEmpty())
            docs.append(tool->qchFilePath());
    }
    Core::HelpManager::registerDocumentation(docs);
}

static void createJunction(const FilePath &from, const FilePath &to)
{
#ifdef Q_OS_WIN
    to.createDir();
    const QString toString = to.path();

    HANDLE handle = ::CreateFile((wchar_t *) toString.utf16(),
                                 GENERIC_WRITE,
                                 0,
                                 nullptr,
                                 OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                 nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        qCDebug(cmakeToolManagerLog())
            << "Failed to open" << toString << "to create a junction." << ::GetLastError();
        return;
    }

    QString fromString("\\??\\");
    fromString.append(from.absoluteFilePath().nativePath());

    auto fromStringLength = uint16_t(fromString.length() * sizeof(wchar_t));
    auto toStringLength = uint16_t(toString.length() * sizeof(wchar_t));
    auto reparseDataLength = fromStringLength + toStringLength + 12;

    std::vector<char> buf(reparseDataLength + REPARSE_DATA_BUFFER_HEADER_SIZE, 0);
    REPARSE_DATA_BUFFER &reparse = *reinterpret_cast<REPARSE_DATA_BUFFER *>(buf.data());

    reparse.ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    reparse.ReparseDataLength = reparseDataLength;

    reparse.MountPointReparseBuffer.SubstituteNameOffset = 0;
    reparse.MountPointReparseBuffer.SubstituteNameLength = fromStringLength;
    fromString.toWCharArray(reparse.MountPointReparseBuffer.PathBuffer);

    reparse.MountPointReparseBuffer.PrintNameOffset = fromStringLength + sizeof(UNICODE_NULL);
    reparse.MountPointReparseBuffer.PrintNameLength = toStringLength;
    toString.toWCharArray(reparse.MountPointReparseBuffer.PathBuffer + fromString.length() + 1);

    DWORD retsize = 0;
    if (!::DeviceIoControl(handle,
                           FSCTL_SET_REPARSE_POINT,
                           &reparse,
                           uint16_t(buf.size()),
                           nullptr,
                           0,
                           &retsize,
                           nullptr)) {
        qCDebug(cmakeToolManagerLog()) << "Failed to create junction from" << fromString << "to"
                                       << toString << "GetLastError:" << ::GetLastError();
    }
    ::CloseHandle(handle);
#else
    Q_UNUSED(from)
    Q_UNUSED(to)
#endif
}

// What a file of the Help of CMake documents, which is what it is named
// after.
static CMakeLang::Documentation::Kind kindOfHelpFile(const FilePath &file)
{
    const QString directory = file.parentDir().fileName();
    if (directory == "command")
        return CMakeLang::Documentation::Command;
    if (directory == "variable")
        return CMakeLang::Documentation::Variable;
    if (directory == "envvar")
        return CMakeLang::Documentation::EnvironmentVariable;
    if (directory == "module")
        return CMakeLang::Documentation::Module;
    if (directory == "policy")
        return CMakeLang::Documentation::Policy;
    if (directory.startsWith("prop_"))
        return CMakeLang::Documentation::Property;
    return CMakeLang::Documentation::Unknown;
}

// The Help of CMake is written over several files: one names another with an
// include, and the documentation of a module stands in the module itself.
static RstLang::ParseOptions parseOptions(const FilePath &directory)
{
    RstLang::ParseOptions options;
    options.includeDirectives << "cmake-module";
    options.resolveInclude = [directory](const QString &type,
                                         const QString &path) -> std::optional<QString> {
        const Result<QByteArray> contents = directory.resolvePath(path).fileContents();
        if (!contents)
            return {};

        const QString source = QString::fromUtf8(*contents);
        if (type != "cmake-module")
            return source;

        // What a module documents it documents in a ".rst:" comment of its
        // own.
        QStringList blocks;
        for (const CMakeLang::DocComment &comment : CMakeLang::documentationComments(source))
            blocks.append(comment.text);
        return blocks.join('\n');
    };
    return options;
}

static QList<CMakeLang::Documentation> readDocumentation(const FilePath &file)
{
    const Result<QByteArray> contents = file.fileContents();
    if (!contents)
        return {};

    const QString source = QString::fromUtf8(*contents);

    // Everything that is not written in reStructuredText already is a CMake
    // file, and one of those carries the documentation of what it provides
    // in its own comments.
    if (file.suffix() != "rst")
        return CMakeLang::documentation(CMakeLang::Document::fromSource(source));

    const RstLang::DocumentPtr rst
        = RstLang::Document::fromSource(source, parseOptions(file.parentDir()));

    // The file is named after what it documents, and spells out what else it
    // has to say about the commands of a module.
    QList<CMakeLang::Documentation> result
        = {CMakeLang::documentationFor(rst, file.completeBaseName(), kindOfHelpFile(file))};
    result.append(CMakeLang::documentation(rst));
    return result;
}

CMakeLang::Documentation CMakeToolManager::documentation(const QString &name,
                                                         const FilePath &file)
{
    if (file.isEmpty())
        return {};

    // What a file was read to say, and when it said it.  A file of a
    // project is written while it is being edited, and what it said then is
    // not what it says now.
    class Read
    {
    public:
        QDateTime lastModified;
        QList<CMakeLang::Documentation> documentation;
    };

    // One of these holds the parsed source of the file it was read from, so
    // only the files that are being asked about are kept.
    static QCache<FilePath, Read> cache(32);
    static QMutex mutex;

    const QDateTime lastModified = file.lastModified();

    std::optional<QList<CMakeLang::Documentation>> documentation;
    {
        QMutexLocker locker(&mutex);
        const Read *read = cache.object(file);
        if (read && read->lastModified == lastModified)
            documentation = read->documentation;
    }

    // Reading the file and parsing what it says is what this costs, and no
    // other reader waits for it.
    if (!documentation) {
        documentation = readDocumentation(file);
        QMutexLocker locker(&mutex);
        cache.insert(file, new Read{lastModified, *documentation});
    }

    for (const CMakeLang::Documentation &candidate : *documentation) {
        if (candidate.isNamed(name))
            return candidate;
    }

    // A file that says nothing about the name still documents what it is
    // there for.
    return documentation->isEmpty() ? CMakeLang::Documentation() : documentation->first();
}

QString CMakeToolManager::toolTip(const QString &name, const FilePath &file)
{
    return CMakeToolManager::documentation(name, file).brief();
}

FilePath CMakeToolManager::mappedFilePath(Project *project, const FilePath &path)
{
    if (!HostOsInfo::isWindowsHost())
        return path;

    if (!path.isLocal())
        return path;

    auto environment = Environment::systemEnvironment();
    if (project)
        project->additionalEnvironment().modifyEnvironment(environment, globalMacroExpander());
    const bool enableJunctions
        = QVariant(environment.value_or(
                       "QTC_CMAKE_USE_JUNCTIONS",
                       Internal::cmakeSettingsForProject(project).useJunctionsForSourceAndBuildDirectories() ? "1"
                                                                                              : "0"))
              .toBool();

    if (!enableJunctions)
        return path;

    if (!d->m_junctionsDir.isDir())
        return path;

    const auto hashPath = QString::fromUtf8(
        QCryptographicHash::hash(path.path().toUtf8(), QCryptographicHash::Md5).toHex(0));
    const auto fullHashPath = d->m_junctionsDir.pathAppended(
        hashPath.left(d->m_junctionsHashLength));

    if (!fullHashPath.exists())
        createJunction(path, fullHashPath);

    return fullHashPath.exists() ? fullHashPath : path;
}

void Internal::setupCMakeToolManager(QObject *guard)
{
    m_instance = new CMakeToolManager;
    m_instance->setParent(guard);
}

CMakeToolManagerPrivate::CMakeToolManagerPrivate()
{
    if (HostOsInfo::isWindowsHost()) {
        QStringList locations = QStandardPaths::standardLocations(
            QStandardPaths::GenericConfigLocation);
        Utils::sort(locations, [](const QString &lhs, const QString &rhs) {
            return lhs.size() < rhs.size();
        });
        m_junctionsDir = FilePath::fromString(locations.first()).pathAppended("QtCreator/Links");

        auto project = ProjectManager::startupProject();
        auto environment = Environment::systemEnvironment();
        if (project)
            project->additionalEnvironment().modifyEnvironment(environment, globalMacroExpander());

        const QString junctionsDir = environment.value("QTC_CMAKE_JUNCTIONS_DIR");
        if (!junctionsDir.isEmpty())
            m_junctionsDir = FilePath::fromUserInput(junctionsDir);

        if (environment.hasKey("QTC_CMAKE_JUNCTIONS_HASH_LENGTH")) {
            bool ok = false;
            const int hashLength = environment.value("QTC_CMAKE_JUNCTIONS_HASH_LENGTH").toInt(&ok);
            if (ok && hashLength >= 4 && hashLength < 32)
                m_junctionsHashLength = hashLength;
        }
        if (!m_junctionsDir.exists())
            m_junctionsDir.createDir();
    }
}

} // CMakeProjectManager
