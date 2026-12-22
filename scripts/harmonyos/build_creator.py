#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Cross-build Qt Creator for a HarmonyOS device, against the installer's Qt.

The SDK's clang 15 miscompiles the coroutines of Utils::Result, so this builds
with an upstream clang instead, 21 by default. That one knows the
aarch64-linux-ohos target, and takes everything else from the SDK: the sysroot,
libc++ and the compiler runtime. Three things are not obvious:

- clang needs a resource directory of its own version for its headers, or the
  NEON intrinsics fail, but the OHOS compiler runtime exists only in the SDK's.
  The build gets a merged one.
- Qt derives the SDK location from the compiler path, which no longer points
  into the SDK, so the toolchain file sets OHOS_NDK_ROOT.
- QmlDesigner and what only it uses need std::ranges, which the SDK's
  libc++ 15 lacks.

Packaging and signing are not done here.
"""

from __future__ import annotations

import argparse
import os
import platform
import shutil
import sys
from pathlib import Path

from build_device_toolchain import DEVICE_CLANGD_BIN
from build_hap import (absolute, clang_version, desktop_qt, openharmony_path,
                       qt_configure_arguments, run, sdk_version)

# Plugins that Qt Creator on HarmonyOS leaves out. Not CodePaster, which it does not support
# either: VcsBase recommends it, and the configure step fails if a recommended plugin is
# not built.
UNSUPPORTED_PLUGINS = [
    # Other target platforms and devices.
    "Android", "BareMetal", "Boot2Qt", "DevContainerPlugin", "Docker", "Ios", "McuSupport",
    "Qnx", "QtApplicationManagerIntegration", "SafeRenderer", "WebAssembly", "Zephyr",
    # Build systems and languages without tools on HarmonyOS.
    "Ant", "Dotnet", "Gradle", "Java", "Nim", "Python", "QbsProjectManager", "Swift",
    # Version control systems without clients on HarmonyOS.
    "Bazaar", "ClearCase", "CVS", "Fossil", "Mercurial", "Perforce", "Subversion",
    # Tools and services without a HarmonyOS version.
    "Axivion", "Coco", "Copilot", "IncrediBuild", "Ripgrep", "SilverSearcher",
    "Squish", "Valgrind",
    # Not in the feature set of Qt Creator on HarmonyOS.
    "QDoc",
]

CONFIGURE_ARGUMENTS = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DWITH_TESTS=OFF",
    "-DBUILD_WITH_PCH=OFF",
    "-DBUILD_PLUGIN_QMLDESIGNER=OFF",
    "-DBUILD_LIBRARY_QMLDESIGNERCORE=OFF",
    "-DBUILD_LIBRARY_QMLDESIGNERUTILS=OFF",
    "-DBUILD_LIBRARY_QMLPUPPETCOMMUNICATION=OFF",
    "-DBUILD_EXECUTABLE_QMLPUPPET=OFF",
    "-DBUILD_LIBRARY_SQLITE=OFF",
    "-DBUILD_LIBRARY_SQLITEINTERNAL=OFF",
    "-DBUILD_LIBRARY_ASTCHECK=OFF",
    # Where Qt Creator looks for clangd, which the package carries.
    "-DLLVM_TOOLS_BINARY_DIR={}".format(DEVICE_CLANGD_BIN),
] + ["-DBUILD_PLUGIN_{}=OFF".format(name.upper()) for name in UNSUPPORTED_PLUGINS]

TOOLCHAIN = """\
include("{openharmony}/native/build/cmake/ohos.toolchain.cmake")

set(OHOS_NDK_ROOT "{openharmony}/native")

set(CMAKE_C_COMPILER "{llvm}/bin/clang")
set(CMAKE_CXX_COMPILER "{llvm}/bin/clang++")

string(APPEND CMAKE_C_FLAGS " -resource-dir={resource_dir}")
string(APPEND CMAKE_CXX_FLAGS
       " -nostdinc++ -isystem {libcxx} -resource-dir={resource_dir}")
foreach(_kind EXE SHARED MODULE)
  string(APPEND CMAKE_${{_kind}}_LINKER_FLAGS
         " -B{lld} -fuse-ld=lld -L{libs} -rtlib=compiler-rt -unwindlib=libunwind")
endforeach()
"""


def unresolved(path: str) -> Path:
    """An absolute path that keeps its symbolic links, so that Homebrew's opt/llvm@21 stays
    beside opt/lld@21 rather than becoming a version directory in the Cellar."""
    return Path(path).expanduser().absolute()


def only_directory(pattern: str, parent: Path) -> Path:
    found = sorted(parent.glob(pattern))
    if len(found) != 1:
        raise SystemExit("Expected one {} in {}, found {}".format(pattern, parent, len(found)))
    return found[0]


def default_llvm() -> Path:
    """LLVM 21 as the host packages it: Debian's llvm-21, or Homebrew's llvm@21."""
    if platform.system() == "Darwin":
        homebrew = os.environ.get("HOMEBREW_PREFIX") or (
            "/opt/homebrew" if platform.machine() == "arm64" else "/usr/local")
        return Path(homebrew) / "opt" / "llvm@21"
    return Path("/usr/lib/llvm-21")


def lld_directory(llvm: Path) -> Path:
    """Where ld.lld is: in the LLVM installation, or for Homebrew's llvm@21, which comes
    without it, in lld@21 beside it."""
    candidates = [llvm / "bin"]
    if llvm.name.startswith("llvm"):
        candidates.append(llvm.parent / ("lld" + llvm.name[len("llvm"):]) / "bin")
    for directory in candidates:
        if (directory / "ld.lld").is_file():
            return directory
    raise SystemExit("No ld.lld in {}\nOn macOS: brew install lld@21"
                     .format(" or ".join(str(directory) for directory in candidates)))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qt", type=absolute, required=True,
                        help="the installer's Qt for HarmonyOS, such as "
                             "~/Qt/6.12.1/harmonyos_arm64_v8a")
    parser.add_argument("--host-path", type=absolute,
                        help="desktop Qt of the same version, \"gcc_64\" (\"macos\" on "
                             "macOS) beside --qt by default")
    parser.add_argument("--sdk", type=absolute, required=True,
                        help="HarmonyOS SDK, either a command-line-tools directory or the "
                             "\"openharmony\" one inside it")
    parser.add_argument("--clang-version",
                        help="version of the SDK's clang resource directory to link "
                             "(default: the newest)")
    parser.add_argument("--packages", type=absolute,
                        help="prefix that install_third_party.py installed into, for "
                             "packaging the libraries Qt needs at run time")
    parser.add_argument("--llvm", type=unresolved, default=default_llvm(),
                        help="LLVM installation with clang, and lld in it or, as with "
                             "Homebrew, beside it, %(default)s by default")
    parser.add_argument("--source", type=absolute,
                        help="Qt Creator sources, this checkout by default")
    parser.add_argument("--path", type=absolute, required=True,
                        help="build directory")
    parser.add_argument("--cmake", default="cmake",
                        help="CMake to configure with, taken from PATH by default")
    parser.add_argument("--jobs", type=int, help="parallel build jobs")
    parser.add_argument("cmake_arguments", nargs="*",
                        help="further CMake arguments, after a \"--\"")
    args = parser.parse_args()

    source = args.source or Path(__file__).resolve().parents[2]
    host_path = args.host_path or desktop_qt(args.qt)
    if not (host_path / "lib" / "cmake").is_dir():
        raise SystemExit("No desktop Qt at {}".format(host_path))
    if not (args.llvm / "bin" / "clang++").is_file():
        raise SystemExit("No clang++ in {}/bin\nOn macOS: brew install llvm@21"
                         .format(args.llvm))
    lld = lld_directory(args.llvm)
    # Rather than after the configure step, which takes a while.
    if not shutil.which("go"):
        raise SystemExit("No Go compiler in PATH, which the CmdBridge of Qt Creator needs\n"
                         "On macOS: brew install go")
    openharmony = openharmony_path(args.sdk)
    native = openharmony / "native"

    # The resource directory and the toolchain file depend on nothing in the
    # build directory, but live there so that one directory is all there is.
    resource_dir = args.path / "ohos-resource-dir"
    shutil.rmtree(resource_dir, ignore_errors=True)
    (resource_dir / "lib").mkdir(parents=True)
    (resource_dir / "include").symlink_to(only_directory("lib/clang/*/include", args.llvm))
    (resource_dir / "lib" / "aarch64-linux-ohos").symlink_to(
        native / "llvm/lib/clang" / clang_version(native, args.clang_version)
        / "lib/aarch64-linux-ohos")

    toolchain = args.path / "ohos-upstream-clang.toolchain.cmake"
    toolchain.write_text(TOOLCHAIN.format(
        openharmony=openharmony, llvm=args.llvm, lld=lld,
        resource_dir=resource_dir,
        libcxx=native / "llvm/include/libcxx-ohos/include/c++/v1",
        libs=native / "llvm/lib/aarch64-linux-ohos"))

    command = ([args.cmake, "-S", source, "-B", args.path, "-GNinja"]
               + qt_configure_arguments(args.qt, host_path, openharmony, [args.packages],
                                        toolchain)
               # Qt 6.12.1 defaults to the SDK version in the notation of API 25,
               # which hvigor refuses from API 26 on.
               + ["-DQTC_HARMONYOS_TARGET_SDK_VERSION={}".format(sdk_version(args.sdk))]
               + CONFIGURE_ARGUMENTS)
    run(command + args.cmake_arguments)

    # A build directory configured before keeps the libraries of the plugins it built,
    # and build_hap.py packages every plugin library it finds.
    for name in UNSUPPORTED_PLUGINS:
        (args.path / "lib/qtcreator/plugins" / "lib{}.so".format(name)).unlink(
            missing_ok=True)

    command = [args.cmake, "--build", args.path]
    if args.jobs:
        command += ["--parallel", str(args.jobs)]
    run(command)

    print("\nBuilt Qt Creator for HarmonyOS in {}".format(args.path))
    return 0


if __name__ == "__main__":
    sys.exit(main())
