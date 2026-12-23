#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Lay out the toolchain that Qt Creator's package carries for building on the device.

Qt Creator running on a HarmonyOS device builds with what its package brings
in qtctools.hnp: clang, lld, cmake and ninja, the sysroot and the libc++ of
the device-hosted native SDK, bmake as the make that runs qmake's Makefiles,
and lldb with the Python it embeds, beside the lldb-server of the SDK given
as --sdk, and es2abc, restool, the packing tool and the signer of the
device-hosted SDK, which make an application package without hvigor. For the
code model it brings clangd, which the SDKs have only in a version that is too
old for Qt Creator.

The device-hosted native SDK is the "native" directory of the command-line
tools for HarmonyOS hosts. Without --device-sdk, those are downloaded in a
pinned version. It has no make and no lldb with Python, so those are
cross-built here with the clang of the SDK given as --sdk:

- bmake, from its release tarball.
- CPython 3.10, which lldb embeds, cross-built against a host build of the
  same version. Its extension modules have to name libpython themselves,
  because the musl of OpenHarmony does not let a module that is loaded later
  reach the symbols of a libpython loaded as a dependency.
- lldb 15 from llvm-project, with the patch in patches/lldb-ohos.patch: a
  platform plugin that answers only when asked for by name, and a fix for the
  Python file handles on musl. Its table generators and SWIG 4.0.2 are built
  for the host first.

clangd and its headers come from the LLVM that OpenHarmony builds for its
devices. Its archive stays in the work path, so that a later run does not
download it again. With --clangd-repository, clangd is cross-built from that
llvm-project repository instead.

All other sources are pinned downloads. The work trees stay in --work-path and a
later run reuses whatever is already built. The toolchain goes into --path,
which is replaced.

Building needs cmake, ninja, patchelf, patch, a host C and C++ compiler and
make, and git for --clangd-repository.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Callable, NamedTuple

from build_hap import DEVICE_TRIPLE, check_host_archiver, clang_version, lldb_server

HERE = Path(__file__).resolve().parent

DEVICE_PREFIX = "/data/app/qtctools.org/qtctools_1.0"
# Beside another clang, Qt Creator would give clangd the headers of that one.
CLANGD_DIRECTORY = "clangd"
DEVICE_CLANGD_BIN = "{}/{}/bin".format(DEVICE_PREFIX, CLANGD_DIRECTORY)
TRIPLE = DEVICE_TRIPLE

SOURCES = {
    "bmake": ("https://www.crufty.net/ftp/pub/sjg/bmake-20260912.tar.gz",
              "b6bd32964cbe451be2838822c9d200b7c7e76a2a5947c03feb71dc6bd72988bd",
              "bmake"),
    "python": ("https://www.python.org/ftp/python/3.10.14/Python-3.10.14.tgz",
               "cefea32d3be89c02436711c95a45c7f8e880105514b78680c14fe76f5709a0f6",
               "Python-3.10.14"),
    "swig": ("https://downloads.sourceforge.net/project/swig/swig/swig-4.0.2/"
             "swig-4.0.2.tar.gz",
             "d53be9730d8d58a16bf0cbd1f8ac0c0c3e1090573168bfa151b01eb47fa906fc",
             "swig-4.0.2"),
    "llvm": ("https://github.com/llvm/llvm-project/archive/"
             "7283f48a05de46fe8721ee6c29b1b6427e7d1a33.tar.gz",
             "40502d31d75b40d856127ba063bff710b51a3599614dc8e7379b6a07e7428157",
             "llvm-project-7283f48a05de46fe8721ee6c29b1b6427e7d1a33"),
}

DEVICE_SDK = ("https://hunyuan.ci.qt.io/huawei_download/commandlinetools/"
              "commandline-tools-harmonyos-26.0.0.201.tar.gz",
              "60929c00ae486cc038ea48145497ad34dbd4ac6a25c3f2fa895ce74afb4607f5")
DEVICE_SDK_API_LEVEL = 26
DEVICE_OPENHARMONY = "command-line-tools/sdk/default/openharmony"
DEVICE_NATIVE = DEVICE_OPENHARMONY + "/native"
GIVE_DEVICE_SDK = ("Give the command-line tools for HarmonyOS hosts, which carry the "
                   "packaging tools beside the native SDK.")

PACKAGING_TOOLS = {
    "es2abc": "ets/build-tools/ets-loader/bin/ark/build/bin/es2abc",
    "restool": "toolchains/restool",
    "ohos_packing_tool": "toolchains/lib/ohos_packing_tool",
    "hap-sign-tool": "toolchains/lib/hap-sign-tool",
}

CLANGD_ARCHIVE = ("https://repo.huaweicloud.com/openharmony/compiler/clang/21-313823/"
                  "ohos_arm64/clang_ohos-arm64-313823-20261128.tar.gz",
                  "de337895bcdefb1a3888d957b058aa3f0ca37ee932049355d90c3da726cd02f9")
CLANGD_ARCHIVE_ROOT = "clang_ohos-arm64-313823-20261128"
CLANGD_ARCHIVE_VERSION = 21
# What the clangd in the archive is built from.
CLANGD_REPOSITORY = "https://gitcode.com/openharmony/third_party_llvm-project.git"
CLANGD_REVISION = "313823bbef7c3122a26c6a937fd380d4619d7309"
# The oldest that Qt Creator uses.
CLANGD_MINIMUM_VERSION = 17

PYTHON = "python3.10"

# CPython's configure cannot run test programs for another host.
PYTHON_CONFIG_SITE = """\
ac_cv_file__dev_ptmx=no
ac_cv_file__dev_ptc=no
ac_cv_buggy_getaddrinfo=no
ac_cv_header_libintl_h=no
"""

# CPython's configure rejects a compiler whose --print-multiarch disagrees with the
# triplet it derives from the predefined macros, so that query answers empty.
CLANG_WRAPPER = """\
#!/bin/sh
for a in "$@"; do [ "$a" = "--print-multiarch" ] && exit 0; done
exec "{clang}" --target={triple} --sysroot="{sysroot}" "$@"
"""

# Not needed for running lldb's scripts.
PYTHON_EXCLUDED = {"test", "idlelib", "lib2to3", "tkinter", "turtledemo", "ensurepip",
                   "pydoc_data"}

LLVM_TARGET_ARGUMENTS = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_SYSTEM_NAME=Linux",
    "-DCMAKE_SYSTEM_PROCESSOR=aarch64",
    "-DLLVM_TARGETS_TO_BUILD=AArch64",
    "-DLLVM_DEFAULT_TARGET_TRIPLE={}".format(TRIPLE),
    "-DLLVM_HOST_TRIPLE=aarch64-unknown-linux-musl",
    "-DLLVM_ENABLE_ASSERTIONS=OFF",
    "-DLLVM_INCLUDE_TESTS=OFF",
    "-DLLVM_INCLUDE_BENCHMARKS=OFF",
    "-DLLVM_INCLUDE_EXAMPLES=OFF",
    "-DLLVM_ENABLE_TERMINFO=OFF",
    "-DLLVM_ENABLE_ZLIB=OFF",
    "-DLLVM_ENABLE_ZSTD=OFF",
    "-DLLVM_ENABLE_LIBXML2=OFF",
    "-DLLVM_ENABLE_LIBEDIT=OFF",
]

LLDB_TARGET_ARGUMENTS = [
    "-DCMAKE_CXX_FLAGS=-include cstdint",
    "-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -Wl,-rpath,{}/lib".format(DEVICE_PREFIX),
    "-DCMAKE_INSTALL_PREFIX={}".format(DEVICE_PREFIX),
    "-DLLVM_ENABLE_PROJECTS=clang;lldb",
    "-DLLDB_ENABLE_CURSES=OFF",
    "-DLLDB_ENABLE_LIBEDIT=OFF",
    "-DLLDB_ENABLE_LZMA=OFF",
    "-DLLDB_ENABLE_LUA=OFF",
    "-DLLDB_ENABLE_LIBXML2=OFF",
    "-DLLDB_ENABLE_PYTHON=ON",
    "-DLLDB_PYTHON_RELATIVE_PATH=lib/{}/site-packages".format(PYTHON),
    "-DLLDB_PYTHON_EXE_RELATIVE_PATH=bin/{}".format(PYTHON),
    "-DLLDB_PYTHON_EXT_SUFFIX=.so",
]

# LLVM builds the table generators for the host itself, in a build tree of their own.
# Those of LLVM 17 and 18 miss the header with GCC 15.
CLANGD_TARGET_ARGUMENTS = [
    "-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++",
    "-DLLVM_ENABLE_PROJECTS=clang;clang-tools-extra",
    "-DCROSS_TOOLCHAIN_FLAGS_NATIVE=-DCMAKE_C_COMPILER=cc;-DCMAKE_CXX_COMPILER=c++;"
    "-DCMAKE_CXX_FLAGS=-include cstdint",
]

RUNTIME_HEADERS = ["compiler-rt/include", "openmp/runtime/src/include"]
# What the CMake files of LLVM's OpenMP set in the headers.
OPENMP_VALUES = {
    "LIBOMP_VERSION_MAJOR": "5",
    "LIBOMP_VERSION_MINOR": "0",
    "LIBOMP_VERSION_BUILD": "20140926",
    "LIBOMP_BUILD_DATE": "No_Timestamp",
}


class Clangd(NamedTuple):
    executable: Path
    version: int
    headers: Path
    license: Path


def absolute(path: str) -> Path:
    return Path(path).expanduser().resolve()


def clangd_repository(value: str) -> str:
    """For argparse: a repository in a directory, absolute, or an address without credentials."""
    if value.startswith("https://") and "@" not in value:
        return value
    directory = absolute(value)
    # Not the ".git" file of a linked worktree, whose repository is somewhere else.
    for repository in [directory / ".git", directory]:
        if (repository / "HEAD").is_file() and (repository / "objects").is_dir():
            return str(directory)
    # Without the value, which can have credentials.
    raise argparse.ArgumentTypeError("neither the directory of a git repository, which a linked "
                                     "worktree is not, nor an https address without credentials")


def add_clangd_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--clangd-repository", type=clangd_repository,
                        help="llvm-project repository to build clangd from, a directory or an "
                             "address such as {}, instead of taking the one that OpenHarmony "
                             "builds".format(CLANGD_REPOSITORY))
    parser.add_argument("--clangd-revision",
                        help="branch, tag or full commit hash in --clangd-repository "
                             "(default: {}, the commit in the repository above that "
                             "OpenHarmony builds its clangd from)".format(CLANGD_REVISION))


def check_clangd_arguments(args: argparse.Namespace) -> None:
    if args.clangd_revision and not args.clangd_repository:
        raise SystemExit("--clangd-revision needs --clangd-repository")


def run(command: list, cwd: Path | None = None, env: dict | None = None,
        log: Path | None = None) -> None:
    command = [str(part) for part in command]
    print("+ {}".format(" ".join(command)), flush=True)
    environment = dict(os.environ)
    # A CCACHE_PREFIX of icecc makes every compiler call go through a launcher
    # that cannot reach the cross compiler.
    environment.pop("CCACHE_PREFIX", None)
    environment.update(env or {})
    if log:
        with open(log, "a") as output:
            result = subprocess.run(command, cwd=cwd, env=environment, stdout=output,
                                    stderr=subprocess.STDOUT)
    else:
        result = subprocess.run(command, cwd=cwd, env=environment)
    if result.returncode != 0:
        raise SystemExit("{} failed{}".format(Path(command[0]).name,
                                              ", see {}".format(log) if log else ""))


def openharmony_path(sdk: Path) -> Path:
    """The "openharmony" directory inside whatever the SDK argument points at."""
    for candidate in ["sdk/default/openharmony", "default/openharmony", "openharmony", ""]:
        root = sdk / candidate if candidate else sdk
        if (root / "native" / "sysroot").is_dir():
            return root
    raise SystemExit("No OpenHarmony SDK with a native/sysroot under {}".format(sdk))


def retrieve(url: str, target: Path) -> None:
    """Download, waiting out rate limits and server errors.

    GitHub answers 429 to archive downloads when it gets too many, which would
    otherwise end a run that has been building for an hour. The mirror of
    OpenHarmony answers 403 to the name that Python gives itself.
    """
    opener = urllib.request.build_opener()
    opener.addheaders = [("User-Agent", "qt-creator-build")]
    urllib.request.install_opener(opener)
    attempts = 6
    for attempt in range(1, attempts + 1):
        try:
            urllib.request.urlretrieve(url, str(target))
            return
        except urllib.error.HTTPError as error:
            if attempt == attempts or (error.code != 429 and error.code < 500):
                raise
            after = error.headers.get("Retry-After", "")
            wait = int(after) if after.isdigit() else 30 * 2 ** (attempt - 1)
            reason = "HTTP {}".format(error.code)
        except urllib.error.URLError as error:
            if attempt == attempts:
                raise
            wait = 30 * 2 ** (attempt - 1)
            reason = str(error.reason)
        wait = min(wait, 600)
        print("Download failed ({}), trying again in {} s".format(reason, wait), flush=True)
        time.sleep(wait)


def download(url: str, sha256: str, work: Path) -> Path:
    """Download a pinned archive, once, and check it."""
    archive = work / "downloads" / url.rsplit("/", 1)[1]
    if not archive.is_file():
        archive.parent.mkdir(parents=True, exist_ok=True)
        print("Downloading {}".format(url), flush=True)
        partial = archive.with_name(archive.name + ".part")
        retrieve(url, partial)
        partial.rename(archive)
    if file_sha256(archive) != sha256:
        raise SystemExit("Checksum mismatch for {}".format(archive))
    return archive


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as data:
        for chunk in iter(lambda: data.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def source(name: str, work: Path) -> Path:
    """Download and unpack a pinned source tarball, once."""
    url, sha256, directory = SOURCES[name]
    unpacked = work / "src" / directory
    if unpacked.is_dir():
        return unpacked
    archive = download(url, sha256, work)
    staging = work / "src" / (directory + ".unpacking")
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True)
    with tarfile.open(archive) as tar:
        tar.extractall(staging, filter="tar")
    (staging / directory).rename(unpacked)
    staging.rmdir()
    return unpacked


def native_api_level(native: Path) -> int:
    return int(json.loads((native / "oh-uni-package.json").read_text())["apiVersion"])


def check_api_levels(host_api: int, device_api: int) -> None:
    if host_api != device_api:
        raise SystemExit("The HarmonyOS SDK is API {}, the device-hosted one API {}. Give "
                         "both of the same API level".format(host_api, device_api))


def device_sdk_api_level(device_sdk: Path | None) -> int | None:
    if not device_sdk:
        return DEVICE_SDK_API_LEVEL
    if device_sdk.is_dir():
        return native_api_level(given_sdk_root(device_sdk) / "native")
    return None


def has_clang(native: Path) -> bool:
    return (native / "llvm" / "bin" / "clang").is_file()


def sdk_problem(sdk_root: Path) -> str:
    native = sdk_root / "native"
    if native.is_symlink():
        return "{} is a link".format(native)
    if not has_clang(native):
        return "{} has no llvm/bin/clang".format(native)
    for name, path in PACKAGING_TOOLS.items():
        tool = sdk_root / path
        if not tool.is_file():
            return "{} has no {}".format(sdk_root, path)
        if tool.is_symlink() or sdk_root.resolve() not in tool.resolve().parents:
            return "{} of {} is a link or lies outside it".format(name, sdk_root)
    return stray_link(native)


def stray_link(root: Path) -> str:
    resolved_root = root.resolve()

    def unreadable(error: OSError) -> None:
        raise SystemExit("Cannot check {}: {}".format(root, error))

    for directory, names, files in os.walk(root, onerror=unreadable):
        for entry in names + files:
            link = Path(directory) / entry
            if not link.is_symlink():
                continue
            try:
                target = link.resolve(strict=True)
            except (OSError, RuntimeError):
                return "{} leads nowhere".format(link)
            if target != resolved_root and resolved_root not in target.parents:
                return "{} links out of {}".format(link, root)
            directory_of_link = link.parent.resolve()
            if target == directory_of_link or target in directory_of_link.parents:
                return "{} links to a directory it is in".format(link)
    return ""


def given_sdk_root(device_sdk: Path) -> Path:
    for candidate in [device_sdk / DEVICE_OPENHARMONY,
                      device_sdk / DEVICE_OPENHARMONY.split("/", 1)[1],
                      device_sdk / "openharmony", device_sdk]:
        if (candidate / "native").is_dir():
            problem = sdk_problem(candidate)
            if problem:
                raise SystemExit("{}. {}".format(problem, GIVE_DEVICE_SDK))
            return candidate
    raise SystemExit("No native SDK in {}. {}".format(device_sdk, GIVE_DEVICE_SDK))


def unpack(archive: Path, target: Path, is_wanted: Callable[[str], bool],
           files: list[str]) -> None:
    """Unpack the wanted members. The files must be no links."""
    print("Unpacking {}".format(archive), flush=True)
    with tarfile.open(archive) as tar:
        if any(".." in member.name.split("/") for member in tar):
            raise SystemExit("{} has a member named with \"..\"".format(archive))
        members = [member for member in tar if is_wanted(member.name) or member.name in files]
        for member in members:
            if member.islnk() or (member.name in files and not member.isreg()):
                raise SystemExit("{} has {} as a link, not a file".format(archive, member.name))
        # No link may point out of the tree: what it points at would go into the package.
        try:
            tar.extractall(target, members=members, filter="data")
        except tarfile.FilterError as error:
            raise SystemExit("{} has a member that leaves it: {}".format(archive, error))


def unpack_once(tree: Path, sha256: str, archive: Callable[[], Path],
                is_wanted: Callable[[str], bool], files: list[str], problem: Callable[[], str],
                hint: str = "") -> Path | None:
    """Unpack into "unpacked" in the tree unless it has the archive with that checksum.

    Returns the archive if it was unpacked.
    """
    origin = tree / "origin"
    if origin.is_file() and origin.read_text() == sha256 and not problem():
        return None
    # First, or a run killed below would leave it beside a part of the files.
    origin.unlink(missing_ok=True)
    if tree.exists():
        shutil.rmtree(tree)
    path = archive()
    # Unpacked where it stays: a relative link that the filter found inside the tree
    # would point elsewhere once the tree moved.
    unpack(path, tree / "unpacked", is_wanted, files)
    found = problem()
    if found:
        raise SystemExit("{}: {}{}".format(path, found, hint))
    origin.write_text(sha256)
    return path


def device_sdk_root(device_sdk: Path | None, work: Path) -> Path:
    if device_sdk and not device_sdk.exists():
        raise SystemExit("{} does not exist".format(device_sdk))
    if device_sdk and device_sdk.is_dir():
        return given_sdk_root(device_sdk)
    if device_sdk and not tarfile.is_tarfile(device_sdk):
        raise SystemExit("{} is no tarball. {}".format(device_sdk, GIVE_DEVICE_SDK))
    # What is unpacked is reused only from an archive with the same content: its tools
    # go into the package that signs applications.
    sha256 = file_sha256(device_sdk) if device_sdk else DEVICE_SDK[1]
    tree = work / "device-sdk"
    sdk_root = tree / "unpacked" / DEVICE_OPENHARMONY
    archive = unpack_once(tree, sha256, lambda: device_sdk or download(*DEVICE_SDK, work),
                          lambda name: (name + "/").startswith(DEVICE_NATIVE + "/"),
                          ["{}/{}".format(DEVICE_OPENHARMONY, path)
                           for path in PACKAGING_TOOLS.values()],
                          lambda: sdk_problem(sdk_root), ". " + GIVE_DEVICE_SDK)
    # The rest of the tools are not needed.
    if archive and not device_sdk:
        archive.unlink()
    return sdk_root


def clangd_problem(clangd: Clangd) -> str:
    for file in [clangd.executable, clangd.license]:
        if file.is_symlink() or not file.is_file():
            return "{} is no file".format(file)
    if not clangd.headers.is_dir():
        return "{} is no directory".format(clangd.headers)
    return stray_link(clangd.headers)


def prebuilt_clangd(work: Path) -> Clangd:
    url, sha256 = CLANGD_ARCHIVE
    tree = work / "clangd"
    root = tree / "unpacked" / CLANGD_ARCHIVE_ROOT
    clangd = Clangd(root / "bin/clangd", CLANGD_ARCHIVE_VERSION,
                    root / "lib/clang/{}/include".format(CLANGD_ARCHIVE_VERSION), root / "NOTICE")
    headers = clangd.headers.relative_to(tree / "unpacked").as_posix() + "/"
    unpack_once(tree, sha256, lambda: download(url, sha256, work),
                lambda name: (name + "/").startswith(headers),
                [file.relative_to(tree / "unpacked").as_posix()
                 for file in [clangd.executable, clangd.license]],
                lambda: clangd_problem(clangd))
    return clangd


def commit_of(checkout: Path) -> str:
    """The commit that is checked out, empty if there is none."""
    # Not from the file HEAD, which has no commit in every format of a repository.
    result = subprocess.run(["git", "--git-dir", checkout / ".git", "rev-parse", "--verify", "-q",
                             "HEAD"], capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else ""


def clangd_source(work: Path, repository: str, revision: str) -> tuple[Path, int]:
    """Fetch the revision alone, since llvm-project has gigabytes of history."""
    checkout = work / "src" / "llvm-project-clangd"
    # Not there after an interrupted run, which can leave a repository that git refuses.
    fetched = work / "src" / "llvm-project-clangd.fetched"
    current = commit_of(checkout) if fetched.is_file() else ""
    if not current:
        fetched.unlink(missing_ok=True)
        shutil.rmtree(checkout, ignore_errors=True)
        checkout.mkdir(parents=True)
        run(["git", "init", "-q", "--object-format=sha1"], cwd=checkout)
    fetched.unlink(missing_ok=True)
    target = revision
    if current != revision:
        target = "FETCH_HEAD"
        try:
            run(["git", "fetch", "-q", "--depth", "1", "--", repository, revision], cwd=checkout)
        except SystemExit:
            # Without a lock git was not killed, and what was fetched before is still good.
            if not list((checkout / ".git").glob("*.lock")):
                fetched.touch()
            raise
    run(["git", "checkout", "-q", "--force", "--detach", target], cwd=checkout)
    fetched.touch()

    # Older versions have it in the second one.
    for name in ["cmake/Modules/LLVMVersion.cmake", "llvm/CMakeLists.txt"]:
        file = checkout / name
        found = file.is_file() and re.search(r"set\(LLVM_VERSION_MAJOR (\d+)\)", file.read_text())
        if found:
            version = int(found[1])
            if version < CLANGD_MINIMUM_VERSION:
                raise SystemExit("{} of {} is clangd {}. Qt Creator needs {} or later".format(
                    revision, repository, version, CLANGD_MINIMUM_VERSION))
            for directory in RUNTIME_HEADERS:
                problem = stray_link(checkout / directory)
                if problem:
                    raise SystemExit(problem)
            return checkout, version
    raise SystemExit("{} of {} is no llvm-project".format(revision, repository))


def add_runtime_headers(llvm: Path, headers: Path) -> None:
    """LLVM installs these with its runtime libraries, which are not built here."""
    compiler_rt, openmp = [llvm / directory for directory in RUNTIME_HEADERS]
    for name in ["fuzzer", "profile", "sanitizer"]:
        shutil.copytree(compiler_rt / name, headers / name, dirs_exist_ok=True)
    for template in openmp.glob("omp*.h.var"):
        if template.name == "omp_lib.h.var":
            continue
        text = template.read_text()
        for name, value in OPENMP_VALUES.items():
            text = text.replace("@{}@".format(name), value)
        (headers / template.stem).write_text(text)


def build_clangd(work: Path, llvm: Path, version: int, cc: Path, cxx: Path, llvm_bin: Path,
                 jobs: str) -> Clangd:
    build = work / "build-target-clangd"
    built = build / "qtc-commit"
    commit = commit_of(llvm)
    if not built.is_file() or built.read_text() != commit:
        built.unlink(missing_ok=True)
        shutil.rmtree(build, ignore_errors=True)
        build.mkdir(parents=True)
        built.write_text(commit)
    log = work / "target-clangd.log"
    configure_for_device(llvm, build, cc, cxx, llvm_bin, CLANGD_TARGET_ARGUMENTS, log)
    run(["ninja", "-C", build, "-j", jobs, "clangd", "clang-resource-headers"], log=log)
    headers = build / "lib/clang" / str(version) / "include"
    add_runtime_headers(llvm, headers)
    return Clangd(build / "bin/clangd", version, headers, llvm / "clang-tools-extra/LICENSE.TXT")


def clang_wrappers(work: Path, sdk_native: Path) -> tuple[Path, Path]:
    bin = work / "bin"
    bin.mkdir(parents=True, exist_ok=True)
    wrappers = []
    for name, driver in [("ohos-clang", "clang"), ("ohos-clang++", "clang++")]:
        wrapper = bin / name
        wrapper.write_text(CLANG_WRAPPER.format(clang=sdk_native / "llvm" / "bin" / driver,
                                                triple=TRIPLE,
                                                sysroot=sdk_native / "sysroot"))
        wrapper.chmod(0o755)
        wrappers.append(wrapper)
    return wrappers[0], wrappers[1]


def build_bmake(work: Path, cc: Path, jobs: str) -> Path:
    build = work / "build-bmake"
    bmake = build / "bmake"
    if bmake.is_file():
        return bmake
    shutil.rmtree(build, ignore_errors=True)
    build.mkdir(parents=True)
    log = work / "bmake.log"
    run([source("bmake", work) / "configure", "--host={}".format(TRIPLE),
         "--with-default-sys-path={}/share/mk".format(DEVICE_PREFIX)],
        cwd=build, env={"CC": str(cc)}, log=log)
    run(["sh", "./make-bootstrap.sh"], cwd=build, log=log)
    return bmake


def build_host_tools(work: Path, jobs: str) -> tuple[Path, Path]:
    """SWIG and the Python that the cross builds of CPython and lldb run on the host."""
    host = work / "host"
    swig = host / "bin" / "swig"
    python = host / "bin" / PYTHON
    host_env = {"CC": "cc", "CXX": "c++"}
    if not swig.is_file():
        build = work / "build-host-swig"
        shutil.rmtree(build, ignore_errors=True)
        build.mkdir(parents=True)
        log = work / "host-swig.log"
        run([source("swig", work) / "configure", "--prefix={}".format(host), "--without-pcre"],
            cwd=build, env=host_env, log=log)
        run(["make", "-j", jobs], cwd=build, log=log)
        run(["make", "install"], cwd=build, log=log)
    if not python.is_file():
        build = work / "build-host-python"
        shutil.rmtree(build, ignore_errors=True)
        build.mkdir(parents=True)
        log = work / "host-python.log"
        run([source("python", work) / "configure", "--prefix={}".format(host)],
            cwd=build, env=host_env, log=log)
        run(["make", "-j", jobs], cwd=build, log=log)
        run(["make", "install"], cwd=build, log=log)
    return swig, python


def build_target_python(work: Path, cc: Path, cxx: Path, sdk_native: Path, host_python: Path,
                        jobs: str) -> Path:
    root = work / "target-python-root"
    prefix = root / DEVICE_PREFIX.lstrip("/")
    if (prefix / "lib" / "libpython3.10.so.1.0").is_file():
        return prefix
    build = work / "build-target-python"
    shutil.rmtree(build, ignore_errors=True)
    shutil.rmtree(root, ignore_errors=True)
    build.mkdir(parents=True)
    (build / "config.site").write_text(PYTHON_CONFIG_SITE)
    llvm_bin = sdk_native / "llvm" / "bin"
    env = {"CC": str(cc), "CXX": str(cxx), "AR": str(llvm_bin / "llvm-ar"),
           "RANLIB": str(llvm_bin / "llvm-ranlib"), "READELF": str(llvm_bin / "llvm-readelf"),
           "CFLAGS": "-O2 -fPIC", "LDFLAGS": "-Wl,-rpath,{}/lib".format(DEVICE_PREFIX),
           "CONFIG_SITE": str(build / "config.site"),
           "PATH": "{}:{}".format(host_python.parent, os.environ["PATH"])}
    log = work / "target-python.log"
    run([source("python", work) / "configure", "--host=aarch64-linux-musl",
         "--build=x86_64-pc-linux-gnu", "--prefix={}".format(DEVICE_PREFIX), "--enable-shared",
         "--without-ensurepip", "--with-build-python={}".format(host_python)],
        cwd=build, env=env, log=log)
    run(["make", "-j", jobs], cwd=build, env=env, log=log)
    # The extension modules are linked again, now against libpython.
    for module in (build / "build").rglob("*.so"):
        module.unlink()
    shared = "BLDSHARED={} -shared -L{} -lpython3.10 -Wl,-rpath,{}/lib".format(
        cc, build, DEVICE_PREFIX)
    run(["make", "-j", jobs, shared, "sharedmods"], cwd=build, env=env, log=log)
    run(["make", "install", "DESTDIR={}".format(root), shared], cwd=build, env=env, log=log)
    return prefix


def llvm_source(work: Path) -> Path:
    patched = work / "src" / "llvm-project-ohos"
    if patched.is_dir():
        return patched
    unpacked = source("llvm", work)
    run(["patch", "-p1", "-i", HERE / "patches" / "lldb-ohos.patch"], cwd=unpacked)
    unpacked.rename(patched)
    return patched


def build_tablegen(work: Path, llvm: Path) -> Path:
    build = work / "build-host-llvm"
    if not (build / "bin" / "lldb-tblgen").is_file():
        log = work / "host-llvm.log"
        run(["cmake", "-S", llvm / "llvm", "-B", build, "-GNinja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_C_COMPILER=cc", "-DCMAKE_CXX_COMPILER=c++",
             "-DCMAKE_CXX_FLAGS=-include cstdint", "-DLLVM_ENABLE_PROJECTS=clang;lldb",
             "-DLLVM_TARGETS_TO_BUILD=AArch64", "-DLLVM_ENABLE_ASSERTIONS=OFF",
             "-DLLDB_ENABLE_PYTHON=OFF", "-DLLDB_ENABLE_CURSES=OFF",
             "-DLLDB_ENABLE_LIBEDIT=OFF", "-DLLVM_INCLUDE_TESTS=OFF",
             "-DLLVM_INCLUDE_BENCHMARKS=OFF"], log=log)
        run(["ninja", "-C", build, "llvm-tblgen", "clang-tblgen", "lldb-tblgen", "llvm-config"],
            log=log)
    return build / "bin"


def configure_for_device(llvm: Path, build: Path, cc: Path, cxx: Path, llvm_bin: Path,
                         arguments: list[str], log: Path) -> None:
    # The archiver CMake finds on a macOS host writes no symbol index for ELF objects,
    # which leaves lld without the symbols of the static libraries.
    run(["cmake", "-S", llvm / "llvm", "-B", build, "-GNinja",
         "-DCMAKE_C_COMPILER={}".format(cc), "-DCMAKE_CXX_COMPILER={}".format(cxx),
         "-DCMAKE_AR={}".format(llvm_bin / "llvm-ar"),
         "-DCMAKE_RANLIB={}".format(llvm_bin / "llvm-ranlib"),
         "-DCMAKE_NM={}".format(llvm_bin / "llvm-nm")]
        + LLVM_TARGET_ARGUMENTS + arguments, log=log)


def build_lldb(work: Path, llvm: Path, cc: Path, cxx: Path, llvm_bin: Path, tablegen: Path,
               swig: Path, host_python: Path, python_prefix: Path) -> Path:
    build = work / "build-target-llvm"
    if (build / "bin" / "lldb").is_file():
        return build
    log = work / "target-lldb.log"
    configure_for_device(llvm, build, cc, cxx, llvm_bin, [
        "-DLLVM_TABLEGEN={}".format(tablegen / "llvm-tblgen"),
        "-DCLANG_TABLEGEN={}".format(tablegen / "clang-tblgen"),
        "-DLLDB_TABLEGEN={}".format(tablegen / "lldb-tblgen"),
        "-DLLVM_CONFIG_PATH={}".format(tablegen / "llvm-config"),
        "-DSWIG_EXECUTABLE={}".format(swig),
        "-DPython3_EXECUTABLE={}".format(host_python),
        "-DPython3_INCLUDE_DIR={}".format(python_prefix / "include" / PYTHON),
        "-DPython3_LIBRARY={}".format(python_prefix / "lib" / "libpython3.10.so")]
        + LLDB_TARGET_ARGUMENTS, log)
    run(["ninja", "-C", build, "lldb"], log=log)
    return build


def copy_tree(source_dir: Path, target: Path, ignore=None) -> None:
    shutil.copytree(source_dir, target, symlinks=True, ignore=ignore, dirs_exist_ok=True)


def lay_out(out: Path, sdk_root: Path, llvm_bin: Path, server: Path, version: str,
            bmake: Path, lldb_build: Path, python_prefix: Path, clangd: Clangd) -> None:
    # Checked again, since hours of building passed since it was unpacked or given.
    problem = sdk_problem(sdk_root) or clangd_problem(clangd)
    if problem:
        raise SystemExit(problem)
    native = sdk_root / "native"
    if out.exists():
        shutil.rmtree(out)
    for directory in ["bin", "include", "lib/clang/{}".format(version), "share", "build/cmake"]:
        (out / directory).mkdir(parents=True, exist_ok=True)
    bin = out / "bin"

    # The driver picks its language from the name it is called by.
    shutil.copy2(native / "llvm/bin/clang", bin / "clang")
    shutil.copy2(native / "llvm/bin/clang", bin / "clang++")
    for tool in ["ld.lld", "llvm-ar", "llvm-ranlib", "llvm-strip"]:
        shutil.copy2(native / "llvm/bin" / tool, bin / tool)
    for tool in ["cmake", "ninja"]:
        shutil.copy2(native / "build-tools/cmake/bin" / tool, bin / tool)
    for name, path in PACKAGING_TOOLS.items():
        shutil.copy2(sdk_root / path, bin / name)

    # ld.lld needs libxml2.
    readelf = subprocess.run([str(llvm_bin / "llvm-readelf"), "-d", str(bin / "ld.lld")],
                             capture_output=True, text=True, check=True).stdout
    for name in re.findall(r"\(NEEDED\).*\[(libxml2[^]]*)\]", readelf):
        library = native / "llvm/lib" / name
        if Path(name).name != name or library.is_symlink() or not library.is_file():
            raise SystemExit("ld.lld of {} needs {}, which is no library beside it"
                             .format(native, name))
        shutil.copy2(library, out / "lib")
    # cmake and ninja have no runpath, so they would get the system's libc++.
    shutil.copy2(native / "llvm/lib" / TRIPLE / "libc++_shared.so", out / "lib")
    run(["patchelf", "--set-rpath", "$ORIGIN/../lib", bin / "cmake", bin / "ninja"])

    copy_tree(native / "llvm/include/libcxx-ohos", out / "include/libcxx-ohos")
    resource = out / "lib/clang" / version
    copy_tree(native / "llvm/lib/clang" / version / "include", resource / "include")
    runtime = native / "llvm/lib/clang" / version / "lib" / TRIPLE
    (resource / "lib" / TRIPLE).mkdir(parents=True)
    # Not the sanitizers, they are 40 MB.
    for name in ["libclang_rt.builtins.a", "clang_rt.crtbegin.o", "clang_rt.crtend.o"]:
        shutil.copy2(runtime / name, resource / "lib" / TRIPLE / name)
    copy_tree(native / "llvm/lib" / TRIPLE, out / "lib" / TRIPLE)
    for share in native.glob("build-tools/cmake/share/cmake-*"):
        copy_tree(share, out / "share" / share.name)
    copy_tree(native / "sysroot", out / "sysroot")
    shutil.copy2(native / "oh-uni-package.json", out)

    # The SDK's toolchain file assumes an llvm subdirectory, the package has a flat bin.
    toolchain = (native / "build/cmake/ohos.toolchain.cmake").read_text()
    toolchain = toolchain.replace('"${OHOS_SDK_NATIVE}/llvm/bin"', '"${OHOS_SDK_NATIVE}/bin"')
    toolchain = toolchain.replace('"${OHOS_SDK_NATIVE}/llvm"', '"${OHOS_SDK_NATIVE}"')
    (out / "build/cmake/ohos.toolchain.cmake").write_text(toolchain)
    shutil.copy2(native / "build/cmake/sdk_native_platforms.cmake", out / "build/cmake")

    strip = llvm_bin / "llvm-strip"
    run([strip, "--strip-all", "-o", bin / "make", bmake])
    # bmake refuses to run without a sys.mk. qmake's Makefiles need nothing from it.
    (out / "share/mk").mkdir(parents=True)
    (out / "share/mk/sys.mk").write_text("")

    run([strip, "--strip-all", "-o", bin / "lldb", lldb_build / "bin/lldb"])
    # The debugged program runs under the server of the host SDK, which is static.
    shutil.copy2(server, bin / "lldb-server")
    run([strip, "--strip-all", "-o", out / "lib/liblldb.so.15git",
         lldb_build / "lib/liblldb.so.15git"])
    python_lib = python_prefix / "lib"
    shutil.copy2(python_lib / "libpython3.10.so.1.0", out / "lib")

    def ignore_python(directory: str, names: list[str]) -> set[str]:
        if Path(directory) == python_lib / PYTHON:
            return {name for name in names
                    if name in PYTHON_EXCLUDED or name.startswith("config-3.10-")}
        if Path(directory).parent == python_lib / PYTHON:
            return {"test"} & set(names)
        return set()

    copy_tree(python_lib / PYTHON, out / "lib" / PYTHON, ignore=ignore_python)
    # The _lldb.so and lldb-argdumper links would dangle.
    copy_tree(lldb_build / "lib" / PYTHON / "site-packages", out / "lib" / PYTHON / "site-packages",
              ignore=lambda directory, names: {"_lldb.so", "lldb-argdumper"} & set(names))

    clangd_tree = out / CLANGD_DIRECTORY
    (clangd_tree / "bin").mkdir(parents=True)
    run([strip, "--strip-all", "-o", clangd_tree / "bin/clangd", clangd.executable])
    copy_tree(clangd.headers, clangd_tree / "lib/clang" / str(clangd.version) / "include")
    shutil.copy2(clangd.license, clangd_tree)

    # A link that stayed inside the SDK can leave the toolchain once its tree moved up.
    problem = stray_link(out)
    if problem:
        raise SystemExit(problem)

    for directory in [bin, out / "lib", clangd_tree / "bin"]:
        for entry in directory.iterdir():
            if not entry.is_symlink():
                entry.chmod(0o755)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sdk", type=absolute, required=True,
                        help="HarmonyOS SDK for the host, whose clang cross-builds bmake, "
                             "Python, lldb and, with --clangd-repository, clangd")
    parser.add_argument("--clang-version",
                        help="version of the clang resource directory to take from the "
                             "device-hosted SDK (default: the newest). The lldb-server is "
                             "the newest one of the SDK given as --sdk")
    parser.add_argument("--device-sdk", type=absolute,
                        help="the device-hosted SDK: the tarball of the command-line "
                             "tools for HarmonyOS hosts, or the directory it was unpacked "
                             "into. Downloaded by default")
    parser.add_argument("--path", type=absolute, required=True,
                        help="directory to lay the toolchain out in, replaced")
    parser.add_argument("--work-path", type=absolute,
                        help="where to keep the sources and the build trees, \"<path>-work\" "
                             "by default. Reused by a later run")
    add_clangd_arguments(parser)
    parser.add_argument("--jobs", type=int, default=os.cpu_count(),
                        help="parallel build jobs")
    args = parser.parse_args()
    check_host_archiver()
    check_clangd_arguments(args)

    tools = ["cmake", "ninja", "patchelf", "patch", "make", "cc", "c++"]
    if args.clangd_repository:
        tools.append("git")
    for tool in tools:
        if not shutil.which(tool):
            raise SystemExit("{} is missing on this host".format(tool))

    work = args.work_path or args.path.with_name(args.path.name + "-work")
    work.mkdir(parents=True, exist_ok=True)
    jobs = str(args.jobs)
    host_root = openharmony_path(args.sdk)
    sdk_native = host_root / "native"
    device_root = device_sdk_root(args.device_sdk, work)
    check_api_levels(native_api_level(sdk_native), native_api_level(device_root / "native"))
    server = lldb_server(host_root)
    version = clang_version(device_root / "native", args.clang_version)
    cc, cxx = clang_wrappers(work, sdk_native)
    if args.clangd_repository:
        clangd_llvm, clangd_version = clangd_source(work, args.clangd_repository,
                                                    args.clangd_revision or CLANGD_REVISION)
        clangd = build_clangd(work, clangd_llvm, clangd_version, cc, cxx,
                              sdk_native / "llvm" / "bin", jobs)
    else:
        clangd = prebuilt_clangd(work)

    bmake = build_bmake(work, cc, jobs)
    swig, host_python = build_host_tools(work, jobs)
    python_prefix = build_target_python(work, cc, cxx, sdk_native, host_python, jobs)
    llvm = llvm_source(work)
    tablegen = build_tablegen(work, llvm)
    lldb_build = build_lldb(work, llvm, cc, cxx, sdk_native / "llvm" / "bin", tablegen, swig,
                            host_python, python_prefix)

    lay_out(args.path, device_root, sdk_native / "llvm" / "bin", server, version, bmake,
            lldb_build, python_prefix, clangd)
    print("\nLaid out the device toolchain in {}".format(args.path))
    return 0


if __name__ == "__main__":
    sys.exit(main())
