// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#ifdef WITH_TESTS
class QObject;
#endif

#include <utils/filepath.h>
#include <utils/result.h>

#include <QString>
#include <QStringList>

#include <QUrl>

#include <functional>
#include <optional>

namespace Utils {
class Environment;
class Process;
}

namespace HarmonyOs::Internal::Sdk {

// hdc writes a log file for every single invocation into the temporary directory, and the
// device detection runs it every few seconds, so aim it at the one that goes away with us.
Utils::Environment hdcEnvironment();

// The hdc server inherits the working directory of the hdc that starts it, outlives Qt
// Creator, and now and then writes its log into a file with a garbage name there.
Utils::FilePath hdcWorkingDirectory();
void setupHdcProcess(Utils::Process &process);

// The "OpenHarmony native" folder (contains "llvm" and "sysroot"), which the ohos-clang
// mkspec expects in the NATIVE_OHOS_SDK environment variable. Derived from the SDK root
// the user configures (a DevEco Studio or command-line-tools installation).
Utils::FilePath nativeSdkPath(const Utils::FilePath &sdkRoot);

// The clang / clang++ compiler shipped in the native SDK.
Utils::FilePath clangCompiler(const Utils::FilePath &sdkRoot, bool cxx);

// The lldb debugger shipped in the native SDK.
Utils::FilePath lldbCommand(const Utils::FilePath &sdkRoot);

// The hdc device connector shipped in the SDK toolchains.
Utils::FilePath hdcCommand(const Utils::FilePath &sdkRoot);

Utils::FilePath hapSignToolJar(const Utils::FilePath &sdkRoot);

Utils::FilePath binarySignTool(const Utils::FilePath &sdkRoot);

// The version of the configured SDK, spelled as build-profile.json5 wants it.
QString sdkVersion(const Utils::FilePath &sdkRoot);

QString compatibleSdkVersion(const QString &version, const QString &apiLevel);

// The permissions a device only grants when the provisioning profile allows them.
QStringList restrictedPermissions(const Utils::FilePath &sdkRoot);

// The tool that packs a directory into an .hnp native package.
Utils::FilePath hnpcliCommand(const Utils::FilePath &sdkRoot);

// The aarch64 lldb-server to ship in a package, so that a debugged application can
// start it in its own context.
Utils::FilePath lldbServerForDevice(const Utils::FilePath &sdkRoot);

// The aarch64 lldb-server the device itself starts beside an application under debug, which
// a user build of the system allows no other server for. Empty when the SDK has none.
Utils::FilePath platformDebugServer(const Utils::FilePath &sdkRoot);

// The sysroot of the native SDK.
Utils::FilePath sysrootPath(const Utils::FilePath &sdkRoot);

Utils::FilePath deviceToolchainPath();

// A compiler, a CMake and a sysroot laid out as one installation, taken from a
// device-hosted SDK, for Qt Creator to carry in its own package and build with once it
// runs on a device. Assembled in the given directory, and again when the SDK it came from
// changes. Returns an error describing what the given SDK does not have, or that
// isCanceled said to stop.
Utils::Result<Utils::FilePath> deviceToolchainPackage(
    const Utils::FilePath &deviceSdkRoot,
    const Utils::FilePath &tree,
    const std::function<bool()> &isCanceled = {});

// The library that holds an application at startup, built for the device from the source
// shipped beside Qt Creator. It is built once and kept beside the settings, because the
// kits name it as something to link against and every build resolves that same path.
// Returns an empty path when the SDK does not have what it takes to build it.
Utils::FilePath waitLibrary(const Utils::FilePath &sdkRoot);
Utils::FilePath waitLibraryUnlessFailed(const Utils::FilePath &sdkRoot);

// The library that stands in for the application in a package that is installed once and
// then runs whatever the channel offers it. Built for the device from the sources shipped
// beside Qt Creator, and kept beside the settings like the one above.
// Returns an empty path when the SDK does not have what it takes to build it.
Utils::FilePath runnerLibrary(const Utils::FilePath &sdkRoot);

// The library that stands in for Qt's platform plugin in that package, and maps the one of
// the Qt the channel handed over. Built and kept like the one above.
Utils::FilePath shimLibrary(const Utils::FilePath &sdkRoot);

// The CMake toolchain file that Qt's qt.toolchain.cmake chain-loads for HarmonyOS.
Utils::FilePath cmakeToolchainFile(const Utils::FilePath &sdkRoot);

// Directory holding the hvigorw launcher, to be prepended to PATH for deployment.
Utils::FilePath hvigorBinPath(const Utils::FilePath &sdkRoot);

// The hvigorw launcher itself, which harmonydeployqt runs via QT_HARMONYOS_HVIGOR.
Utils::FilePath hvigorCommand(const Utils::FilePath &sdkRoot);

// A configured SDK root is valid when the native SDK and its clang compiler exist.
bool isValidSdk(const Utils::FilePath &sdkRoot);

// Sets NATIVE_OHOS_SDK, DEVECO_SDK_HOME and QT_HARMONYOS_HVIGOR, and prepends
// hvigor and node to PATH.
void addToEnvironment(const Utils::FilePath &sdkRoot, Utils::Environment &env);

// Best-effort location of an installed DevEco Studio SDK (Windows and macOS only).
// Returns an empty path if none is found.
Utils::FilePath detectDevEcoSdk();

// The archive of the public OpenHarmony SDK published for this host, and the name of the
// directory inside it that holds this host's components. The archive is a tarball of one
// such directory per host, each holding one zip per component.
struct PublicSdk
{
    QUrl url;
    QString hostDirectory;
};

// Empty when the SDK is not published for this host.
PublicSdk publicSdk();

// The components of the public SDK that Qt Creator reads: "native" holds the compiler,
// the sysroot and the CMake toolchain file, "toolchains" holds hdc and the signing tools.
QStringList publicSdkComponents();

// A Qt repository is an "Updates.xml" plus one directory of archives per package in it,
// and reading that takes no installer binary. It is how a Qt Creator without the
// maintenance tool, i.e. one running on a device, can still get a Qt.
struct QtPackage
{
    QString name;
    QString displayName;
    // The repository's own version of the package, e.g. "6.12.0-0-202607072102". It is
    // also the prefix every archive file name carries in the repository.
    QString version;
    QStringList archives;
    // The size of all archives, and of what they unpack to. 0 when the repository does not
    // say.
    qint64 downloadSize = 0;
    qint64 installedSize = 0;

    // The Qt version the package holds, which is what its directory is named after.
    QString qtVersion() const;
    // The last component of the name, which is the directory the package unpacks into,
    // e.g. "harmonyos_arm64_v8a".
    QString target() const;
};

// The packages of an "Updates.xml" that hold a Qt for HarmonyOS, newest first.
QList<QtPackage> harmonyOsQtPackages(const QByteArray &updatesXml);

// Whether a disk with bytesAvailable free can take package, when installedBytes of it are
// in place already and get unpacked over. An unknown size or free space does not stop an
// installation.
Utils::Result<> checkDiskSpace(const QtPackage &package, qint64 bytesAvailable,
                               qint64 installedBytes = 0);

// The size of the files in directory and below it.
Utils::Result<qint64> directorySize(const Utils::FilePath &directory);

// The repository that the documentation of a Qt from qtRepository is published in, or an
// empty URL if qtRepository is not laid out like the Qt online repository.
QUrl documentationRepository(const QUrl &qtRepository, const QtPackage &qt);
// The documentation package of qt, reduced to the archives of the modules that QML code
// uses, from the "Updates.xml" of its documentationRepository().
std::optional<QtPackage> qmlDocumentationPackage(const QByteArray &updatesXml,
                                                 const QtPackage &qt);

QUrl updatesXmlUrl(const QUrl &repository);
QUrl archiveUrl(const QUrl &repository, const QtPackage &package, const QString &archive);

#ifdef WITH_TESTS
QObject *createHarmonyOsSdkTest();
#endif

} // namespace HarmonyOs::Internal::Sdk
