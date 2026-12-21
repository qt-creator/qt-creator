#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Package a build of Qt Creator for HarmonyOS as an application, and sign it.

Qt's qtcreator_make_hap target runs harmonydeployqt, which generates the HAP
project and stages the application, the libraries it links and Qt. What is
left for here is what harmonydeployqt cannot know:

- Qt Creator's resources, which go into the bundle as a resource file
  directory, and its plugins, which are loaded rather than linked.
- The libraries those plugins need in turn, from the build, from Qt and from
  the additional packages.
- The launch arguments that reconcile the layout Qt Creator expects with the
  flat one of a HAP, the bundle name the signing profile is for, the SDK
  version, and the reason a user_grant permission has to give.
- The request for that permission and for those of the Documents and Download
  folders, which nothing else makes (qtcpermissions.ets).
- The native package qtctools.hnp, which is the only place the application
  may execute from. It carries the files the build names in its extras file
  and the toolchain build_device_toolchain.py lays out.

Signing needs a profile, a certificate and a keystore, and the passphrase of
the keystore in a file. Without a keystore the package is left unsigned.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import secrets
import shlex
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ABILITY = "entry/src/main/ets/qability/QAbility.ets"
ABILITY_STAGE = "entry/src/main/ets/qabilitystage/QAbilityStage.ets"
DEVICE_PLUGINS = "/data/storage/el1/bundle/libs/arm64"
DEVICE_RESOURCES = "/data/storage/el1/bundle/entry/resources/resfile/qtcreator"
APPLICATION = "qtcreator"
# The runner that "Run without installing" puts into a package from a desktop host. Qt Creator
# on the device does not offer it, so the package leaves it out.
DESKTOP_RUNNER_SOURCES = ("qtcchannel.h", "qtcrunner.cpp", "qtcshim.cpp", "qtcshim.h")
BUNDLE = "org.qtproject.qtcreator"
# Lua plugins that Qt Creator on HarmonyOS leaves out, as build_creator.py does with
# UNSUPPORTED_PLUGINS.
UNSUPPORTED_LUA_PLUGINS = ["tellajoke"]
# Defaults of the package that differ from those of the plugins. HarmonyOS is off by
# default, and on the device it is what finds the build device beside Qt Creator.
# CodePaster is not supported, but build_creator.py has to build it.
ENABLED_PLUGINS = ["emacskeys", "harmonyos"]
DISABLED_PLUGINS = ["acpclient", "codepaster", "mcpserver", "rustlanguageserver"]


def absolute(path: str) -> Path:
    return Path(path).expanduser().resolve()


def port(value: str) -> int:
    """A port that the MCP server listens on and that hdc can forward, so not 0."""
    number = int(value)
    if not 0 < number < 65536:
        raise argparse.ArgumentTypeError("{} is not a port from 1 to 65535".format(value))
    return number


def run(command: list, cwd: Path | None = None, env: dict | None = None,
        shown: list | None = None, log: Path | None = None) -> None:
    command = [str(part) for part in command]
    print("+ {}".format(" ".join(str(part) for part in (shown or command))), flush=True)
    environment = dict(os.environ)
    # A CCACHE_PREFIX of icecc makes every compiler call go through a launcher
    # that cannot reach the cross compiler.
    environment.pop("CCACHE_PREFIX", None)
    environment.update(env or {})
    if log:
        with open(log, "w") as output:
            result = subprocess.run(command, cwd=cwd, env=environment, stdout=output,
                                    stderr=subprocess.STDOUT)
    else:
        result = subprocess.run(command, cwd=cwd, env=environment)
    if result.returncode != 0:
        raise SystemExit("{} failed{}".format(Path(command[0]).name,
                                              ", see {}".format(log) if log else ""))


DEVICE_TRIPLE = "aarch64-linux-ohos"
CLANG_VERSIONS = "llvm/lib/clang"


def version_key(path: Path) -> list[tuple[int, int, str]]:
    return [(0, int(part), "") if part.isdigit() else (1, 0, part)
            for part in re.split(r"(\d+)", path.name) if part]


def clang_version(native: Path, wanted: str | None = None) -> str:
    versions = [path for path in (native / CLANG_VERSIONS).glob("*") if path.is_dir()]
    if wanted:
        if not any(path.name == wanted for path in versions):
            raise SystemExit("No clang {} in {}, which has {}".format(
                wanted, native, ", ".join(sorted(path.name for path in versions)) or "none"))
        return wanted
    if not versions:
        raise SystemExit("No clang version directory in {}".format(native / CLANG_VERSIONS))
    return max(versions, key=version_key).name


def lldb_server(sdk_root: Path, wanted_clang: str | None = None) -> Path:
    native = sdk_root / "native"
    server = (native / CLANG_VERSIONS / clang_version(native, wanted_clang) / "bin"
              / DEVICE_TRIPLE / "lldb-server")
    if not server.is_file():
        raise SystemExit("No lldb-server for the device at {}".format(server))
    return server


def openharmony_path(sdk: Path) -> Path:
    for candidate in ["sdk/default/openharmony", "default/openharmony", "openharmony", ""]:
        root = sdk / candidate if candidate else sdk
        if (root / "native" / "sysroot").is_dir():
            return root
    raise SystemExit("No OpenHarmony SDK with a native/sysroot under {}".format(sdk))


MAXIMUM_JAVA = 23


def java_home(sdk: Path) -> Path | None:
    """The Java for hvigor and the signing tool, which do not run on a Java newer than 23:
    JAVA_HOME, or else the JRE that the command-line tools for macOS bring. Without
    either, the first java in PATH."""
    if os.environ.get("JAVA_HOME"):
        home = Path(os.environ["JAVA_HOME"])
        release = home / "release"
        version = re.search(r'^JAVA_VERSION="(\d+)(?:\.(\d+))?', release.read_text(), re.M) \
            if release.is_file() else None
        if version:
            # "1.8.0" is Java 8.
            major = int(version.group(2) if version.group(1) == "1" else version.group(1))
            if major > MAXIMUM_JAVA:
                raise SystemExit("JAVA_HOME is Java {}, hvigor and the signing tool need {} or "
                                 "older. Unset it to use the JRE of the command-line tools, or "
                                 "set it to an older Java".format(major, MAXIMUM_JAVA))
        return home
    bundled = sdk / "tool/jre.app/Contents/Home"
    return bundled if (bundled / "bin/java").is_file() else None


def check_host_archiver() -> None:
    """Stop if the ar in PATH is GNU ar on macOS, such as the one of Homebrew's binutils.
    The host libraries it archives do not link there, which only shows deep into a build."""
    if platform.system() != "Darwin":
        return
    ar = shutil.which("ar")
    if not ar:
        return
    version = subprocess.run([ar, "--version"], capture_output=True, text=True).stdout
    if "GNU" in version:
        raise SystemExit("{} is GNU ar, whose host libraries do not link on macOS. Remove "
                         "{} from PATH".format(ar, Path(ar).parent))


def desktop_qt(qt: Path) -> Path:
    """The desktop Qt that the installer puts beside the Qt for HarmonyOS."""
    return qt.parent / ("macos" if platform.system() == "Darwin" else "gcc_64")


def qt_configure_arguments(qt: Path, host_path: Path, sdk_root: Path,
                           prefixes: list[Path | None], chainload: Path | None = None) -> list[str]:
    chainload = chainload or sdk_root / "native/build/cmake/ohos.toolchain.cmake"
    prefixes = [prefix for prefix in prefixes if prefix]
    arguments = ["-DCMAKE_TOOLCHAIN_FILE={}".format(qt / "lib/cmake/Qt6/qt.toolchain.cmake"),
                 "-DQT_CHAINLOAD_TOOLCHAIN_FILE={}".format(chainload),
                 "-DOHOS_SDK_ROOT={}".format(sdk_root),
                 "-DQT_HOST_PATH={}".format(host_path),
                 "-DQT_HOST_PATH_CMAKE_DIR={}".format(host_path / "lib/cmake")]
    if prefixes:
        arguments.append("-DQT_ADDITIONAL_PACKAGES_PREFIX_PATH={}".format(
            ";".join(str(prefix) for prefix in prefixes)))
    return arguments


def hvigor_environment(sdk: Path) -> dict:
    path = "{}:{}".format(sdk / "bin", os.environ["PATH"])
    # hvigor runs the first java in PATH.
    java = java_home(sdk)
    if java:
        path = "{}/bin:{}".format(java, path)
    return {"PATH": path}


def sdk_package(sdk: Path) -> dict:
    try:
        if sdk.is_file():
            with zipfile.ZipFile(sdk) as archive:
                package = archive.read("command-line-tools/sdk/default/sdk-pkg.json")
        else:
            package = (sdk / "sdk/default/sdk-pkg.json").read_bytes()
        return json.loads(package)["data"]
    except (OSError, KeyError, ValueError, zipfile.BadZipFile) as error:
        raise SystemExit("No command-line tools at {}: {}".format(sdk, error))


def sdk_version(sdk: Path) -> str:
    """The SDK version as build-profile.json5 names it.

    That is "6.1.0(23)" up to API 25 and "26.0.0" from API 26 on, and hvigor refuses
    the other notation.
    """
    package = sdk_package(sdk)
    if int(package["apiVersion"]) >= 26:
        return package["platformVersion"]
    return "{}({})".format(package["platformVersion"], package["apiVersion"])


def api_level(version: str) -> int:
    """The API level of a version as build-profile.json5 names it."""
    match = re.fullmatch(r"[\d.]+\((\d+)\)", version)
    return int(match.group(1)) if match else int(version.split(".")[0])


def check_sdk(qt: Path, sdk: Path) -> None:
    """Refuse an SDK older than the one the application template of Qt is compatible with.

    harmonydeployqt runs hvigor on the project as that template has it.
    """
    version = sdk_version(sdk)
    template = (qt / "src/harmonyos/templates/build-profile.json5").read_text()
    wanted = re.search(r'"compatibleSdkVersion"\s*:\s*"([^"]*)"', template)
    if wanted and api_level(version) < api_level(wanted.group(1)):
        raise SystemExit("{} needs SDK {} or later, {} is {}".format(qt, wanted.group(1),
                                                                     sdk, version))


def needed(readelf: Path, library: Path) -> list[str]:
    output = subprocess.run([str(readelf), "-d", str(library)], capture_output=True,
                            text=True).stdout
    return re.findall(r"\(NEEDED\).*\[(.*)\]", output)


def stage_libraries(project: Path, build: Path, search: list[Path], readelf: Path) -> None:
    """Every plugin, and every library the staged ones need, until none is missing.

    harmonydeployqt stages what the executable links, which leaves out every
    plugin, and the libraries the deployment settings knew about when the
    build was configured, which can be out of date. Nothing reports a library
    that is missing: what needs it stays unloaded, or the application dies
    before it can say anything.
    """
    plugins = build / "lib/qtcreator"
    for arch in sorted(project.glob("entry/libs/arm64*")):
        for library in list(plugins.glob("*.so")) + list(plugins.glob("plugins/*.so")):
            shutil.copy2(library, arch)
        added = True
        while added:
            added = False
            for library in sorted(arch.glob("*.so")):
                for name in needed(readelf, library):
                    if (arch / name).exists():
                        continue
                    for directory in search:
                        if (directory / name).exists():
                            shutil.copy2(directory / name, arch, follow_symlinks=True)
                            print("   {} needs {}, taken from {}".format(
                                library.name, name, directory))
                            added = True
                            break
        print("   {} libraries staged in {}".format(len(list(arch.glob("*.so"))), arch))


def adjust_project(project: Path, source: Path, bundle: str, arguments: list[str]) -> None:
    stage = project / ABILITY_STAGE
    block = ("  private static appArgs?: Array<string> = [\n"
             + "".join("    {},\n".format(", ".join("'{}'".format(part) for part in group))
                       for group in arguments) + "  ];\n")
    # Replaces the declaration the template has, or a block an earlier run wrote.
    text, count = re.subn(r"  private static appArgs\?: Array<string>(?:;|\s*=\s*\[.*?\];)\n",
                          lambda match: block, stage.read_text(), count=1, flags=re.S)
    if count != 1:
        raise SystemExit("No appArgs declaration to replace in {}".format(stage))
    stage.write_text(text)

    # The device installs a package only under the bundle name its profile is for.
    app = project / "AppScope/app.json5"
    app.write_text(re.sub(r'("bundleName"\s*:\s*")[^"]*(")',
                          lambda match: match.group(1) + bundle + match.group(2),
                          app.read_text(), count=1))

    # hvigor rejects a user_grant permission that does not say why it is needed.
    strings = project / "entry/src/main/resources/base/element/string.json"
    data = json.loads(strings.read_text())
    if not any(entry["name"] == "pasteboard_reason" for entry in data["string"]):
        data["string"].append({"name": "pasteboard_reason",
                               "value": "Copy and paste inside the editor"})
        strings.write_text(json.dumps(data, indent=4))

    module = project / "entry/src/main/module.json5"
    text = module.read_text()
    # The manifest has to name the native package, or signing refuses it and the device
    # does not find it.
    if '"hnpPackages"' not in text:
        text = re.sub(r'("module"\s*:\s*\{)',
                      lambda match: match.group(1) + '\n    "hnpPackages": [\n'
                      '      { "package": "qtctools.hnp", "type": "private" }\n    ],',
                      text, count=1)
    if "pasteboard_reason" not in text:
        text = text.replace(
            '{\n            "name": "ohos.permission.READ_PASTEBOARD"\n        }',
            '{\n            "name": "ohos.permission.READ_PASTEBOARD",\n'
            '            "reason": "$string:pasteboard_reason",\n'
            '            "usedScene": {\n                "abilities": [\n'
            '                    "QAbility"\n                ],\n'
            '                "when": "inuse"\n            }\n        }', 1)
    module.write_text(text)

    # Nothing else requests the permissions that the user grants.
    ability = project / ABILITY
    shutil.copy2(source / "share/qtcreator/harmonyos/qtcpermissions.ets", ability.parent)
    text = ability.read_text()
    if "qtcpermissions" not in text:
        call = "    qpa.handleAbilityOnWindowStageCreate(this, windowStage);\n"
        anchor = "import qpa from 'libqohos.so';\n"
        if text.count(call) != 1 or text.count(anchor) != 1:
            raise SystemExit("Cannot add the permission request to {}".format(ability))
        text = text.replace(anchor, anchor + "import UserGrantedPermissions from "
                                             "'./qtcpermissions';\n")
        text = text.replace(call, call + "    UserGrantedPermissions.requestWhenActive("
                                         "this.context, windowStage);\n")
        ability.write_text(text)


def add_native_package(hap: Path, build: Path, toolchain: Path | None, hnpcli: Path) -> None:
    extras = json.loads((build / "src/app/qtcreator-harmonyos-extras.json").read_text())
    files = [Path(name) for name in extras.get("native-package-files", [])]
    if not files and not toolchain:
        print("   nothing to put into a native package")
        return
    staging = build / "harmonyos-hnp"
    shutil.rmtree(staging, ignore_errors=True)
    tree = staging / "src"
    packed = staging / "package/hnp/arm64-v8a"
    (tree / "bin").mkdir(parents=True)
    packed.mkdir(parents=True)
    # A compiler is an installation rather than a file: clang finds its headers and its
    # runtime relative to the binary, and CMake its modules. So the tree goes in whole.
    if toolchain:
        shutil.copytree(toolchain, tree, symlinks=True, dirs_exist_ok=True)
    # Only "bin" is linked into /data/service/hnp, and the binaries' RUNPATH names it,
    # so the libraries go beside the binaries.
    for name in files:
        shutil.copy2(name, tree / "bin")
    # In the application's context the files belong to someone else, so 0770 means no
    # execute.
    for entry in (tree / "bin").iterdir():
        if not entry.is_symlink():
            entry.chmod(0o755)
    run([hnpcli, "pack", "-i", tree, "-o", packed, "-n", "qtctools", "-v", "1.0"])
    # hvigor packages no native package, so it goes in afterwards, before signing, which
    # covers the whole archive. Stored, as the device maps it.
    with zipfile.ZipFile(hap, "a", compression=zipfile.ZIP_STORED) as archive:
        present = set(archive.namelist())
        for directory in ["hnp/", "hnp/arm64-v8a/"]:
            if directory not in present:
                archive.writestr(zipfile.ZipInfo(directory), b"")
        for package in sorted(packed.iterdir()):
            archive.write(package, "hnp/arm64-v8a/" + package.name)
            print("   {} added to {}".format(package.name, hap.name))


def generated_project(build: Path, target: str) -> Path:
    """Where harmonydeployqt generates the HAP project of a target. Newer Qt versions name
    the directory in the deployment settings, earlier ones use harmonyos-build."""
    settings = build / "{}-harmony-deployment-settings.json".format(target)
    project = build / "harmonyos-build"
    if settings.is_file():
        named = json.loads(settings.read_text()).get("harmonyos-build-directory")
        if named:
            project = Path(named)
    # The caller may delete the project before harmonydeployqt generates it again.
    if not project.is_absolute() or build.resolve() not in project.resolve().parents:
        raise SystemExit("The HAP project {} is not below the build {}. A build that was "
                         "configured elsewhere, such as in a container, is packaged "
                         "there".format(project, build))
    return project


def copy_resources(share: Path, resources: Path) -> None:
    shutil.rmtree(resources, ignore_errors=True)
    shutil.copytree(share, resources, symlinks=True,
                    ignore=lambda directory, names: [
                        name for name in names
                        if Path(directory) == share / "harmonyos"
                        and name in DESKTOP_RUNNER_SOURCES])


def make_hap_project(cmake: str, build: Path, target_build: Path, target: str, sdk: Path,
                     hvigor_directory: Path, log: Path | None = None) -> Path:
    earlier_project = generated_project(target_build, target)
    if earlier_project.exists():
        shutil.rmtree(earlier_project)
    hvigor = without_daemon(sdk / "bin/hvigorw", hvigor_directory)
    run([cmake, "--build", build, "--target", target + "_make_hap"],
        env=dict(hvigor_environment(sdk), QT_HARMONYOS_HVIGOR=str(hvigor)), log=log)
    return existing_project(target_build, target)


def assemble_hap(sdk: Path, project: Path, log: Path | None = None,
                 options: list[str] | None = None) -> Path:
    run([sdk / "bin/hvigorw", "assembleHap", "--no-daemon"] + (options or []), cwd=project,
        env=hvigor_environment(sdk), log=log)
    packages = sorted(project.glob("entry/build/default/outputs/default/*.hap"))
    if not packages:
        raise SystemExit("hvigor wrote no package in {}".format(project))
    return packages[0]


def existing_project(build: Path, target: str) -> Path:
    """The HAP project of a target, once harmonydeployqt generated it."""
    project = generated_project(build, target)
    if not project.is_dir():
        raise SystemExit("harmonydeployqt did not generate the HAP project {}".format(project))
    return project


def without_daemon(hvigor: Path, directory: Path) -> Path:
    """An hvigorw for harmonydeployqt, which has no option to run hvigor without its daemon.
    A daemon outlives the project it was started in, which a rerun replaces, and is not
    always reachable when the build connects to it."""
    directory.mkdir(parents=True, exist_ok=True)
    wrapper = directory / "hvigorw"
    wrapper.write_text("#!/bin/sh\nexec {} \"$@\" --no-daemon\n".format(shlex.quote(str(hvigor))))
    wrapper.chmod(0o755)
    return wrapper


def profile_contents(profile: Path) -> dict:
    """The JSON a signing profile carries, which the .p7b holds as it is."""
    data = profile.read_bytes()
    start = data.find(b'{"')
    try:
        contents, _ = json.JSONDecoder().raw_decode(data[max(start, 0):].decode("utf-8",
                                                                                 "replace"))
    except ValueError:
        raise SystemExit("Cannot read the signing profile {}".format(profile))
    return contents


def has_mcp_options(args: argparse.Namespace) -> bool:
    return args.mcp_port is not None or args.mcp_token_file is not None


def check_profile(profile: Path, bundle: str, with_mcp_options: bool) -> None:
    """Stops on a profile that does not fit the bundle, is neither for debug nor for release,
    or is for release while the MCP options are given."""
    contents = profile_contents(profile)
    # A device refuses a package whose profile is for another bundle.
    named = contents.get("bundle-info", {}).get("bundle-name")
    if named != bundle:
        raise SystemExit("The signing profile {} is for the bundle {}, not for {}".format(
            profile, named, bundle))
    profile_type = contents.get("type")
    # A misread type would let the MCP options into a release package.
    if profile_type not in ["debug", "release"]:
        raise SystemExit("The signing profile {} has the type {}, neither debug nor "
                         "release".format(profile, profile_type))
    if profile_type == "release" and with_mcp_options:
        raise SystemExit("The signing profile {} is for release, and the MCP options put "
                         "the token where everyone on the device can read it. Leave out "
                         "--mcp-port and --mcp-token-file".format(profile))


def permission_definitions(toolchains: Path) -> list[dict]:
    definitions = toolchains / "lib" / "PermissionDefinitions.json"
    try:
        return json.loads(definitions.read_text())["definePermissions"]
    except (OSError, ValueError, KeyError) as error:
        raise SystemExit("Cannot read the permissions of {}: {}".format(definitions, error))


def restricted_permissions(toolchains: Path) -> set[str]:
    return {permission["name"] for permission in permission_definitions(toolchains)
            if permission.get("availableLevel") != "normal"}


def granted_permissions(toolchains: Path) -> set[str]:
    return {permission["name"] for permission in permission_definitions(toolchains)
            if permission.get("availableLevel") == "normal"
            and permission.get("grantMode") == "system_grant"}


def check_profile_acls(profile: Path, module: Path, toolchains: Path) -> None:
    """A device refuses a package that requests a permission above the "normal" level
    which its profile does not allow, with error 9568289."""
    restricted = restricted_permissions(toolchains)
    requested = set(re.findall(r'"name"\s*:\s*"(ohos\.permission\.[\w.]+)"',
                               module.read_text()))
    allowed = set(profile_contents(profile).get("acls", {}).get("allowed-acls", []))
    missing = sorted((requested & restricted) - allowed)
    if missing:
        raise SystemExit("The package requests {}, which the signing profile {} does not "
                         "allow in its ACLs".format(", ".join(missing), profile))


def sign(hap: Path, output: Path, toolchains: Path, args: argparse.Namespace,
         environment: dict) -> None:
    password = args.keystore_password_file.read_text().strip()
    command = ["java", "-jar", toolchains / "lib/hap-sign-tool.jar", "sign-app",
               "-mode", "localSign", "-signAlg", "SHA256withECDSA", "-signCode", "1",
               "-keyAlias", args.key_alias, "-keyPwd", password, "-keystorePwd", password,
               "-keystoreFile", args.keystore, "-appCertFile", args.certificate,
               "-profileFile", args.profile, "-inFile", hap, "-outFile", output]
    shown = [part if part != password else "<from {}>".format(args.keystore_password_file.name)
             for part in command]
    run(command, env=environment, shown=shown)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", type=absolute, required=True,
                        help="the build of Qt Creator for HarmonyOS, as build_creator.py makes")
    parser.add_argument("--qt", type=absolute, required=True,
                        help="the Qt for HarmonyOS it was built against")
    parser.add_argument("--packages", type=absolute,
                        help="prefix of the libraries a Qt for HarmonyOS needs at run time")
    parser.add_argument("--sdk", type=absolute, required=True,
                        help="HarmonyOS command-line-tools directory")
    parser.add_argument("--toolchain", type=absolute,
                        help="toolchain tree from build_device_toolchain.py, for building on "
                             "the device")
    parser.add_argument("--source", type=absolute,
                        help="Qt Creator sources, this checkout by default")
    parser.add_argument("--bundle", default=BUNDLE,
                        help="bundle name, the one the signing profile is for, %(default)s "
                             "by default")
    parser.add_argument("--output", type=absolute,
                        help="the package to write, qtcreator.hap in the build by default")
    parser.add_argument("--profile", type=absolute, help="signing profile, .p7b")
    parser.add_argument("--certificate", type=absolute, help="signing certificate, .cer")
    parser.add_argument("--keystore", type=absolute, help="keystore with the key, .p12")
    parser.add_argument("--key-alias", help="alias of the key in the keystore")
    parser.add_argument("--keystore-password-file", type=absolute,
                        help="file holding the passphrase of the keystore and the key")
    parser.add_argument("--mcp-port", type=port,
                        help="start the MCP server on this port, with its ui_* tools on. "
                             "For development packages")
    parser.add_argument("--mcp-token-file", type=absolute,
                        help="file with the token the MCP server requires. Everyone on the "
                             "device can read the launch arguments it goes into. Without it, "
                             "the token beside the package is used, or a new one is "
                             "written there")
    parser.add_argument("--load-all", action="store_true",
                        help="load every plugin, including those that are off by default")
    args = parser.parse_args()

    signing = [args.profile, args.certificate, args.keystore, args.key_alias,
               args.keystore_password_file]
    if any(signing) and not all(signing):
        raise SystemExit("Signing needs --profile, --certificate, --keystore, --key-alias "
                         "and --keystore-password-file")
    if args.profile:
        check_profile(args.profile, args.bundle, with_mcp_options=has_mcp_options(args))
    application_build = args.build / "src/app"
    output = args.output or application_build / ("qtcreator.hap" if args.keystore
                                                 else "qtcreator-unsigned.hap")
    openharmony = openharmony_path(args.sdk)
    toolchains = openharmony / "toolchains"
    readelf = openharmony / "native/llvm/bin/llvm-readelf"
    environment = hvigor_environment(args.sdk)

    check_sdk(args.qt, args.sdk)

    project = make_hap_project("cmake", args.build, application_build, APPLICATION, args.sdk,
                               args.build / "hvigor", log=args.build / "make-hap.log")

    resources = project / "entry/src/main/resources/resfile/qtcreator"
    copy_resources(args.build / "share/qtcreator", resources)
    for plugin in UNSUPPORTED_LUA_PLUGINS:
        shutil.rmtree(resources / "lua-plugins" / plugin, ignore_errors=True)

    source = args.source or Path(__file__).resolve().parents[2]
    arguments = [["-pluginpath", DEVICE_PLUGINS], ["-resourcepath", DEVICE_RESOURCES]]
    if args.load_all:
        arguments.append(["-load", "all"])
    # The install settings are the defaults the user settings fall back to, so what a
    # user chooses in About Plugins still wins.
    settings = ["[Plugins]\n",
                "ForceEnabled={}\n".format(", ".join(ENABLED_PLUGINS)),
                "Ignored={}\n".format(", ".join(DISABLED_PLUGINS))]
    if args.mcp_port is not None:
        arguments.append(["-load", "McpServer", "-mcp-port", str(args.mcp_port)])
        # The ui_* tools are on from the first run.
        tools = set()
        for file in (source / "src/plugins/mcpserver").glob("*.cpp"):
            tools |= set(re.findall(r'\.name\("(ui_[a-z_]*)"\)', file.read_text()))
        settings.append("[McpServer]\n")
        settings += ["EnabledTools\\{}=true\n".format(tool) for tool in sorted(tools)]
    (resources / "QtProject").mkdir(exist_ok=True)
    (resources / "QtProject/QtCreator.ini").write_text("".join(settings))
    token_file = None
    if args.mcp_token_file is not None:
        arguments.append(["-mcp-token", args.mcp_token_file.read_text().strip()])
    elif args.mcp_port is not None:
        # The server would make up a token of its own on every start, which no client knows.
        # A rebuilt package keeps the token of the earlier one, so its clients still work.
        token_file = output.with_suffix(".mcp-token")
        token = token_file.read_text().strip() if token_file.is_file() else ""
        if not token:
            token = secrets.token_hex(24)
            descriptor = os.open(token_file, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(descriptor, "w") as file:
                file.write(token + "\n")
        arguments.append(["-mcp-token", token])

    search = [args.build / "lib/qtcreator", args.build / "lib/qtcreator/plugins",
              args.qt / "lib"]
    if args.packages:
        search.append(args.packages / "lib")
    stage_libraries(project, args.build, search, readelf)
    adjust_project(project, source, args.bundle, arguments)
    if args.profile:
        check_profile_acls(args.profile, project / "entry/src/main/module.json5", toolchains)

    hap = assemble_hap(args.sdk, project, args.build / "hvigor.log")
    add_native_package(hap, args.build, args.toolchain, toolchains / "hnpcli")

    if not args.keystore:
        shutil.copy2(hap, output)
        print("\nPackaged Qt Creator unsigned as {}".format(output))
    else:
        sign(hap, output, toolchains, args, environment)
        print("\nPackaged and signed Qt Creator as {}".format(output))
    if token_file:
        print("The MCP server requires the token in {}".format(token_file))
    return 0


if __name__ == "__main__":
    sys.exit(main())
