// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "harmonyossdk.h"
#include "harmonyosconstants.h"
#include "harmonyostr.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QScopeGuard>
#include <QSysInfo>
#include <QtNumeric>
#include <QVersionNumber>
#include <QXmlStreamReader>

#ifdef WITH_TESTS
#include <QTest>
#endif

#include <coreplugin/icore.h>

#include <utils/algorithm.h>
#include <utils/elfreader.h>
#include <utils/environment.h>
#include <utils/fileutils.h>
#include <utils/hostosinfo.h>
#include <utils/qtcprocess.h>
#include <utils/temporarydirectory.h>

#include <limits>

using namespace Utils;

namespace HarmonyOs::Internal::Sdk {

Environment hdcEnvironment()
{
    Environment env = Environment::systemEnvironment();
    env.set("TMPDIR", TemporaryDirectory::masterDirectoryPath());
    return env;
}

FilePath hdcWorkingDirectory()
{
    return FilePath::fromString(TemporaryDirectory::masterDirectoryPath());
}

void setupHdcProcess(Process &process)
{
    process.setEnvironment(hdcEnvironment());
    process.setWorkingDirectory(hdcWorkingDirectory());
}

// Where the compiler and its utilities sit. The SDK keeps them in an "llvm" folder, the
// native package Qt Creator carries on the device has one flat "bin" instead.
static FilePath toolchainBinPath(const FilePath &native)
{
    const FilePath llvm = native.pathAppended("llvm/bin");
    return llvm.isDir() ? llvm : native.pathAppended("bin");
}

FilePath nativeSdkPath(const FilePath &sdkRoot)
{
    if (sdkRoot.isEmpty())
        return {};

    // Candidate locations of the "openharmony/native" folder, relative to the configured
    // SDK root. Covers a DevEco Studio installation ("<root>/sdk/..."), a command-line-tools
    // installation ("<root>/sdk/...") and pointing directly at the "sdk" or "native" folder.
    static const QStringList candidates = {
        "sdk/default/openharmony/native",
        "default/openharmony/native",
        "openharmony/native",
        "native",
        "",
    };

    for (const QString &candidate : candidates) {
        const FilePath native = candidate.isEmpty() ? sdkRoot : sdkRoot.pathAppended(candidate);
        if (native.pathAppended("sysroot").isDir() && toolchainBinPath(native).isDir())
            return native;
    }
    return {};
}

FilePath clangCompiler(const FilePath &sdkRoot, bool cxx)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const QString compiler = cxx ? QString("clang++") : QString("clang");
    return toolchainBinPath(native).pathAppended(compiler).withExecutableSuffix();
}

FilePath lldbCommand(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    return toolchainBinPath(native).pathAppended("lldb").withExecutableSuffix();
}

FilePath cmakeToolchainFile(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const FilePath toolchainFile = native.pathAppended("build/cmake/ohos.toolchain.cmake");
    return toolchainFile.exists() ? toolchainFile : FilePath();
}

FilePath hdcCommand(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    // hdc lives in the "toolchains" folder next to the "native" folder.
    const FilePath hdc = native.parentDir().pathAppended("toolchains/hdc").withExecutableSuffix();
    return hdc.exists() ? hdc : FilePath();
}

FilePath hapSignToolJar(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const FilePath jar = native.parentDir().pathAppended("toolchains/lib/hap-sign-tool.jar");
    return jar.exists() ? jar : FilePath();
}

FilePath binarySignTool(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const FilePath tool = native.parentDir().pathAppended("toolchains/lib/binary-sign-tool");
    return tool.exists() ? tool : FilePath();
}

QString compatibleSdkVersion(const QString &version, const QString &apiLevel)
{
    const QStringList parts = version.split('.');
    if (parts.size() < 3 || apiLevel.isEmpty())
        return {};
    const QString plain = parts.mid(0, 3).join('.');
    // The hvigor of an SDK whose major version is its API level rejects "26.0.0(26)".
    if (parts.at(0) == apiLevel)
        return plain;
    return QString("%1(%2)").arg(plain, apiLevel);
}

QString sdkVersion(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    // Any of the SDK components carries the version the SDK manager knows it by.
    const FilePath package = native.parentDir().pathAppended("js/oh-uni-package.json");
    const Result<QByteArray> contents = package.fileContents();
    if (!contents)
        return {};
    const QJsonObject json = QJsonDocument::fromJson(*contents).object();
    return compatibleSdkVersion(json.value("version").toString(),
                                json.value("apiVersion").toString());
}

QStringList restrictedPermissions(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const FilePath definitions
        = native.parentDir().pathAppended("toolchains/lib/PermissionDefinitions.json");
    const Result<QByteArray> contents = definitions.fileContents();
    if (!contents)
        return {};

    // Anything above "normal" is only granted when the provisioning profile allows it.
    QStringList result;
    const QJsonArray permissions
        = QJsonDocument::fromJson(*contents).object().value("definePermissions").toArray();
    for (const QJsonValue &permission : permissions) {
        const QJsonObject object = permission.toObject();
        if (object.value("availableLevel").toString() != "normal")
            result.append(object.value("name").toString());
    }
    return result;
}

FilePath hnpcliCommand(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const FilePath tool = native.parentDir().pathAppended("toolchains/hnpcli");
    return tool.exists() ? tool : FilePath();
}

FilePath lldbServerForDevice(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    // The device-side server sits with the target-specific runtime bits, whose directory
    // carries the clang version.
    const FilePath clang = native.pathAppended("llvm/lib/clang");
    for (const FilePath &version : clang.dirEntries(DirFilterFlag::Dirs | DirFilterFlag::NoDotAndDotDot)) {
        const FilePath server = version.pathAppended("bin/aarch64-linux-ohos/lldb-server");
        if (server.exists())
            return server;
    }
    return {};
}

FilePath platformDebugServer(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    // "default/openharmony/native" has the HarmonyOS additions beside it, in "default/hms".
    const FilePath server = native.parentDir().parentDir().pathAppended(
        "hms/native/lldb/aarch64-linux-ohos/lldb-server");
    return server.exists() ? server : FilePath();
}

FilePath deviceToolchainPath()
{
    return FilePath::fromString(Constants::HARMONYOS_NATIVE_PACKAGE_BIN).parentDir();
}

FilePath sysrootPath(const FilePath &sdkRoot)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (native.isEmpty())
        return {};
    const FilePath sysroot = native.pathAppended("sysroot");
    return sysroot.isDir() ? sysroot : FilePath();
}

static QByteArray waitLibraryStamp(const FilePath &compiler, const QStringList &arguments,
                                   const QByteArray &source)
{
    const QByteArray inputs = compiler.toFSPathString().toUtf8() + '\n'
                              + arguments.join('\n').toUtf8() + '\n' + source;
    return QCryptographicHash::hash(inputs, QCryptographicHash::Sha256).toHex();
}

static FilePath builtWaitLibrary()
{
    return Core::ICore::userResourcePath("harmonyos").pathAppended(Constants::HARMONYOS_WAIT_LIBRARY);
}

FilePath waitLibrary(const FilePath &sdkRoot)
{
    const FilePath source = Core::ICore::resourcePath("harmonyos/qtcwait.cpp");
    const FilePath compiler = clangCompiler(sdkRoot, true);
    const FilePath sysroot = sysrootPath(sdkRoot);
    if (!source.exists() || compiler.isEmpty() || sysroot.isEmpty())
        return {};
    const Result<QByteArray> contents = source.fileContents();
    if (!contents)
        return {};

    const FilePath library = builtWaitLibrary();
    const QStringList arguments = {
        "--target=aarch64-linux-ohos",
        "--sysroot=" + sysroot.path(),
        "-fPIC",
        "-shared",
        "-O1",
        // The loader looks for the dependency under this name; without it the linker
        // would record the path the application happened to be linked against.
        "-Wl,-soname," + library.fileName(),
        QString("-DQTC_GATE_PORT=%1").arg(Constants::HARMONYOS_GATE_PORT),
        QString("-DQTC_SERVER_PORT=%1").arg(Constants::HARMONYOS_DEBUG_PORT),
        QString("-DQTC_SERVER_PATH=\"%1\"").arg(Constants::HARMONYOS_DEBUG_SERVER_PATH),
        QString("-DQTC_PACKAGED_SERVER_PATH=\"%1/%2\"")
            .arg(Constants::HARMONYOS_PACKAGE_LIBRARIES, Constants::HARMONYOS_PACKAGED_DEBUG_SERVER),
        source.path()};

    const FilePath stamp = library.stringAppended(".stamp");
    const QByteArray state = waitLibraryStamp(compiler, arguments, *contents);
    if (library.exists()) {
        if (const Result<QByteArray> current = stamp.fileContents(); current && *current == state)
            return library;
    }
    if (const Result<> created = library.parentDir().ensureWritableDir(); !created)
        return {};

    const FilePath built = library.stringAppended(".new");
    built.removeFile();
    Process compile;
    compile.setCommand({compiler, arguments + QStringList{"-o", built.path()}});
    compile.runBlocking();
    if (!built.exists())
        return library.exists() ? library : FilePath();
    stamp.removeFile();
    const FilePath previous = library.stringAppended(".old");
    previous.removeFile();
    if (library.exists() && !library.renameFile(previous))
        return library;
    if (!built.renameFile(library)) {
        previous.renameFile(library);
        return library.exists() ? library : FilePath();
    }
    previous.removeFile();
    if (!stamp.writeFileContents(state))
        stamp.removeFile();
    return library;
}

FilePath waitLibraryUnlessFailed(const FilePath &sdkRoot)
{
    static FilePaths failedSdkRoots;
    if (failedSdkRoots.contains(sdkRoot) && !builtWaitLibrary().exists())
        return {};
    const FilePath library = waitLibrary(sdkRoot);
    failedSdkRoots.removeAll(sdkRoot);
    if (library.isEmpty())
        failedSdkRoots.append(sdkRoot);
    return library;
}

// A library of the runner package, built from the sources shipped beside Qt Creator. Every
// one of them includes the headers there, so a change to any of those rebuilds it.
static FilePath runnerPackageLibrary(const FilePath &sdkRoot, const QString &fileName,
                                     const QStringList &sources, const QStringList &libraries)
{
    const FilePath directory = Core::ICore::resourcePath("harmonyos");
    const FilePath compiler = clangCompiler(sdkRoot, true);
    const FilePath sysroot = sysrootPath(sdkRoot);
    if (compiler.isEmpty() || sysroot.isEmpty())
        return {};
    FilePaths inputs = directory.dirEntries(FileFilter({"qtc*.h"}, DirFilterFlag::Files));
    for (const QString &source : sources) {
        const FilePath file = directory.pathAppended(source);
        if (!file.exists())
            return {};
        inputs.append(file);
    }

    const FilePath library = Core::ICore::userResourcePath("harmonyos").pathAppended(fileName);
    QDateTime newest;
    for (const FilePath &input : std::as_const(inputs))
        newest = std::max(newest, input.lastModified());
    if (library.exists() && library.lastModified() > newest)
        return library;
    if (const Result<> created = library.parentDir().ensureWritableDir(); !created)
        return {};

    QStringList arguments
        = {"--target=aarch64-linux-ohos",
           "--sysroot=" + sysroot.path(),
           "-fPIC", "-shared", "-O1", "-std=c++17",
           // The template loads both by these names.
           "-Wl,-soname," + fileName,
           "-I" + directory.path(),
           QString("-DQTC_CHANNEL_PORT=%1").arg(Constants::HARMONYOS_CHANNEL_PORT),
           QString("-DQTC_SERVER_PORT=%1").arg(Constants::HARMONYOS_DEBUG_PORT),
           QString("-DQTC_SERVER_PATH=\"%1\"").arg(Constants::HARMONYOS_DEBUG_SERVER_PATH)};
    for (const QString &source : sources)
        arguments.append(directory.pathAppended(source).path());
    arguments << libraries << "-o" << library.path();
    Process compile;
    compile.setCommand({compiler, arguments});
    compile.runBlocking();
    return library.exists() ? library : FilePath();
}

FilePath runnerLibrary(const FilePath &sdkRoot)
{
    return runnerPackageLibrary(sdkRoot, Constants::HARMONYOS_RUNNER_LIBRARY,
                                {"qtcrunner.cpp"}, {"-ldl"});
}

FilePath shimLibrary(const FilePath &sdkRoot)
{
    return runnerPackageLibrary(sdkRoot, Constants::HARMONYOS_SHIM_LIBRARY,
                                {"qtcshim.cpp", "qtcload.cpp"}, {"-lace_napi.z", "-ldl"});
}

// The single directory under "llvm/lib/clang", whose name is the compiler's version and
// part of the layout a clang installation is found by.
static QString clangVersion(const FilePath &native)
{
    const FilePaths versions = native.pathAppended("llvm/lib/clang")
                                   .dirEntries(DirFilterFlag::Dirs
                                               | DirFilterFlag::NoDotAndDotDot);
    return versions.isEmpty() ? QString() : versions.first().fileName();
}

// The SDK's CMake keeps its modules in a directory named after its version.
static QString cmakeShareDirectory(const FilePath &native)
{
    const FilePaths shares = native.pathAppended("build-tools/cmake/share")
                                 .dirEntries(FileFilter({"cmake-*"},
                                                        DirFilterFlag::Dirs
                                                            | DirFilterFlag::NoDotAndDotDot));
    return shares.isEmpty() ? QString() : shares.first().fileName();
}

Result<FilePath> deviceToolchainPackage(const FilePath &deviceSdkRoot, const FilePath &tree,
                                        const std::function<bool()> &isCanceled)
{
    const FilePath native = nativeSdkPath(deviceSdkRoot);
    if (native.isEmpty()) {
        return ResultError(Tr::tr("\"%1\" does not hold an OpenHarmony native SDK.")
                               .arg(deviceSdkRoot.toUserOutput()));
    }
    const FilePath llvm = native.pathAppended("llvm");
    const FilePath clang = llvm.pathAppended("bin/clang");
    if (!clang.isFile())
        return ResultError(Tr::tr("\"%1\" is not in the SDK.").arg(clang.toUserOutput()));
    if (ElfReader(clang).readHeaders().elfmachine != Elf_EM_AARCH64) {
        return ResultError(Tr::tr("The compiler in \"%1\" does not run on a device. What "
                                  "belongs here is the SDK published as \"native-ohos-x64\", "
                                  "whose payload is for arm64 despite the name.")
                               .arg(deviceSdkRoot.toUserOutput()));
    }
    const QString version = clangVersion(native);
    const QString cmakeShare = cmakeShareDirectory(native);
    if (version.isEmpty() || cmakeShare.isEmpty()) {
        return ResultError(Tr::tr("\"%1\" has no compiler runtime or no CMake to take into "
                                  "the package.").arg(deviceSdkRoot.toUserOutput()));
    }

    // What the tree was laid out from, so that pointing at another SDK lays it out again.
    // The leading number is the revision of the layout itself.
    const FilePath stamp = tree.pathAppended("qtctools.stamp");
    const QByteArray state = "1 " + native.toFSPathString().toUtf8() + " "
        + native.pathAppended("oh-uni-package.json").fileContents().value_or(QByteArray());
    if (const Result<QByteArray> current = stamp.fileContents(); current && *current == state)
        return tree;

    if (const Result<> removed = tree.removeRecursively(); !removed)
        return ResultError(removed.error());

    const auto copy = [&isCanceled](const FilePath &from, const FilePath &to) -> Result<> {
        if (!from.exists())
            return ResultError(Tr::tr("\"%1\" is not in the SDK.").arg(from.toUserOutput()));
        if (const Result<> created = to.parentDir().ensureWritableDir(); !created)
            return created;
        if (!from.isDir())
            return from.copyFile(to);
        // File by file, so that a cancel is seen within the sysroot, too.
        const Result<FileUtils::CopyResult> copied = FileUtils::copyRecursively(
            from, to,
            [&isCanceled](const FilePath &source,
                          const FilePath &target) -> Result<FileUtils::CopyResult> {
                if (isCanceled && isCanceled())
                    return FileUtils::CopyResult::Canceled;
                if (const Result<> done = source.copyFile(target); !done)
                    return ResultError(done.error());
                return FileUtils::CopyResult::Done;
            });
        if (!copied)
            return ResultError(copied.error());
        if (*copied == FileUtils::CopyResult::Canceled)
            return ResultError(Tr::tr("Canceled."));
        return ResultOk;
    };

    const QString runtime = QString("lib/clang/%1/lib/aarch64-linux-ohos").arg(version);
    const QList<QPair<FilePath, FilePath>> contents = {
        // The driver picks its language from the name it was called by, and a native
        // package has one flat "bin", so both names are the same binary twice.
        {llvm.pathAppended("bin/clang"), tree.pathAppended("bin/clang")},
        {llvm.pathAppended("bin/clang"), tree.pathAppended("bin/clang++")},
        {llvm.pathAppended("bin/ld.lld"), tree.pathAppended("bin/ld.lld")},
        {llvm.pathAppended("bin/llvm-ar"), tree.pathAppended("bin/llvm-ar")},
        {llvm.pathAppended("bin/llvm-ranlib"), tree.pathAppended("bin/llvm-ranlib")},
        {llvm.pathAppended("bin/llvm-strip"), tree.pathAppended("bin/llvm-strip")},
        {native.pathAppended("build-tools/cmake/bin/cmake"), tree.pathAppended("bin/cmake")},
        {native.pathAppended("build-tools/cmake/bin/ninja"), tree.pathAppended("bin/ninja")},
        // ld.lld reads linker scripts with libxml2, and CMake and ninja were built against
        // the C++ library the SDK carries rather than the older one the device has.
        {llvm.pathAppended("lib/libxml2.so.16"), tree.pathAppended("lib/libxml2.so.16")},
        {llvm.pathAppended("lib/aarch64-linux-ohos/libc++_shared.so"),
         tree.pathAppended("lib/libc++_shared.so")},
        {llvm.pathAppended("include/libcxx-ohos"), tree.pathAppended("include/libcxx-ohos")},
        {llvm.pathAppended("lib/clang/" + version + "/include"),
         tree.pathAppended("lib/clang/" + version + "/include")},
        // Only the compiler runtime, not the sanitizers, which are 40 MB nobody asked for.
        {llvm.pathAppended(runtime + "/libclang_rt.builtins.a"),
         tree.pathAppended(runtime + "/libclang_rt.builtins.a")},
        {llvm.pathAppended(runtime + "/clang_rt.crtbegin.o"),
         tree.pathAppended(runtime + "/clang_rt.crtbegin.o")},
        {llvm.pathAppended(runtime + "/clang_rt.crtend.o"),
         tree.pathAppended(runtime + "/clang_rt.crtend.o")},
        {llvm.pathAppended("lib/aarch64-linux-ohos"),
         tree.pathAppended("lib/aarch64-linux-ohos")},
        {native.pathAppended("build-tools/cmake/share/" + cmakeShare),
         tree.pathAppended("share/" + cmakeShare)},
        {native.pathAppended("sysroot"), tree.pathAppended("sysroot")},
        {native.pathAppended("build/cmake/sdk_native_platforms.cmake"),
         tree.pathAppended("build/cmake/sdk_native_platforms.cmake")},
        {native.pathAppended("oh-uni-package.json"), tree.pathAppended("oh-uni-package.json")},
    };
    for (const QPair<FilePath, FilePath> &item : contents) {
        if (isCanceled && isCanceled())
            return ResultError(Tr::tr("Canceled."));
        if (const Result<> copied = copy(item.first, item.second); !copied)
            return ResultError(copied.error());
    }

    // The SDK's own toolchain file needs no adaptation beyond the two lines that assume the
    // "llvm" directory it normally sits next to: the rest it derives from where it is read
    // from, and a flat "bin" is all the difference.
    const FilePath toolchainFile = native.pathAppended("build/cmake/ohos.toolchain.cmake");
    const Result<QByteArray> chainload = toolchainFile.fileContents();
    if (!chainload)
        return ResultError(chainload.error());
    QByteArray adapted = *chainload;
    adapted.replace("\"${OHOS_SDK_NATIVE}/llvm/bin\"", "\"${OHOS_SDK_NATIVE}/bin\"");
    adapted.replace("\"${OHOS_SDK_NATIVE}/llvm\"", "\"${OHOS_SDK_NATIVE}\"");
    const FilePath adaptedFile = tree.pathAppended("build/cmake/ohos.toolchain.cmake");
    if (const Result<qint64> written = adaptedFile.writeFileContents(adapted); !written)
        return ResultError(written.error());

    // In the application's context the package's files belong to someone else, and only
    // what everyone may execute can be run at all.
    const QFile::Permissions executable = QFile::ReadOwner | QFile::WriteOwner
                                          | QFile::ExeOwner | QFile::ReadGroup
                                          | QFile::ExeGroup | QFile::ReadOther
                                          | QFile::ExeOther;
    for (const QString &directory : {QString("bin"), QString("lib")}) {
        const FilePaths files = tree.pathAppended(directory)
                                    .dirEntries(DirFilterFlag::Files);
        for (const FilePath &file : files) {
            if (const Result<> set = file.setPermissions(executable); !set)
                return ResultError(set.error());
        }
    }

    if (const Result<qint64> written = stamp.writeFileContents(state); !written)
        return ResultError(written.error());
    return tree;
}

FilePath hvigorBinPath(const FilePath &sdkRoot)
{
    if (sdkRoot.isEmpty())
        return {};

    // DevEco Studio keeps hvigor under "tools/hvigor/bin"; the standalone command-line-tools
    // package keeps the hvigorw launcher directly in "bin". Both sit next to the "sdk" folder,
    // which a configured root may point at directly.
    static const QStringList candidates = {"tools/hvigor/bin", "bin"};
    for (const FilePath &root : {sdkRoot, sdkRoot.parentDir()}) {
        for (const QString &candidate : candidates) {
            const FilePath binDir = root.pathAppended(candidate);
            if (binDir.pathAppended("hvigorw").withExecutableSuffix().exists()
                || binDir.pathAppended("hvigorw.bat").exists()) {
                return binDir;
            }
        }
    }
    return {};
}

FilePath hvigorCommand(const FilePath &sdkRoot)
{
    const FilePath bin = hvigorBinPath(sdkRoot);
    if (bin.isEmpty())
        return {};
    // harmonydeployqt runs the launcher directly, so hand it the platform variant.
    const FilePath launcher = HostOsInfo::isWindowsHost() ? bin.pathAppended("hvigorw.bat")
                                                          : bin.pathAppended("hvigorw");
    return launcher.exists() ? launcher : FilePath();
}

// Directory holding the bundled Node.js, which hvigor requires.
static FilePath nodeBinPath(const FilePath &sdkRoot)
{
    if (sdkRoot.isEmpty())
        return {};

    static const QStringList candidates = {"tools/node", "node"};
    for (const FilePath &root : {sdkRoot, sdkRoot.parentDir()}) {
        for (const QString &candidate : candidates) {
            const FilePath nodeDir = root.pathAppended(candidate);
            if (nodeDir.pathAppended("node").withExecutableSuffix().exists())
                return nodeDir;
        }
    }
    return {};
}

// Value for the DEVECO_SDK_HOME environment variable.
static FilePath devEcoSdkHome(const FilePath &sdkRoot)
{
    if (sdkRoot.isEmpty())
        return {};
    const FilePath sdk = sdkRoot.pathAppended("sdk");
    return sdk.isDir() ? sdk : sdkRoot;
}

bool isValidSdk(const FilePath &sdkRoot)
{
    const FilePath compiler = clangCompiler(sdkRoot, /*cxx=*/true);
    return !compiler.isEmpty() && compiler.exists();
}

void addToEnvironment(const FilePath &sdkRoot, Environment &env)
{
    const FilePath native = nativeSdkPath(sdkRoot);
    if (!native.isEmpty())
        env.set(Constants::NATIVE_OHOS_SDK_ENV_VAR, native.nativePath());

    const FilePath devEco = devEcoSdkHome(sdkRoot);
    if (!devEco.isEmpty())
        env.set(Constants::DEVECO_SDK_HOME_ENV_VAR, devEco.nativePath());

    const FilePath hvigor = hvigorBinPath(sdkRoot);
    if (!hvigor.isEmpty())
        env.prependOrSetPath(hvigor);

    // harmonydeployqt does not search PATH for hvigor; it needs this env var.
    const FilePath hvigorw = hvigorCommand(sdkRoot);
    if (!hvigorw.isEmpty())
        env.set(Constants::HVIGOR_ENV_VAR, hvigorw.nativePath());

    const FilePath node = nodeBinPath(sdkRoot);
    if (!node.isEmpty())
        env.prependOrSetPath(node);

    // hvigor starts whichever "java" comes first in PATH. Its packing tool cleans up by
    // deleting new File(""), which Java 24 and later take to be the working directory, i.e.
    // the whole generated project.
    const FilePath javaHome = FilePath::fromUserInput(env.value("JAVA_HOME"));
    if (!javaHome.isEmpty() && javaHome.pathAppended("bin/java").withExecutableSuffix().exists())
        env.prependOrSetPath(javaHome.pathAppended("bin"));
}

FilePath detectDevEcoSdk()
{
    FilePaths candidates;

    // An explicitly configured SDK home wins. It points at the "sdk" folder, so the
    // installation root that also holds the build tools is its parent.
    const QString envSdkHome = qtcEnvironmentVariable(Constants::DEVECO_SDK_HOME_ENV_VAR);
    if (!envSdkHome.isEmpty()) {
        const FilePath sdkHome = FilePath::fromUserInput(envSdkHome);
        candidates << sdkHome.parentDir() << sdkHome;
    }

    if (HostOsInfo::isWindowsHost()) {
        const QString localAppData = qtcEnvironmentVariable("LOCALAPPDATA");
        if (!localAppData.isEmpty()) {
            candidates << FilePath::fromUserInput(localAppData)
                              .pathAppended("Huawei/DevEco Studio");
        }
    } else if (HostOsInfo::isMacHost()) {
        candidates << FilePath::fromUserInput("/Applications/DevEco-Studio.app/Contents");
    }

    for (const FilePath &candidate : std::as_const(candidates)) {
        if (isValidSdk(candidate))
            return candidate;
    }
    return {};
}

PublicSdk publicSdk()
{
    // The Linux and the Windows tools travel in one archive, macOS has one per
    // architecture, and the payload of the Apple Silicon one is named after neither.
    QString archive;
    QString hostDirectory;
    if (HostOsInfo::isLinuxHost()) {
        archive = "ohos-sdk-windows_linux-public.tar.gz";
        hostDirectory = "linux";
    } else if (HostOsInfo::isWindowsHost()) {
        archive = "ohos-sdk-windows_linux-public.tar.gz";
        hostDirectory = "windows";
    } else if (HostOsInfo::isMacHost()) {
        archive = QSysInfo::currentCpuArchitecture() == "arm64"
                      ? QString("L2-SDK-MAC-M1-PUBLIC.tar.gz")
                      : QString("ohos-sdk-mac-public.tar.gz");
        hostDirectory = "darwin";
    } else {
        return {};
    }

    const QString url = QString("https://repo.huaweicloud.com/openharmony/os/%1-Release/%2")
                            .arg(Constants::PUBLIC_SDK_VERSION, archive);
    return {QUrl(url), hostDirectory};
}

QStringList publicSdkComponents()
{
    return {"native", "toolchains"};
}

// Qt repository

QString QtPackage::qtVersion() const
{
    const int dash = version.indexOf('-');
    return dash < 0 ? version : version.left(dash);
}

QString QtPackage::target() const
{
    return name.mid(name.lastIndexOf('.') + 1);
}

static QList<QtPackage> repositoryPackages(const QByteArray &updatesXml)
{
    QList<QtPackage> packages;
    QXmlStreamReader reader(updatesXml);
    while (!reader.atEnd()) {
        if (reader.readNext() != QXmlStreamReader::StartElement
            || reader.name() != QLatin1String("PackageUpdate")) {
            continue;
        }
        QtPackage package;
        while (reader.readNextStartElement()) {
            const QStringView element = reader.name();
            if (element == QLatin1String("UpdateFile")) {
                // What is not a size counts as an unknown one.
                const QXmlStreamAttributes attributes = reader.attributes();
                package.downloadSize
                    = qMax<qint64>(0, attributes.value("CompressedSize").toLongLong());
                package.installedSize
                    = qMax<qint64>(0, attributes.value("UncompressedSize").toLongLong());
            }
            // "Operations" holds elements of its own.
            const QString text = reader.readElementText(QXmlStreamReader::SkipChildElements);
            if (element == QLatin1String("Name"))
                package.name = text;
            else if (element == QLatin1String("DisplayName"))
                package.displayName = text;
            else if (element == QLatin1String("Version"))
                package.version = text;
            else if (element == QLatin1String("DownloadableArchives"))
                package.archives = Utils::transform(text.split(',', Qt::SkipEmptyParts),
                                                    [](const QString &a) { return a.trimmed(); });
        }
        packages.append(package);
    }
    return packages;
}

QList<QtPackage> harmonyOsQtPackages(const QByteArray &updatesXml)
{
    // A Qt is named "qt.qt6.<version>.<target>". The group package carries no archives,
    // and the addons and the debug information have names of more parts.
    QList<QtPackage> packages = Utils::filtered(repositoryPackages(updatesXml),
                                                [](const QtPackage &package) {
        return package.name.count('.') == 3 && package.target().startsWith("harmonyos")
               && !package.archives.isEmpty();
    });

    Utils::sort(packages, [](const QtPackage &lhs, const QtPackage &rhs) {
        const QVersionNumber left = QVersionNumber::fromString(lhs.qtVersion());
        const QVersionNumber right = QVersionNumber::fromString(rhs.qtVersion());
        if (left != right)
            return right < left;
        return rhs.version < lhs.version;
    });
    return packages;
}

Result<> checkDiskSpace(const QtPackage &package, qint64 bytesAvailable, qint64 installedBytes)
{
    // Each archive is removed once it is unpacked, but the repository gives the size of all
    // archives together only, so all of them count.
    qint64 needed = 0;
    if (qAddOverflow(package.installedSize, package.downloadSize, &needed))
        needed = std::numeric_limits<qint64>::max();
    else
        needed -= qBound<qint64>(0, installedBytes, package.installedSize);
    if (bytesAvailable < 0 || bytesAvailable >= needed)
        return ResultOk;
    const QLocale locale;
    return ResultError(Tr::tr("Installing Qt %1 needs %2 of free disk space, but only %3 is "
                              "free.")
                           .arg(package.qtVersion(), locale.formattedDataSize(needed),
                                locale.formattedDataSize(bytesAvailable)));
}

Result<qint64> directorySize(const FilePath &directory)
{
    qint64 size = 0;
    const Result<> iterated = directory.iterateDirectory(
        [&size](const FilePath &, const FilePathInfo &info) {
            size += info.fileSize;
            return IterationPolicy::Continue;
        },
        FileFilter({}, DirFilterFlag::Files | DirFilterFlag::Hidden,
                   DirIteratorFlag::Subdirectories));
    if (!iterated)
        return ResultError(iterated.error());
    return size;
}

QUrl documentationRepository(const QUrl &qtRepository, const QtPackage &qt)
{
    // The documentation does not depend on the target, so it is published once for all
    // of them, beside the sources: ".../all_os/qt/qt6_6120_unix_line_endings_src".
    const QString path = qtRepository.path();
    const int allOs = path.indexOf("/all_os/");
    if (allOs < 0)
        return {};
    QUrl repository = qtRepository;
    repository.setPath(path.left(allOs) + "/all_os/qt/qt6_" + qt.name.section('.', 2, 2)
                       + "_unix_line_endings_src");
    return repository;
}

std::optional<QtPackage> qmlDocumentationPackage(const QByteArray &updatesXml,
                                                 const QtPackage &qt)
{
    // Hovering QML shows the documentation of the QML types, which these modules hold.
    static const QStringList modules = {"qtqml", "qtqmlcore", "qtqmlmodels",
                                        "qtqmlworkerscript", "qtquick", "qtquickcontrols",
                                        "qtquickdialogs"};
    const QString name = qt.name.section('.', 0, 2) + ".doc";
    for (QtPackage package : repositoryPackages(updatesXml)) {
        if (package.name != name)
            continue;
        package.archives = Utils::filtered(package.archives, [](const QString &archive) {
            return modules.contains(archive.section("-documentation.", 0, 0));
        });
        if (package.archives.isEmpty())
            return {};
        return package;
    }
    return {};
}

static QUrl urlInRepository(const QUrl &repository, const QString &path)
{
    QUrl url = repository;
    QString base = repository.path();
    if (!base.endsWith('/'))
        base += '/';
    url.setPath(base + path);
    return url;
}

QUrl updatesXmlUrl(const QUrl &repository)
{
    return urlInRepository(repository, "Updates.xml");
}

QUrl archiveUrl(const QUrl &repository, const QtPackage &package, const QString &archive)
{
    // The installer's own layout: every archive of a package sits in a directory named
    // after it, under a name the package version is prepended to.
    return urlInRepository(repository, package.name + '/' + package.version + archive);
}

#ifdef WITH_TESTS

class HarmonyOsSdkTest final : public QObject
{
    Q_OBJECT

private slots:
    void testWaitLibraryStamp()
    {
        const FilePath compiler = FilePath::fromString("/sdk/bin/clang++");
        const QStringList arguments = {"-O1", "-DQTC_GATE_PORT=8124", "qtcwait.cpp"};
        const QByteArray stamp = waitLibraryStamp(compiler, arguments, "source");
        QCOMPARE(waitLibraryStamp(compiler, arguments, "source"), stamp);
        QVERIFY(waitLibraryStamp(compiler, arguments, "changed source") != stamp);
        QVERIFY(waitLibraryStamp(compiler, {"-O1", "-DQTC_GATE_PORT=8125", "qtcwait.cpp"},
                                 "source")
                != stamp);
        QVERIFY(waitLibraryStamp(FilePath::fromString("/other/bin/clang++"), arguments, "source")
                != stamp);
    }

    void testWaitLibraryBuildFailsOnlyUntilBuilt()
    {
        if (HostOsInfo::isWindowsHost())
            QSKIP("The failing compiler of this test is a shell script.");
        if (!Core::ICore::resourcePath("harmonyos/qtcwait.cpp").exists())
            QSKIP("The wait library's source is not in the resource folder.");
        const FilePath built = builtWaitLibrary();
        if (built.exists())
            QSKIP("A wait library built before is returned instead of a failed build.");
        const TemporaryDirectory sdkRoot("harmonyos-failing-sdk");
        const FilePath native = sdkRoot.path().pathAppended("native");
        QVERIFY(native.pathAppended("sysroot").ensureWritableDir());
        const FilePath compiler = native.pathAppended("bin/clang++");
        QVERIFY(compiler.parentDir().ensureWritableDir());
        const FilePath calls = sdkRoot.path().pathAppended("calls");
        QVERIFY(compiler.writeFileContents(
            "#!/bin/sh\necho call >> '" + calls.path().toUtf8() + "'\nexit 1\n"));
        QVERIFY(compiler.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

        QVERIFY(waitLibraryUnlessFailed(sdkRoot.path()).isEmpty());
        QVERIFY(waitLibraryUnlessFailed(sdkRoot.path()).isEmpty());
        QCOMPARE(calls.fileContents().value_or(QByteArray()), QByteArray("call\n"));

        const auto removeBuilt = qScopeGuard([built] { built.removeFile(); });
        QVERIFY(built.parentDir().ensureWritableDir());
        QVERIFY(built.writeFileContents("wait"));
        QCOMPARE(waitLibraryUnlessFailed(sdkRoot.path()), built);
        QCOMPARE(calls.fileContents().value_or(QByteArray()), QByteArray("call\ncall\n"));
    }

    void testCompatibleSdkVersion()
    {
        QCOMPARE(compatibleSdkVersion("6.0.2.130", "22"), QString("6.0.2(22)"));
        QCOMPARE(compatibleSdkVersion("6.1.0.850", "23"), QString("6.1.0(23)"));
        QCOMPARE(compatibleSdkVersion("26.0.0.105", "26"), QString("26.0.0"));
        QCOMPARE(compatibleSdkVersion("6.1.0", "23"), QString("6.1.0(23)"));
        QVERIFY(compatibleSdkVersion("6.1", "23").isEmpty());
        QVERIFY(compatibleSdkVersion("6.1.0.850", "").isEmpty());
        QVERIFY(compatibleSdkVersion("", "26").isEmpty());
    }

    void testQtPackages()
    {
        const QList<QtPackage> packages = harmonyOsQtPackages(updatesXml());
        QCOMPARE(Utils::transform<QStringList>(packages,
                                               [](const QtPackage &p) { return p.name; }),
                 QStringList({"qt.qt6.6130.harmonyos_arm64_v8a",
                              "qt.qt6.6120.harmonyos_arm64_v8a"}));

        const QtPackage &package = packages.at(1);
        QCOMPARE(package.qtVersion(), QString("6.12.0"));
        QCOMPARE(package.target(), QString("harmonyos_arm64_v8a"));
        QCOMPARE(package.archives,
                 QStringList({"qtbase-HarmonyOS-ARM64.7z",
                              "qtdeclarative-HarmonyOS-ARM64.7z"}));
        QCOMPARE(package.downloadSize, qint64(62703650));
        QCOMPARE(package.installedSize, qint64(422142800));
        QCOMPARE(packages.at(0).downloadSize, qint64(0));
        QCOMPARE(packages.at(0).installedSize, qint64(0));

        const QUrl repository("https://example.com/qt6_6120");
        QCOMPARE(updatesXmlUrl(repository).toString(),
                 QString("https://example.com/qt6_6120/Updates.xml"));
        QCOMPARE(archiveUrl(repository, package, package.archives.first()).toString(),
                 QString("https://example.com/qt6_6120/qt.qt6.6120.harmonyos_arm64_v8a/"
                         "6.12.0-0-202607072102qtbase-HarmonyOS-ARM64.7z"));
    }

    void testDiskSpace()
    {
        QtPackage package;
        package.name = "qt.qt6.6121.harmonyos_arm64_v8a";
        package.version = "6.12.1-0-202611180426";
        package.downloadSize = 60;
        package.installedSize = 400;
        QVERIFY(checkDiskSpace(package, 460));
        const Result<> tooLittle = checkDiskSpace(package, 459);
        QVERIFY(!tooLittle);
        const QLocale locale;
        QCOMPARE(tooLittle.error(),
                 QString("Installing Qt 6.12.1 needs %1 of free disk space, but only %2 is "
                         "free.")
                     .arg(locale.formattedDataSize(460), locale.formattedDataSize(459)));
        QVERIFY(!checkDiskSpace(package, 0));
        QVERIFY(checkDiskSpace(package, -1));
        QVERIFY(checkDiskSpace(QtPackage(), 0));

        // What the archives unpack over counts as free, up to the size of the package.
        QVERIFY(checkDiskSpace(package, 100, 400));
        QVERIFY(!checkDiskSpace(package, 59, 400));
        QVERIFY(!checkDiskSpace(package, 59, 1000));
        QVERIFY(checkDiskSpace(package, 460, -1));

        const TemporaryDirectory prefix("harmonyos-disk-space");
        QVERIFY((prefix.filePath("a") / "b").ensureWritableDir());
        QVERIFY(prefix.filePath("a/b/c").writeFileContents("abc"));
        QVERIFY(prefix.filePath(".d").writeFileContents("defg"));
        const Result<qint64> size = directorySize(prefix.path());
        QVERIFY(size);
        QCOMPARE(*size, qint64(7));

        // Sizes that do not fit into one number together still stop the installation.
        package.downloadSize = std::numeric_limits<qint64>::max();
        package.installedSize = 1;
        QVERIFY(!checkDiskSpace(package, 1000000));

        const QList<QtPackage> unknown = harmonyOsQtPackages(R"(<?xml version="1.0"?>
<Updates>
 <PackageUpdate>
  <Name>qt.qt6.6121.harmonyos_arm64_v8a</Name>
  <Version>6.12.1-0-202611180426</Version>
  <DownloadableArchives>qtbase-HarmonyOS-ARM64.7z</DownloadableArchives>
  <UpdateFile CompressedSize="-1" OS="Any" UncompressedSize="many"/>
 </PackageUpdate>
</Updates>
)");
        QCOMPARE(unknown.size(), 1);
        QCOMPARE(unknown.first().downloadSize, qint64(0));
        QCOMPARE(unknown.first().installedSize, qint64(0));
    }

    void testQmlDocumentation()
    {
        const QtPackage qt = harmonyOsQtPackages(updatesXml()).at(1);
        QCOMPARE(documentationRepository(
                     QUrl("https://download.qt.io/online/qtsdkrepository/all_os/harmonyos/"
                          "qt6_6120/qt6_6120_arm64_v8a"), qt).toString(),
                 QString("https://download.qt.io/online/qtsdkrepository/all_os/qt/"
                         "qt6_6120_unix_line_endings_src"));
        QVERIFY(documentationRepository(QUrl("https://example.com/qt6_6120"), qt).isEmpty());

        const QByteArray docsXml = R"(<?xml version="1.0"?>
<Updates>
 <PackageUpdate>
  <Name>qt.qt6.6120.doc.qtcharts</Name>
  <Version>6.12.0-0-202609280346</Version>
  <DownloadableArchives>qtcharts-documentation.tar.xz</DownloadableArchives>
 </PackageUpdate>
 <PackageUpdate>
  <Name>qt.qt6.6120.doc</Name>
  <Version>6.12.0-0-202609280346</Version>
  <DownloadableArchives>qtcore-documentation.tar.xz, qtqml-documentation.tar.xz,
   qtqmlmodels-documentation.tar.xz, qtquick-documentation.tar.xz,
   qtquickcontrols-documentation.tar.xz, qtquick3d-documentation.tar.xz</DownloadableArchives>
 </PackageUpdate>
</Updates>
)";
        const std::optional<QtPackage> docs = qmlDocumentationPackage(docsXml, qt);
        QVERIFY(docs);
        QCOMPARE(docs->name, QString("qt.qt6.6120.doc"));
        QCOMPARE(docs->archives,
                 QStringList({"qtqml-documentation.tar.xz", "qtqmlmodels-documentation.tar.xz",
                              "qtquick-documentation.tar.xz",
                              "qtquickcontrols-documentation.tar.xz"}));
        QVERIFY(!qmlDocumentationPackage(docsXml, harmonyOsQtPackages(updatesXml()).at(0)));
    }

    void testPlatformDebugServer()
    {
        TemporaryDirectory sdk("qtc-harmonyos-sdk-XXXXXX");
        const FilePath native = sdk.filePath("sdk/default/openharmony/native");
        QVERIFY(native.pathAppended("sysroot").ensureWritableDir());
        QVERIFY(native.pathAppended("llvm/bin").ensureWritableDir());
        QVERIFY(platformDebugServer(sdk.path()).isEmpty());

        const FilePath server = sdk.filePath(
            "sdk/default/hms/native/lldb/aarch64-linux-ohos/lldb-server");
        QVERIFY(server.parentDir().ensureWritableDir());
        QVERIFY(server.writeFileContents({}));
        QCOMPARE(platformDebugServer(sdk.path()), server);
    }

private:
    // The shape a repository publishes, with the entries that must not be taken for a
    // Qt: the group package, the debug information, and another host's Qt.
    static QByteArray updatesXml()
    {
        return R"(<?xml version="1.0"?>
<Updates>
 <ApplicationName>{AnyApplication}</ApplicationName>
 <PackageUpdate>
  <Name>qt.qt6.6120.addons.qt3d.harmonyos_arm64_v8a</Name>
  <Version>6.12.0-0-202607072102</Version>
  <DownloadableArchives>qt3d-HarmonyOS-ARM64.7z</DownloadableArchives>
  <Operations>
   <Operation name="Extract">
    <Argument>@TargetDir@/6.12.0/harmonyos_arm64_v8a</Argument>
    <Argument>qt3d-HarmonyOS-ARM64.7z</Argument>
   </Operation>
  </Operations>
 </PackageUpdate>
 <PackageUpdate>
  <Name>qt.qt6.6120.harmonyos</Name>
  <Version>6.12.0-0-202607072102</Version>
  <DownloadableArchives/>
 </PackageUpdate>
 <PackageUpdate>
  <Name>qt.qt6.6120.harmonyos_arm64_v8a</Name>
  <DisplayName>Qt 6.12.0 for HarmonyOS ARM64-v8a</DisplayName>
  <Version>6.12.0-0-202607072102</Version>
  <DownloadableArchives>qtbase-HarmonyOS-ARM64.7z,
   qtdeclarative-HarmonyOS-ARM64.7z</DownloadableArchives>
  <UpdateFile CompressedSize="62703650" OS="Any" UncompressedSize="422142800"/>
 </PackageUpdate>
 <PackageUpdate>
  <Name>qt.qt6.6120.harmonyos_arm64_v8a.debug_information</Name>
  <Version>6.12.0-0-202607072102</Version>
  <DownloadableArchives>qtbase-HarmonyOS-ARM64-debug-symbols.7z</DownloadableArchives>
 </PackageUpdate>
 <PackageUpdate>
  <Name>qt.qt6.6120.linux_gcc_64</Name>
  <Version>6.12.0-0-202607072102</Version>
  <DownloadableArchives>qtbase-Linux-RHEL_9_6-GCC-Linux-RHEL_9_6-X86_64.7z</DownloadableArchives>
 </PackageUpdate>
 <PackageUpdate>
  <Name>qt.qt6.6130.harmonyos_arm64_v8a</Name>
  <Version>6.13.0-0-202609151200</Version>
  <DownloadableArchives>qtbase-HarmonyOS-ARM64.7z</DownloadableArchives>
 </PackageUpdate>
</Updates>
)";
    }
};

QObject *createHarmonyOsSdkTest()
{
    return new HarmonyOsSdkTest;
}

#endif // WITH_TESTS

} // namespace HarmonyOs::Internal::Sdk

#ifdef WITH_TESTS
#include "harmonyossdk.moc"
#endif
