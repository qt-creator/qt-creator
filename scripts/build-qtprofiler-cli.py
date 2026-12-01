#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Build the headless recorder qtprofiler-cli as one static executable.

Builds a static Qt for the machine this runs on, configured and patched as
src/tools/qtprofiler-cli/qt-configure-options.txt and src/tools/qtprofiler/qt-patches
describe, and then drives the qtprofiler-cli-static CMake preset against it. The
executable is copied to --output, where the npm package of the WebAssembly viewer
picks it up (see src/tools/qtprofiler/npm).

Pass --qt-static to build against a static Qt that already exists instead.
"""

from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

import common

PRESET = 'qtprofiler-cli-static'
TARGET = 'qtprofiler-cli'

# The Qt the WebAssembly viewer is built against in CI; see
# src/tools/qtprofiler/Dockerfile.
QT_VERSION = '6.12.0'
QT_SOURCE_SHA256 = {
    'qtbase': 'a951bd163c7b80fc6b8c88d7668fb56abf91c152373e13c10666763238131307',
    'qtsvg': 'e4ab39534ec97987b1b9b60ef7f4d3253d5912a69f8c713a01753174a4029331',
}

QT_STAMP = 'qtprofilercli-qt-build.json'

LINUX_QT_OPTIONS = [
    '-qt-zlib', '-qt-pcre', '-qt-doubleconversion', '-qt-freetype', '-qt-harfbuzz',
    '-qt-libpng', '-no-feature-system-libb2', '-no-zstd', '-no-glib', '-no-icu',
    '-no-feature-dbus-linked', '-no-opengl', '-no-feature-egl', '-no-fontconfig',
    '-no-feature-xkbcommon', '-no-libudev', '-no-evdev', '-no-libinput', '-no-mtdev',
]
# Link the C++ runtime in, so that the executable does not need a libstdc++ as
# new as the build machine's.
LINUX_LINKER_FLAGS = '-static-libstdc++ -static-libgcc'


def source_root() -> Path:
    return Path(__file__).resolve().parent.parent


def platform_directory() -> str:
    """The name the npm package files the executable under: <os>-<arch>, as Node says them."""
    system = {'Darwin': 'darwin', 'Linux': 'linux', 'Windows': 'win32'}.get(platform.system())
    machine = platform.machine().lower()
    arch = {'x86_64': 'x64', 'amd64': 'x64', 'arm64': 'arm64', 'aarch64': 'arm64'}.get(machine)
    if not system or not arch:
        sys.exit(f'Unsupported platform: {system or "?"} on {machine}.')
    return f'{system}-{arch}'


def existing_directory(value: str) -> Path:
    path = Path(value).expanduser()
    if not path.is_dir():
        raise argparse.ArgumentTypeError(f'no such directory: {path}')
    return path.resolve()


def get_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description='Build the static headless recorder qtprofiler-cli.')
    parser.add_argument('--qt-static', type=Path,
                        help='static Qt installation to build against. Without it Qt is built '
                             'first, and installed into <qt-build>/install.')
    parser.add_argument('--qt-src', type=existing_directory,
                        help='Qt sources to build: a directory holding qtbase and qtsvg. '
                             f'Default: the Qt {QT_VERSION} source packages, downloaded into '
                             'the Qt build directory.')
    parser.add_argument('--qt-build', type=Path,
                        help='directory to build Qt in (default: <src>/builds/qtprofiler-cli-qt)')
    parser.add_argument('--src', type=existing_directory, default=source_root(),
                        help='Qt Creator sources to build (default: the checkout this script '
                             'belongs to)')
    parser.add_argument('--build', type=Path,
                        help="build directory (default: the preset's)")
    parser.add_argument('--qt-only', action='store_true',
                        help='only build the static Qt, for a CI job to cache it on its own')
    parser.add_argument('--output', type=Path,
                        help='directory to copy the executable into, as <output>/'
                             f'{platform_directory()}/. Created if needed.')
    parser.add_argument('--jobs', '-j', type=int, help='parallel compile jobs')
    parser.add_argument('--clean', action='store_true',
                        help='remove the build directory first. With Qt being built, Qt is '
                             'built from scratch as well.')
    args = parser.parse_args()
    if not args.qt_only and not args.output:
        parser.error('--output is required unless --qt-only is given')

    args.qt_build = (args.qt_build or args.src / 'builds' / 'qtprofiler-cli-qt').expanduser().resolve()
    args.qt_static = (args.qt_static or args.qt_build / 'install').expanduser().resolve()
    args.build_qt = args.qt_static == args.qt_build / 'install'
    args.build = (args.build or args.src / 'builds' / PRESET).expanduser().resolve()
    if args.output:
        args.output = args.output.expanduser().resolve()
    return args


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as file:
        for chunk in iter(lambda: file.read(1 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def qt_sources(args: argparse.Namespace) -> Path:
    if args.qt_src:
        return args.qt_src
    sources = args.qt_build / 'sources'
    series = QT_VERSION.rsplit('.', 1)[0]
    base_url = f'https://download.qt.io/official_releases/qt/{series}/{QT_VERSION}/submodules'
    for module, checksum in QT_SOURCE_SHA256.items():
        if (sources / module / 'CMakeLists.txt').exists():
            continue
        name = f'{module}-everywhere-src-{QT_VERSION}'
        archive = args.qt_build / 'downloads' / f'{name}.tar.xz'
        if not archive.exists():
            archive.parent.mkdir(parents=True, exist_ok=True)
            asyncio.run(common.download(f'{base_url}/{archive.name}', archive))
        if sha256(archive) != checksum:
            archive.unlink()
            sys.exit(f'{archive.name} does not have the checksum it should, so it was removed. '
                     'Run again to download it anew.')
        shutil.rmtree(sources / name, ignore_errors=True)
        common.extract_file(archive, sources)
        (sources / name).rename(sources / module)
    return sources


def read_options(path: Path) -> list[str]:
    return [option for line in path.read_text(encoding='utf-8').splitlines()
            if not line.lstrip().startswith('#') for option in line.split()]


def qt_configure_options(src: Path) -> list[str]:
    """The options the static Qt takes: the viewer's, but for the WebAssembly ones.

    src/tools/qtprofiler-cli/qt-configure-options.txt says which of them apply.
    """
    viewer = read_options(src / 'src' / 'tools' / 'qtprofiler' / 'qt-configure-options.txt')
    viewer = [option for option in viewer
              if 'wasm' not in option and option != '-no-feature-rubberband']
    options = viewer + read_options(src / 'src' / 'tools' / 'qtprofiler-cli' / 'qt-configure-options.txt')
    # Link the C runtime in as well, so that the executable runs without the
    # Visual C++ redistributable installed.
    if common.is_windows_platform():
        options.append('-static-runtime')
    # On Linux, have Qt link in its own copy of the third-party libraries it
    # can bundle and leave out the ones only a display needs, so that the
    # executable needs no shared library but glibc's.
    if platform.system() == 'Linux':
        options += LINUX_QT_OPTIONS
    return options


def qt_patches(src: Path) -> list[Path]:
    return sorted((src / 'src' / 'tools' / 'qtprofiler' / 'qt-patches' / 'qtbase').glob('*.patch'))


def apply_qt_patches(patches: list[Path], qtbase: Path) -> None:
    env = {**os.environ, 'GIT_CEILING_DIRECTORIES': str(qtbase.parent)}
    for patch in patches:
        check = subprocess.run(['git', 'apply', '--reverse', '--check', str(patch)],
                               cwd=qtbase, env=env, capture_output=True, text=True)
        if check.returncode not in (0, 1):
            sys.exit(f'git could not check {patch.name} against {qtbase}:\n{check.stderr.strip()}')
        if check.returncode == 0:
            print(f'Already in the sources: {patch.name}')
        else:
            common.check_print_call(['git', 'apply', str(patch)], cwd=qtbase, env=env)


def build_qt_module(args: argparse.Namespace, configure: list[str], build_dir: Path) -> None:
    build_dir.mkdir(parents=True)
    common.check_print_call(configure, cwd=build_dir)
    command = ['cmake', '--build', '.', '--parallel']
    if args.jobs:
        command.append(str(args.jobs))
    common.check_print_call(command, cwd=build_dir)
    common.check_print_call(['cmake', '--install', '.'], cwd=build_dir)


def build_qt(args: argparse.Namespace) -> None:
    # Everything the stamp records is known before the sources are, so that a
    # Qt that is up to date costs no download.
    sources = args.qt_src or args.qt_build / 'sources'
    patches = qt_patches(args.src)
    options = qt_configure_options(args.src)
    description = {
        'qt_version': QT_VERSION,
        'sources': str(sources),
        'platform': platform_directory(),
        'options': options,
        'patches': {patch.name: sha256(patch) for patch in patches},
    }
    stamp = args.qt_static / QT_STAMP
    built = json.loads(stamp.read_text(encoding='utf-8')) if stamp.exists() else None
    if built == {**description, 'complete': True} and not args.clean:
        print(f'The static Qt in {args.qt_static} is up to date.')
        return

    if not shutil.which('git'):
        sys.exit('git was not found in PATH. It applies the patches to Qt.')
    # Sources extracted for an earlier build may be of another Qt version, or
    # carry patches that have changed since. Extract them anew from the
    # downloaded packages, which qt_sources() keeps.
    downloaded = args.qt_build / 'sources'
    if not args.qt_src and downloaded.exists():
        print(f'Removing {downloaded}')
        shutil.rmtree(downloaded)
    sources = qt_sources(args)
    qtbase, qtsvg = sources / 'qtbase', sources / 'qtsvg'
    for module in (qtbase, qtsvg):
        if not (module / 'CMakeLists.txt').exists():
            sys.exit(f'--qt-src: {sources} has no {module.name} to build.')
    apply_qt_patches(patches, qtbase)

    for directory in (args.qt_static, args.qt_build / 'qtbase', args.qt_build / 'qtsvg'):
        if directory.exists():
            print(f'Removing {directory}')
            shutil.rmtree(directory)
    args.qt_static.mkdir(parents=True)
    stamp.write_text(json.dumps({**description, 'complete': False}, indent=1) + '\n',
                     encoding='utf-8')

    windows = common.is_windows_platform()
    configure = qtbase / ('configure.bat' if windows else 'configure')
    build_qt_module(args, [str(configure), '-prefix', str(args.qt_static), *options],
                    args.qt_build / 'qtbase')
    configure_module = args.qt_static / 'bin' / ('qt-configure-module.bat' if windows
                                                  else 'qt-configure-module')
    build_qt_module(args, [str(configure_module), str(qtsvg)], args.qt_build / 'qtsvg')

    stamp.write_text(json.dumps({**description, 'complete': True}, indent=1) + '\n',
                     encoding='utf-8')


def build(args: argparse.Namespace) -> Path:
    env = {**os.environ, 'QT_STATIC_ROOT': str(args.qt_static)}
    configure = ['cmake', '--preset', PRESET, '-B', str(args.build)]
    if platform.system() == 'Linux':
        # qtkeychain would link libsecret where it finds it, and the Profiler
        # plugin libdw and libelf.
        configure += [f'-DCMAKE_EXE_LINKER_FLAGS={LINUX_LINKER_FLAGS}',
                      '-DLIBSECRET_SUPPORT=OFF',
                      '-DCMAKE_DISABLE_FIND_PACKAGE_elfutils=ON']
    common.check_print_call(configure, cwd=args.src, env=env)
    command = ['cmake', '--build', str(args.build), '--target', TARGET]
    if args.jobs:
        command += ['--parallel', str(args.jobs)]
    common.check_print_call(command, cwd=args.src, env=env)

    name = TARGET + ('.exe' if common.is_windows_platform() else '')
    found = sorted(path for path in args.build.rglob(name) if path.is_file())
    if not found:
        sys.exit(f'The build did not produce {name} in {args.build}.')
    return found[0]


def main() -> None:
    args = get_arguments()
    for tool in ('cmake', 'ninja'):
        if not shutil.which(tool):
            sys.exit(f'{tool} was not found in PATH.')
    if not args.build_qt and not (args.qt_static / 'lib' / 'cmake' / 'Qt6').is_dir():
        sys.exit(f'--qt-static: {args.qt_static} is not a Qt installation.')

    if args.clean and args.build.exists():
        print(f'Removing {args.build}')
        shutil.rmtree(args.build)

    try:
        if args.build_qt:
            build_qt(args)
        if args.qt_only:
            return
        executable = build(args)
    except subprocess.CalledProcessError as error:
        sys.exit(f'{error.cmd[0]} failed with exit status {error.returncode}.')

    target = args.output / platform_directory()
    target.mkdir(parents=True, exist_ok=True)
    shutil.copy2(executable, target / executable.name)
    print(f'{executable.name} ({(target / executable.name).stat().st_size / 1024:.0f} KiB) '
          f'in {target}')


if __name__ == '__main__':
    main()
