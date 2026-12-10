#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Build the Qt tools that a Qt for HarmonyOS from the installer lacks for the device.

Qt Creator running on a HarmonyOS device builds projects against a Qt for
HarmonyOS, and that needs moc, rcc, uic, qmake and qtpaths built for the device,
and qmltyperegistrar, qmlcachegen and qmlimportscanner for a Qt Quick project,
and qmlls for editing QML. The installer's Qt for HarmonyOS has none: its qmake
and qt-cmake are scripts that forward to the desktop Qt next to it.

This builds them from the qtbase, qtlanguageserver and qtdeclarative commits
that Qt was built from, read from the sha1s.txt the installer puts beside it,
because tools and libraries have to come from the same sources. The QML tools
are built against the Qt for HarmonyOS itself and run with its libraries.
qmlls needs the Qt Language Server module, which the Qt for HarmonyOS lacks,
so that is built against it as well, as static libraries. The result is
librcc.so and friends rather than executables, since on HarmonyOS every
executable is a loadable module. The copies of qtchost in Qt Creator's package
map and run them.

The Qt for HarmonyOS has to be 6.12.1 or later. Older ones do not configure
with QT_FORCE_BUILD_TOOLS, and their tools crash without a JS thread.

qtbase 6.12.1 resolves QHarmonyApplication in QCoreApplication also in the
Bootstrap library, which lacks it, so the tools do not link.
patches/qtbase-bootstrap-harmony-application.patch leaves it out there.

Building needs git, cmake, ninja and a host compiler, the desktop Qt of the
same version, and the node-addon-api headers, which install_third_party.py
installs together with the libraries a Qt for HarmonyOS needs at run time.

The tools come with a QtCore of their own, built without ICU, in libexec/lib.
Qt Creator loads it in place of the one of the Qt for HarmonyOS, which needs
the ICU of the additional packages. It is configured like that Qt where it
matters to the libraries that load with it: a Qt built with -developer-build
does not check the version of its private API, and so names the private
constructors of QObject and QIODevice differently from one that does, which
its QtNetwork and QtQml import from QtCore. A developer build also turns
warnings into errors, which the tools are built without.

The result is one archive, "qt-tools-<version>-<target>.tar.gz", whose
contents go into the Qt for HarmonyOS on the device, which Qt Creator does
with "Add Qt Tools" in its HarmonyOS preferences. Besides the tools, the
archive has the Qt6CoreTools, Qt6GuiTools, Qt6WidgetsTools and Qt6QmlTools
CMake packages of the desktop Qt, because the Qt for HarmonyOS has none. They
name the desktop's executables, which CMake insists exist, so the archive has
an empty file for each of them that the Qt for HarmonyOS lacks. Qt Creator runs
its copies of qtchost in place of moc, rcc, uic, cmake_automoc_parser, qlalr,
qtpaths, qmltyperegistrar, qmlcachegen, qmlimportscanner and qmlls. The others
are not needed for building Qt Widgets and Qt Quick applications.

The archive records the qtbase commit in sha1s-tools.txt, so that Qt Creator
can refuse it for a Qt built from other sources.

The archive also carries the application template in harmonyos/template, for
packaging where hvigor, which compiles the ArkTS part of a package, does not
run. It is what hvigor makes of the HAP project that harmonydeployqt generates
for the application in template-app, in a debug build: the ArkTS sources as
hvigor hands them to es2abc ("records"), the inputs of restool, module.json,
the pack.info, source map and module entries of pkgContextInfo.json of the
package, and the native module of Qt's template, libentry.so. The template
adds startOutput to that module, which links libohcrypto, hilog and the QtCore
of the Qt for it, so the module is built for arm64-v8a only: on a run started
from Qt Creator it sends the application's output, Qt's messages included, to
Qt Creator over a loopback connection. The records name modules without the
bundle name, so that they compile for any bundle once the names in them are
replaced. The template stands for an application that links Qt Gui, and asks
for ohos.permission.INTERNET itself for that connection. Deployment adds a
permission that the template does not request when the system grants it to
every application. The template sets none of Qt's HarmonyOS target properties
but its bundle name and target SDK version: its version, vendor, icon, label,
device types, compatible SDK version and orientation are the defaults, and it
has no package sources of its own.

template.json names what stands in for the packaged application: the bundle
name (in the records, module.json and pack.info), the library name (in the
records) and the application name (in the string resources; it is also part
of the library name). It lists the files that name them, which are the only
ones to substitute, the restricted permissions the template asks for, which
the provisioning profile has to allow, the permissions that the system of the
SDK grants every application, which deployment may add, the SDK version and
API level that compiled the records, which the toolchain's oh-uni-package.json
is to match, and the build mode. Under installedRun it names the record that
starts a run from Qt Creator and the two placeholders in it, for the key and
for the UID of the caller, which occur once each and which deployment replaces.
The record accepts only launch URIs with the scheme prefix and proofs that Qt
Creator uses, so the two have to change together. Building the template needs
the hvigor and Node.js of the command-line tools, and a Java that hvigor runs
with.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

from build_hap import (absolute, api_level, assemble_hap, check_host_archiver, check_sdk,
                       desktop_qt, granted_permissions, make_hap_project, openharmony_path,
                       qt_configure_arguments, restricted_permissions, run, sdk_version)

QTBASE_URL = "https://code.qt.io/qt/qtbase.git"
QTDECLARATIVE_URL = "https://code.qt.io/qt/qtdeclarative.git"
QTLANGUAGESERVER_URL = "https://code.qt.io/qt/qtlanguageserver.git"

MINIMUM_VERSION = (6, 12, 1)

BOOTSTRAP_PATCH = "qtbase-bootstrap-harmony-application.patch"

# Build target, and where its library lands relative to the build directory.
TOOLS = {
    "moc_native": "libexec/libmoc.so",
    "rcc_native": "libexec/librcc.so",
    "uic_native": "libexec/libuic.so",
    "cmake_automoc_parser_native": "libexec/libcmake_automoc_parser.so",
    "qmake_native": "bin/libqmake.so",
    "qtpaths_native": "bin/libqtpaths.so",
}

# The same for the tools that qt_add_qml_module runs, which are built from qtdeclarative.
QML_TOOLS = {
    "qmltyperegistrar_native": "libexec/libqmltyperegistrar.so",
    "qmlcachegen_native": "libexec/libqmlcachegen.so",
    "qmlimportscanner_native": "libexec/libqmlimportscanner.so",
    "qmlls": "bin/libqmlls.so",
}

TEMPLATE_TARGET = "QtcHarmonyOsTemplate"
TEMPLATE_BUNDLE = "org.qtproject.qtcreator.harmonyostemplate"
TEMPLATE_DIR = "harmonyos/template"

INSTALLED_RUN_RECORD = "records/entry/src/main/ets/qability/QAbility.ts"
INSTALLED_RUN_KEY_MARKER = "QT_CREATOR_INSTALLED_RUN_KEY"
INSTALLED_RUN_UID_MARKER = "QT_CREATOR_INSTALLED_RUN_UID"
INSTALLED_RUN_SCHEME_PREFIX = "qtcreator-run-"
TEMPLATE_APP_SOURCES = Path(__file__).parent / "template-app"
TEMPLATE_NATIVE_SOURCE = "hello.cpp"
METHOD_START = r"^(?=  (?:(?:private|public|protected|static|async|override)\s+)*\w+\()"
ABILITY_STOPPED_RETURNS = {
    "onDestroy": "return;",
    "onPrepareToTerminate": "return false;",
    "onPrepareToTerminateAsync": "return Promise.resolve(false);",
    "onWindowStageCreate": "return;",
    "onWindowStageRestore": "return;",
    "onNewWant": "return;",
    "onForeground": "return;",
    "onBackground": "return;",
    "onWindowStageDestroy": "return;",
    "onContinue": "return AbilityConstant.OnContinueResult.REJECT;",
}

RECORDS = "entry/build/default/cache/default/default@CompileArkTS/esmodule/debug"
TEMPLATE_ABI = "arm64-v8a"
TEMPLATE_NATIVE_MODULE = "libs/{}/libentry.so".format(TEMPLATE_ABI)
PROCESSED_MODULE = "entry/build/default/intermediates/process_profile/default/module.json"
DEFINED_IDS = "entry/build/default/intermediates/res/default/ids_map/id_defined.json"

# The tools' own QtCore, where Qt Creator looks for it, and where it lands in the build.
TOOLS_QTCORE = ("libexec/lib/libQt6Core.so", "lib/libQt6Core.so")
Z_PREFIX_LINE = "\n#define Z_PREFIX\n"

# The packages that find_package(Qt6 COMPONENTS Widgets Quick) looks for in QT_HOST_PATH,
# which the Qt for HarmonyOS lacks.
TOOLS_PACKAGES = ["Qt6CoreTools", "Qt6GuiTools", "Qt6WidgetsTools", "Qt6QmlTools"]

# Where a package names the executables it imports.
IMPORTED_FILE = re.compile(r'"\$\{_IMPORT_PREFIX\}/((?:bin|libexec)/[^"]+)"')

# Only QtCore and Bootstrap are needed for the tools. ICU is left out so that the tools'
# own QtCore does not need it. zlib is the bundled one, which QtCore exports, because the
# QML tools run with the Qt for HarmonyOS's QtNetwork, and that takes zlib from QtCore
# (see match_zlib_names()).
CONFIGURE_ARGUMENTS = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DQT_FORCE_BUILD_TOOLS=ON",
    "-DBUILD_WITH_PCH=OFF",
    "-DQT_BUILD_TESTS=OFF",
    "-DQT_BUILD_EXAMPLES=OFF",
    "-DFEATURE_gui=OFF",
    "-DFEATURE_network=OFF",
    "-DFEATURE_sql=OFF",
    "-DFEATURE_testlib=OFF",
    "-DFEATURE_dbus=OFF",
    "-DFEATURE_concurrent=OFF",
    "-DFEATURE_icu=OFF",
    "-DFEATURE_system_zlib=OFF",
]

# qtdeclarative is configured against the Qt for HarmonyOS, whose own toolchain file
# chain-loads the SDK's.
QML_CONFIGURE_ARGUMENTS = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DQT_USE_CCACHE=OFF",
    "-DQT_FORCE_BUILD_TOOLS=ON",
    "-DBUILD_WITH_PCH=OFF",
    "-DQT_BUILD_TESTS=OFF",
    "-DQT_BUILD_EXAMPLES=OFF",
]


def succeeds(command: list, cwd: Path) -> bool:
    return subprocess.run([str(part) for part in command], cwd=cwd,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def recorded(qt: Path, module: str) -> str | None:
    """The commit of module that the sha1s.txt beside qt names."""
    sha1s = qt.parent / "sha1s.txt"
    if not sha1s.is_file():
        return None
    for line in sha1s.read_text().splitlines():
        fields = line.split()
        if len(fields) == 2 and fields[0] == module:
            return fields[1]
    return None


def private_api_arguments(qt: Path) -> list[str]:
    path = qt / "include" / "QtCore" / "qconfig.h"
    config = path.read_text()
    forwarded = re.match(r'#include "([^"]+)"', config)
    if forwarded:
        config = (path.parent / forwarded.group(1)).read_text()
    if "#define QT_FEATURE_" not in config:
        raise SystemExit("{} does not list the features of the Qt".format(path))
    if re.search(r"^#define QT_BUILD_INTERNAL$", config, re.M):
        return ["-DFEATURE_developer_build=ON", "-DWARNINGS_ARE_ERRORS=OFF"]
    return []


def check_version(qt: Path) -> None:
    version = qt_version(qt)
    if tuple(int(part) for part in re.findall(r"\d+", version)[:3]) < MINIMUM_VERSION:
        raise SystemExit("The Qt at {} is {}, the tools need {} or later. Update it in the "
                         "Qt Online Installer first."
                         .format(qt, version, ".".join(map(str, MINIMUM_VERSION))))


def qt_version(qt: Path) -> str:
    version = re.search(r"^QT_VERSION = (\S+)$",
                        (qt / "mkspecs" / "qconfig.pri").read_text(), re.M)
    if not version:
        raise SystemExit("No QT_VERSION in the qconfig.pri of {}".format(qt))
    return version.group(1)


def configure(command: list, build: Path) -> None:
    """Run the CMake configure command for build, from scratch when its arguments changed,
    since a cache from other ones, such as those of an older version of this script, can
    keep CMake from configuring at all."""
    record = build / "configure-arguments.txt"
    arguments = "\n".join(str(part) for part in command)
    if (build / "CMakeCache.txt").exists() and (
            not record.is_file() or record.read_text() != arguments):
        command = command[:1] + ["--fresh"] + command[1:]
    run(command)
    record.write_text(arguments)


def apply(source: Path, patch: Path, name: str) -> None:
    """Apply patch to source unless it is there already."""
    if succeeds(["git", "apply", "--reverse", "--check", patch], source):
        print("{} has {} already".format(source.name, name))
    elif succeeds(["git", "apply", "--check", patch], source):
        run(["git", "apply", patch], cwd=source)
    else:
        raise SystemExit("{} applies to {} neither way".format(name, source.name))


def fetch(source: Path, url: str, sha: str) -> None:
    """Check the repository at url out at sha."""
    if not (source / ".git").is_dir():
        source.mkdir(parents=True, exist_ok=True)
        run(["git", "init", "--quiet"], cwd=source)
    head = subprocess.run(["git", "rev-parse", "--verify", "--quiet", "HEAD"], cwd=source,
                          stdout=subprocess.PIPE, text=True).stdout.strip()
    if head != sha:
        run(["git", "fetch", "--quiet", "--depth", "1", url, sha], cwd=source)
        run(["git", "checkout", "--quiet", "--force", "--detach", sha], cwd=source)


def match_zlib_names(source: Path, qt: Path) -> None:
    """Give the bundled zlib the names that the QtCore of the Qt for HarmonyOS exports,
    which its other libraries therefore import from QtCore: those of the system zlib in
    the Qt of the installer, and prefixed ones in a Qt that was built with its own."""
    zconf = source / "src" / "3rdparty" / "zlib" / "src" / "zconf.h"
    prefixed = b"z_inflateInit2_" in (qt / "lib" / "libQt6Core.so").read_bytes()
    text = zconf.read_text()
    has_prefix = Z_PREFIX_LINE in text
    if prefixed == has_prefix:
        return
    if prefixed:
        run(["git", "checkout", "--quiet", "--", zconf.relative_to(source)], cwd=source)
    else:
        zconf.write_text(text.replace(Z_PREFIX_LINE, "\n"))


def pack(archive: Path, qt: Path, host_path: Path, entries: dict, sha: str) -> None:
    """Write the archive whose contents go into the Qt for HarmonyOS qt."""
    placeholders = set()
    for package in TOOLS_PACKAGES:
        directory = Path("lib") / "cmake" / package
        if (qt / directory).exists():
            raise SystemExit("{} has a {} already".format(qt, package))
        for file in sorted((host_path / directory).iterdir()):
            entries[str(directory / file.name)] = file
            placeholders.update(IMPORTED_FILE.findall(file.read_text()))
    placeholders = sorted(name for name in placeholders
                          if name not in entries and not (qt / name).exists())

    record = archive.parent / "sha1s-tools.txt"
    record.write_text("qtbase {}\n".format(sha))
    empty = archive.parent / "placeholder"
    empty.write_bytes(b"")
    def anonymous(info: tarfile.TarInfo) -> tarfile.TarInfo:
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        return info

    with tarfile.open(archive, "w:gz") as tar:
        tar.add(record, "sha1s-tools.txt", filter=anonymous)
        for name, file in sorted(entries.items()):
            tar.add(file, name, filter=anonymous)
        for name in placeholders:
            tar.add(empty, name, filter=anonymous)
    record.unlink()
    empty.unlink()


def normalize_module_urls(build_profile: Path) -> None:
    text = build_profile.read_text()
    if "useNormalizedOHMUrl" in text or "buildOption" in text:
        raise SystemExit("{} has build options of its own, which the template does not "
                         "expect".format(build_profile))
    products = re.search(r'"products"\s*:\s*\[\s*\{', text)
    if not products:
        raise SystemExit("No product in {}".format(build_profile))
    option = '\n        "buildOption": { "strictMode": { "useNormalizedOHMUrl": true } },'
    build_profile.write_text(text[:products.end()] + option + text[products.end():])


HMS_FLAVOR = "hms"


def flavor_path(sdk_root: Path, flavor: str) -> Path:
    return sdk_root.parent / flavor


def system_ids_path(sdk_root: Path) -> Path:
    return flavor_path(sdk_root, HMS_FLAVOR) / "toolchains" / "id_defined.json"


def template_entries(project: Path, hap: Path, sdk_root: Path, staging: Path,
                     version: str) -> dict:
    for output in [RECORDS + "/filesInfo.txt", RECORDS + "/npmEntries.txt", PROCESSED_MODULE,
                   DEFINED_IDS]:
        if not (project / output).is_file():
            raise SystemExit("hvigor of SDK {} did not write {} in {}, which this script "
                             "takes the template from".format(version, output, project))
    if staging.exists():
        shutil.rmtree(staging)
    records = project / RECORDS
    files_info = []
    for line in (records / "filesInfo.txt").read_text().splitlines():
        path, separator, rest = line.partition(";")
        if not separator or not Path(path).is_absolute():
            raise SystemExit("Unexpected line in {}: {}".format(records / "filesInfo.txt", line))
        record = rest.split(";", 1)[0]
        if TEMPLATE_BUNDLE in record:
            raise SystemExit("The module name {} includes the bundle name, the module URLs "
                             "were not normalized".format(record))
        if records.resolve() not in Path(path).resolve().parents:
            raise SystemExit("The compiled source {} is not below {}".format(path, records))
        relative = Path(path).resolve().relative_to(records.resolve())
        target = staging / "records" / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
        files_info.append("{};{}\n".format(relative.as_posix(), rest))
    (staging / "records" / "filesInfo.txt").write_text("".join(files_info))
    shutil.copy2(records / "npmEntries.txt", staging / "records")

    shutil.copytree(project / "AppScope/resources", staging / "resources/app")
    shutil.copytree(project / "entry/src/main/resources", staging / "resources/module")
    shutil.copy2(project / PROCESSED_MODULE, staging / "module.json")
    shutil.copy2(project / DEFINED_IDS, staging / "id_defined.json")
    shutil.copy2(system_ids_path(sdk_root), staging / "system_id_defined.json")

    with zipfile.ZipFile(hap) as package:
        for name, target in [("pack.info", "package/pack.info"),
                             ("ets/sourceMaps.map", "package/ets/sourceMaps.map"),
                             (TEMPLATE_NATIVE_MODULE, TEMPLATE_NATIVE_MODULE)]:
            if name not in package.namelist():
                raise SystemExit("{} has no {}".format(hap, name))
            (staging / target).parent.mkdir(parents=True, exist_ok=True)
            (staging / target).write_bytes(package.read(name))
        # What the runtime resolves the records through. The libraries in it are the
        # application's, which packaging lists again.
        if "pkgContextInfo.json" not in package.namelist():
            raise SystemExit("{} has no pkgContextInfo.json".format(hap))
        context = json.loads(package.read("pkgContextInfo.json"))
        modules = {name: entry for name, entry in context.items()
                   if isinstance(entry, dict) and entry.get("isSO") is False}
        if not modules:
            raise SystemExit("The pkgContextInfo.json of {} has no module entry".format(hap))
        (staging / "package" / "pkgContextInfo.json").write_text(json.dumps(
            modules, separators=(",", ":")))

    library = "lib{}.so".format(TEMPLATE_TARGET)
    substituted = check_placeholders(staging, library)
    check_installed_run_markers(staging)
    module = json.loads((staging / "module.json").read_text())["module"]
    requested = {permission["name"] for permission in module.get("requestPermissions", [])}
    (staging / "template.json").write_text(json.dumps(
        {"bundleName": TEMPLATE_BUNDLE, "libraryName": library,
         "applicationName": TEMPLATE_TARGET, "substitutedFiles": substituted,
         "restrictedPermissions": sorted(
             requested & restricted_permissions(sdk_root / "toolchains")),
         "grantedPermissions": sorted(granted_permissions(sdk_root / "toolchains")),
         "sdkVersion": version, "apiVersion": api_level(version), "buildMode": "debug",
         "installedRun": {"record": INSTALLED_RUN_RECORD,
                          "keyMarker": INSTALLED_RUN_KEY_MARKER,
                          "uidMarker": INSTALLED_RUN_UID_MARKER}},
        indent=4) + "\n")

    return {"{}/{}".format(TEMPLATE_DIR, path.relative_to(staging).as_posix()): path
            for path in sorted(staging.rglob("*")) if path.is_file()}


def check_placeholders(staging: Path, library: str) -> list[str]:
    files = [path for path in staging.rglob("*") if path.is_file()]
    record_files = [path for path in files if path.suffix in (".ts", ".js")]
    string_files = [path for path in files if path.name == "string.json"]
    places = {
        TEMPLATE_BUNDLE: {"the records": record_files,
                          "module.json": [staging / "module.json"],
                          "pack.info": [staging / "package" / "pack.info"]},
        library: {"the records": record_files},
        TEMPLATE_TARGET: {"the string resources": string_files},
    }

    def has_placeholder(path: Path, name: str) -> bool:
        pieces = [path.read_bytes()]
        for longer in places:
            if name != longer and name in longer:
                pieces = [part for piece in pieces for part in piece.split(longer.encode())]
        return any(name.encode() in piece for piece in pieces)

    for name, groups in places.items():
        naming = {path for path in files if has_placeholder(path, name)}
        for description, group in groups.items():
            if not naming & set(group):
                raise SystemExit("No file in {} of the template names {}"
                                 .format(description, name))
        stray = naming - {path for group in groups.values() for path in group}
        if stray:
            raise SystemExit("{} of the template names {}, which is not replaced there"
                             .format(sorted(stray)[0].relative_to(staging), name))
    return sorted({path.relative_to(staging).as_posix()
                   for name in places for path in files if has_placeholder(path, name)})


def configure_against_qt(args: argparse.Namespace, sdk_root: Path, host_path: Path,
                         source: Path, build: Path, prefixes: list[Path],
                         arguments: list[str]) -> None:
    configure([args.cmake, "-S", source, "-B", build, "-GNinja"]
              + qt_configure_arguments(args.qt, host_path, sdk_root, prefixes)
              + arguments, build)


def require_once(count: int, what: str, where: Path) -> None:
    if count != 1:
        raise SystemExit("Expected exactly one {} in {}, found {}".format(what, where, count))


def replace_once(source: str, old: str, new: str, where: Path) -> str:
    require_once(source.count(old), repr(old), where)
    return source.replace(old, new)


def read_ability_snippet(name: str, **placeholders: str) -> str:
    snippet = (TEMPLATE_APP_SOURCES / name).read_text()
    for placeholder, value in placeholders.items():
        snippet = snippet.replace("@{}@".format(placeholder), value)
    return snippet


def require_dropped_before_logging(method: str, name: str, where: Path) -> None:
    if "qtcDropQtParameters" not in method:
        raise SystemExit("{} in {} does not drop Qt's parameters".format(name, where))
    if "hilog" in method and method.index("qtcDropQtParameters") > method.index("hilog"):
        raise SystemExit("{} in {} logs the parameters before dropping Qt's".format(name, where))


def drop_stage_parameters(stage: Path) -> None:
    source = stage.read_text()
    source = replace_once(
        source, "  onNewProcessRequest(want: Want): string {\n",
        "  onNewProcessRequest(want: Want): string {\n"
        "    QAbilityStage.qtcDropQtParameters(want);\n", stage)
    source = replace_once(
        source, "  onAcceptWant(want: Want): string {\n",
        "  onAcceptWant(want: Want): string {\n"
        "    QAbilityStage.qtcDropQtParameters(want);\n", stage)
    stage_class = "export default class QAbilityStage extends AbilityStage {"
    source = replace_once(
        source, stage_class,
        stage_class + "\n\n" + read_ability_snippet(
            "qtcdropparameters.ets.in", MODIFIER="private static",
            SCHEME_PREFIX=INSTALLED_RUN_SCHEME_PREFIX), stage)
    for name in ("onNewProcessRequest", "onAcceptWant"):
        method = source.split("  " + name + "(", 1)[1].split("\n  }\n", 1)[0]
        require_dropped_before_logging(method, name, stage)
    stage.write_text(source)


def guard_stopped_ability(source: str, ability: Path) -> str:
    for method, result in ABILITY_STOPPED_RETURNS.items():
        pattern = re.compile(r"^(  {}\([^\n]*\{{\n)".format(method), re.MULTILINE)
        require_once(len(pattern.findall(source)), "{} method".format(method), ability)
        source = pattern.sub(
            lambda match: match.group(1) + "    if (this.qtcLaunchFailed) {\n      "
            + result + "\n    }\n", source)
    return source


def check_guarded_ability(source: str, ability: Path) -> None:
    for declaration in ("private qtcLaunchFailed: boolean", "private qtcDropQtParameters("):
        require_once(source.count(declaration), repr(declaration), ability)
    methods = re.split(METHOD_START, source, flags=re.MULTILINE)
    for method in methods:
        name = method.split("(", 1)[0].strip()
        if "qpa.handleAbility" not in method:
            continue
        if name == "onCreate":
            continue
        if "this.qtcLaunchFailed" not in method:
            raise SystemExit("{} in {} calls Qt without checking for a failed launch".format(
                name, ability))
    for name in ("onCreate", "onNewWant"):
        method = next((m for m in methods if m.strip().startswith(name + "(")), None)
        if method is None:
            raise SystemExit("Cannot find {} in {}".format(name, ability))
        require_dropped_before_logging(method, name, ability)


def check_installed_run_markers(staging: Path) -> None:
    record = staging / INSTALLED_RUN_RECORD
    if not record.is_file():
        raise SystemExit("The template has no {}".format(INSTALLED_RUN_RECORD))
    contents = record.read_bytes()
    for marker in (INSTALLED_RUN_KEY_MARKER, INSTALLED_RUN_UID_MARKER):
        require_once(contents.count(marker.encode()), marker, record)


def add_installed_run_support(project: Path, qt: Path) -> None:
    main = project / "entry/src/main"
    cpp = main / "cpp"
    if not (cpp / TEMPLATE_NATIVE_SOURCE).is_file():
        raise SystemExit("The template has no {}".format(cpp / TEMPLATE_NATIVE_SOURCE))
    shutil.copyfile(TEMPLATE_APP_SOURCES / "qtcoutput.cpp", cpp / TEMPLATE_NATIVE_SOURCE)
    helpers = sorted(path for path in TEMPLATE_APP_SOURCES.glob("qtcoutput_*")
                     if path.suffix in (".cpp", ".h"))
    for helper in helpers:
        shutil.copyfile(helper, cpp / helper.name)
    helper_sources = " ".join(helper.name for helper in helpers if helper.suffix == ".cpp")
    cmake = cpp / "CMakeLists.txt"
    with cmake.open("a") as out:
        out.write("\ntarget_sources(entry PRIVATE {})\n"
                  "target_compile_features(entry PRIVATE cxx_std_20)\n"
                  "target_link_libraries(entry PRIVATE libohcrypto.so libhilog_ndk.z.so)\n"
                  "target_include_directories(entry PRIVATE \"{qt}/include\" "
                  "\"{qt}/include/QtCore\")\n"
                  "target_link_libraries(entry PRIVATE \"{qt}/lib/libQt6Core.so\")\n"
                  "set_target_properties(entry PROPERTIES SKIP_BUILD_RPATH ON)\n"
                  .format(helper_sources, qt=qt.resolve().as_posix()))
    build_profile = project / "entry/build-profile.json5"
    profile = build_profile.read_text()
    filters = re.compile(r'"abiFilters"\s*:\s*\[[^\]]*\]')
    require_once(len(filters.findall(profile)), "abiFilters", build_profile)
    build_profile.write_text(filters.sub('"abiFilters": ["{}"]'.format(TEMPLATE_ABI), profile))
    (cpp / "types/libentry/index.d.ts").write_text(
        "export const startOutput: (url: string, key: string) => string | undefined;\n")
    ability = main / "ets/qability/QAbility.ets"
    source = ability.read_text()
    anchor = "    QAbilityStage.initQtAppContextIfNeeded(this.context.getApplicationContext());"
    source = replace_once(
        source, "  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam) {\n",
        "  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam) {\n"
        "    this.qtcDropQtParameters(want);\n"
        "    this.qtcDropQtParameters(this.launchWant);\n", ability)
    source = replace_once(
        source, anchor,
        read_ability_snippet(
            "qtclaunch.ets.in", UID_MARKER=INSTALLED_RUN_UID_MARKER,
            KEY_MARKER=INSTALLED_RUN_KEY_MARKER, SCHEME_PREFIX=INSTALLED_RUN_SCHEME_PREFIX)
        + anchor, ability)
    source = replace_once(
        source, "  onNewWant(want: Want, launchParam: AbilityConstant.LaunchParam): void {\n",
        "  onNewWant(want: Want, launchParam: AbilityConstant.LaunchParam): void {\n"
        "    this.qtcDropQtParameters(want);\n", ability)
    ability_class = "export default class QAbility extends UIAbility {"
    source = replace_once(
        source, ability_class,
        ability_class + "\n  private qtcLaunchFailed: boolean = false;\n\n"
        + read_ability_snippet(
            "qtcdropparameters.ets.in", MODIFIER="private",
            SCHEME_PREFIX=INSTALLED_RUN_SCHEME_PREFIX), ability)
    source = guard_stopped_ability(source, ability)
    check_guarded_ability(source, ability)
    ability.write_text("import { startOutput } from 'libentry.so';\n" + source)
    drop_stage_parameters(main / "ets/qabilitystage/QAbilityStage.ets")


def build_template(args: argparse.Namespace, sdk_root: Path, host_path: Path,
                   work: Path) -> dict:
    build = work / "build-template"
    version = sdk_version(args.sdk)
    configure_against_qt(args, sdk_root, host_path,
                         Path(__file__).resolve().parent / "template-app", build,
                         [args.packages],
                         ["-DCMAKE_BUILD_TYPE=Debug",
                          "-DQTC_HARMONYOS_TEMPLATE_BUNDLE={}".format(TEMPLATE_BUNDLE),
                          "-DQTC_HARMONYOS_TARGET_SDK_VERSION={}".format(version)])
    project = make_hap_project(args.cmake, build, build, TEMPLATE_TARGET, args.sdk,
                               work / "hvigor", work / "template-make-hap.log")
    normalize_module_urls(project / "build-profile.json5")
    add_installed_run_support(project, args.qt)
    if (project / "entry" / "build").exists():
        shutil.rmtree(project / "entry" / "build")
    hap = assemble_hap(args.sdk, project, work / "template-hvigor.log",
                       ["-p", "buildMode=debug"])
    return template_entries(project, hap, sdk_root, work / "template", version)


def build_targets(args: argparse.Namespace, build: Path, targets: dict) -> None:
    command = [args.cmake, "--build", build, "--target"] + list(targets)
    if args.jobs:
        command += ["--parallel", str(args.jobs)]
    run(command)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qt", type=absolute, required=True,
                        help="the installer's Qt for HarmonyOS, the directory holding its "
                             "lib and mkspecs, such as ~/Qt/6.12.1/harmonyos_arm64_v8a")
    parser.add_argument("--host-path", type=absolute,
                        help="desktop Qt of the same version, \"gcc_64\" (\"macos\" on "
                             "macOS) beside --qt by default")
    parser.add_argument("--sdk", type=absolute, required=True,
                        help="HarmonyOS command-line tools, whose hvigor compiles the "
                             "application template")
    parser.add_argument("--packages", type=absolute, required=True,
                        help="prefix that install_third_party.py installed into, for the "
                             "node-addon-api headers in its include directory")
    parser.add_argument("--path", type=absolute, required=True,
                        help="directory to put the archive with the tools into")
    parser.add_argument("--work-path", type=absolute,
                        help="where to keep the checkouts and their builds, "
                             "\"<path>-work\" by default. Reused by a later run")
    parser.add_argument("--qtbase-sha",
                        help="qtbase commit to build, the one sha1s.txt beside --qt records "
                             "by default")
    parser.add_argument("--qtlanguageserver-sha",
                        help="qtlanguageserver commit to build, the one sha1s.txt beside "
                             "--qt records by default")
    parser.add_argument("--qtdeclarative-sha",
                        help="qtdeclarative commit to build, the one sha1s.txt beside --qt "
                             "records by default")
    parser.add_argument("--cmake", default="cmake",
                        help="CMake to configure with, taken from PATH by default")
    parser.add_argument("--jobs", type=int, help="parallel build jobs")
    args = parser.parse_args()
    check_host_archiver()

    host_path = args.host_path or desktop_qt(args.qt)
    if not (host_path / "lib" / "cmake").is_dir():
        raise SystemExit("No desktop Qt at {}".format(host_path))
    check_version(args.qt)
    sha = args.qtbase_sha or recorded(args.qt, "qtbase")
    if not sha:
        raise SystemExit("No sha1s.txt beside {} names qtbase, give --qtbase-sha"
                         .format(args.qt))
    host_sha = recorded(host_path, "qtbase")
    if host_sha and host_sha != sha:
        raise SystemExit("The desktop Qt is qtbase {}, the tools would be {}"
                         .format(host_sha[:11], sha[:11]))
    languageserver_sha = args.qtlanguageserver_sha or recorded(args.qt, "qtlanguageserver")
    if not languageserver_sha:
        raise SystemExit("No sha1s.txt beside {} names qtlanguageserver, give "
                         "--qtlanguageserver-sha".format(args.qt))
    declarative_sha = args.qtdeclarative_sha or recorded(args.qt, "qtdeclarative")
    if not declarative_sha:
        raise SystemExit("No sha1s.txt beside {} names qtdeclarative, give "
                         "--qtdeclarative-sha".format(args.qt))
    if not (args.packages / "include" / "napi.h").is_file():
        raise SystemExit("No include/napi.h in {}".format(args.packages))
    sdk_root = openharmony_path(args.sdk)
    if not (args.sdk / "bin" / "hvigorw").is_file():
        raise SystemExit("No bin/hvigorw in {}, give the command-line tools".format(args.sdk))
    if not system_ids_path(sdk_root).is_file():
        raise SystemExit("No {}".format(system_ids_path(sdk_root)))
    check_sdk(args.qt, args.sdk)

    work = args.work_path or Path(str(args.path) + "-work")
    # The template takes minutes and needs nothing built here, so what it lacks shows
    # before the hours of building Qt.
    template = build_template(args, sdk_root, host_path, work)
    source = work / "qtbase"
    build = work / "build"
    fetch(source, QTBASE_URL, sha)
    apply(source, Path(__file__).resolve().parent / "patches" / BOOTSTRAP_PATCH,
          BOOTSTRAP_PATCH)
    match_zlib_names(source, args.qt)

    configure([args.cmake, "-S", source, "-B", build, "-GNinja",
               "-DQT_HOST_PATH={}".format(host_path),
               "-DQT_HOST_PATH_CMAKE_DIR={}".format(host_path / "lib" / "cmake"),
               "-DOHOS_SDK_ROOT={}".format(sdk_root),
               "-DNodeAddonApi_INCLUDE_DIR={}".format(args.packages / "include")]
              + CONFIGURE_ARGUMENTS + private_api_arguments(args.qt), build)
    build_targets(args, build, TOOLS)

    # Installed, because a Qt module is found only in an installation, and into a prefix of
    # its own, because that of the Qt for HarmonyOS is not to be touched.
    languageserver_source = work / "qtlanguageserver"
    languageserver_build = work / "build-qtlanguageserver"
    languageserver = work / "qtlanguageserver-install"
    fetch(languageserver_source, QTLANGUAGESERVER_URL, languageserver_sha)
    configure_against_qt(args, sdk_root, host_path, languageserver_source,
                         languageserver_build, [args.packages], QML_CONFIGURE_ARGUMENTS)
    run([args.cmake, "--build", languageserver_build]
        + (["--parallel", str(args.jobs)] if args.jobs else []))
    run([args.cmake, "--install", languageserver_build, "--prefix", languageserver])

    declarative_source = work / "qtdeclarative"
    declarative_build = work / "build-qtdeclarative"
    fetch(declarative_source, QTDECLARATIVE_URL, declarative_sha)
    configure_against_qt(args, sdk_root, host_path, declarative_source, declarative_build,
                         [args.packages, languageserver], QML_CONFIGURE_ARGUMENTS)
    build_targets(args, declarative_build, QML_TOOLS)

    args.path.mkdir(parents=True, exist_ok=True)
    archive = args.path / "qt-tools-{}-{}.tar.gz".format(qt_version(args.qt), args.qt.name)
    entries = {library: build / library for library in TOOLS.values()}
    entries.update({library: declarative_build / library for library in QML_TOOLS.values()})
    entries[TOOLS_QTCORE[0]] = build / TOOLS_QTCORE[1]
    entries.update(template)
    pack(archive, args.qt, host_path, entries, sha)

    print("\nPacked the tools of qtbase {} and qtdeclarative {} as {}"
          .format(sha[:11], declarative_sha[:11], archive))
    print("Add them to the Qt for HarmonyOS on the device with \"Add Qt Tools\" in the "
          "HarmonyOS preferences of Qt Creator.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
