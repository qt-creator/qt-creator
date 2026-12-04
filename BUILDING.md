# Building Qt Creator

Prerequisites:

* Qt 6.8.3 or later. The Qt version that you use to build Qt Creator defines the
  minimum platform versions that the result supports
  (Windows 10, RHEL/CentOS 8.8, Ubuntu 22.04, macOS 12 for Qt 6.8.3).
* Qt WebEngine module for QtWebEngine based help viewer
* On Windows:
  * MinGW with GCC 11.2 or Visual Studio 2022 or later
  * Python 3.8 or later (optional, needed for the python enabled debug helper)
  * Debugging Tools for Windows (optional, for MSVC debugging support with CDB)
* On macOS: Xcode 16 or later
* On Linux: GCC 11 or later
* LLVM/Clang 14 or later (optional, LLVM/Clang 23 is recommended. See
  [instructions](#getting-llvmclang-for-the-clang-code-model) on how to get
  LLVM. The ClangFormat plugin uses the LLVM C++ API. Since the LLVM C++ API
  provides no compatibility guarantee, if later versions don't compile we don't
  support that version.)
* CMake
* Ninja (recommended)
* [Go compiler](#installing-the-go-compiler), required for the CmdBridge
  (BUILD_EXECUTABLE_CMDBRIDGE) for fast container and remote device support.
* Qt 6.10 or later with Qt gRPC and Qt Protobuf, and `protoc` (optional, see
  [Android Emulator View](#android-emulator-view))

The used toolchain has to be compatible with the one Qt was compiled with.

## Getting Qt Creator from Git

The official mirror of the Qt Creator repository is located at
<https://code.qt.io/cgit/qt-creator/qt-creator.git/>. Run

```sh
git clone https://code.qt.io/qt-creator/qt-creator.git
```

to clone the Qt Creator sources from there. This creates a checkout of the
Qt Creator sources in the `qt-creator/` directory of your current working
directory.

Qt Creator relies on some submodules, like
[litehtml](https://github.com/litehtml) for displaying documentation. Get these
submodules with

```sh
cd qt-creator  # switch to the sources, if you just ran git clone
git submodule update --init --recursive
```

Note the `--recursive` in this command, which fetches also submodules within
submodules, and is necessary to get all the sources.

The git history contains some coding style cleanup commits, which you might
want to exclude for example when running `git blame`. Do this by running

```sh
git config blame.ignoreRevsFile .gitignore-blame
```

## Build on Linux and macOS

These instructions assume that Ninja is installed and in the `PATH`, Qt Creator
sources are located at `/path/to/qtcreator_sources`, Qt is installed in
`/path/to/Qt`, and LLVM is installed in `/path/to/llvm`.

Note:

* If you install Qt via the online installer, the path to Qt must include the
  version number and compiler ABI. The path to the online installer content is
  not enough.
* `/path/to/Qt` doesn't imply the full path depth like:
  `$USER/Qt/6.8.3/gcc_64/lib/cmake/Qt6`, but only `$USER/Qt/6.8.3/gcc_64`.

See [instructions](#getting-llvmclang-for-the-clang-code-model) on how to
get LLVM.

```sh
mkdir qtcreator_build
cd qtcreator_build

cmake -DCMAKE_BUILD_TYPE=Debug -G Ninja "-DCMAKE_PREFIX_PATH=/path/to/Qt;/path/to/llvm" /path/to/qtcreator_sources
cmake --build .
```

### Troubleshooting: libxcb plugin not found while using Qt libraries built locally from source

Ensure all prerequisites for building Qt are installed:

* <https://doc.qt.io/qt-6/linux.html>
* <https://doc.qt.io/qt-6/linux-requirements.html>

If they were installed before building Qt and xcb plugin is missing try
reinstall them with

```sh
sudo apt-get install --reinstall <package_name>
```

Reset building configuration for Qt libraries at '/path/to/qt_sources'

```sh
cmake --build . --target clean
```

and remove CMakeCache.txt

```sh
rm CMakeCache.txt
```

Try building Qt source again.

## Build on Windows

These instructions assume that Ninja is installed and in the `PATH`, Qt Creator
sources are located at `\path\to\qtcreator_sources`, Qt is installed in
`\path\to\Qt`, and LLVM is installed in `\path\to\llvm`.

Note:

* If you install Qt via the online installer, the path to Qt must include the
  version number and compiler ABI. The path to the online installer content is
  not enough.
* `\path\to\Qt` doesn't imply the full path depth like:
  `c:\Qt\6.8.3\msvc2022_64\lib\cmake\Qt6`, but only `c:/Qt/6.8.3/msvc2022_64`.
  The usage of slashes `/` is intentional, since CMake has issues with
  backslashes `\` in `CMAKE_PREFIX_PATH`, they are interpreted as escape codes.

See [instructions](#getting-llvmclang-for-the-clang-code-model) on how to
get LLVM.

Decide which compiler to use: MinGW or Microsoft Visual Studio.

MinGW is available via the Qt online installer, for other options see
<https://wiki.qt.io/MinGW>. Run the commands below in a shell prompt that has
`<path_to_mingw>\bin` in the `PATH`.

For Microsoft Visual C++ you can use the "Build Tools for Visual Studio". Also
install the "Debugging Tools for Windows" from the Windows SDK installer. We
strongly recommend using the 64-bit version and 64-bit compilers on 64-bit
systems. Open the `x64 Native Tools Command Prompt for VS <version>` from the
start menu items that were created for Visual Studio, and run the commands
below in it.

```bat
md qtcreator_build
cd qtcreator_build

cmake -DCMAKE_BUILD_TYPE=Debug -G Ninja "-DCMAKE_PREFIX_PATH=/path/to/Qt;/path/to/llvm" \path\to\qtcreator_sources
cmake --build .
```

Qt Creator can be registered as a post-mortem debugger. This can be done in the
options page or by running the tool qtcdebugger with administrative privileges
passing the command line options -register/unregister, respectively.
Alternatively, the required registry entries

```text
HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion\AeDebug
HKEY_LOCAL_MACHINE\SOFTWARE\Wow6432Node\Microsoft\Windows NT\CurrentVersion\AeDebug
```

can be modified using the registry editor regedt32 to contain

```text
qtcreator_build\bin\qtcdebugger %ld %ld
```

When using a self-built version of Qt Creator as post-mortem debugger, it needs
to be able to find all dependent Qt-libraries and plugins when being launched
by the system. The easiest way to do this is to create a self-contained Qt
Creator by installing it and installing its dependencies. See
[Build Options](#build-options) below for details.

Note that unlike on Unix, you cannot overwrite executables that are running.
Thus, if you want to work on Qt Creator using Qt Creator, you need a separate
installation of it. We recommend using a separate, release-built version of Qt
Creator to work on a debug-built version of Qt Creator.

Alternatively, take the following template of `CMakeUserPresets.json` for
reference. Write your own configurePreset inheriting `cmake-plugin-minimal` in
`CMakeUserPresets.json` to build with IDEs (such as QtCreator, VSCode,
CLion...etc) locally:

```json
{
  "version": 4,
  "cmakeMinimumRequired": {
    "major": 3,
    "minor": 23,
    "patch": 0
  },
  "configurePresets": [
    {
      "name": "custom",
      "displayName": "custom",
      "description": "custom",
      "inherits": "cmake-plugin-minimal",
      "binaryDir": "${sourceDir}/build/${presetName}",
      "toolset": {
        "value": "v143,host=x64",
        "strategy": "external"
      },
      "architecture": {
        "value": "x64",
        "strategy": "external"
      },
      "cacheVariables": {
        "CMAKE_CXX_COMPILER": "cl.exe",
        "CMAKE_C_COMPILER": "cl.exe",
        "CMAKE_PREFIX_PATH": "c:/Qt/6.8.3/msvc2022_64"
      }
    }
  ]
}
```

## Build Options

If you do not have Ninja installed and in the `PATH`, remove `-G Ninja` from
the first `cmake` call. If you want to build in release mode, change the build
type to `-DCMAKE_BUILD_TYPE=Release`. You can also build with release
optimizations but debug information with `-DCMAKE_BUILD_TYPE=RelWithDebInfo`.

You can find more options in the generated CMakeCache.txt file. For instance,
building of Qbs together with Qt Creator can be enabled with `-DBUILD_QBS=ON`.

Installation is not needed. You can run Qt Creator directly from the build
directory. On Windows, make sure that your `PATH` environment variable points to
all required DLLs, like Qt and LLVM. On Linux and macOS, the build already
contains the necessary `RPATH`s for the dependencies.

If you want to install Qt Creator anyway, that is however possible using

```sh
cmake --install . --prefix /path/to/qtcreator_install
```

To create a self-contained Qt Creator installation, including all dependencies
like Qt and LLVM, additionally run

```sh
cmake --install . --prefix /path/to/qtcreator_install --component Dependencies
```

To install development files like headers, CMake files, and `.lib` files on
Windows, run

```sh
cmake --install . --prefix /path/to/qtcreator_install --component Devel
```

If you used the `RelWithDebInfo` configuration and want debug information to be
available to the installed Qt Creator, run

```sh
cmake --install . --prefix /path/to/qtcreator_install --component DebugInfo
```

## Disable the QML Designer Plugins

To disable the build of the experimental QML Designer plugins and their dependencies,
use the CMake option `-DWITH_QMLDESIGNER=OFF`. The QML Designer plugin requires additional
testing for specific Qt versions. If that can not be provided we suggest to disable it.

## Perf Profiler Support

On Linux, unwinding recordings with DWARF call graphs and showing inlined
functions requires the ELF and DWARF development packages of elfutils. Either
install `libdw-dev` on Debian-style systems, or download a prebuilt package
from <https://download.qt.io/development_releases/prebuilt/elfutils/> and add
its directory to `CMAKE_PREFIX_PATH`.

## Android Emulator View

The Android plugin's view of the Android emulator talks to the emulator over
gRPC. It is built only if CMake finds all of the following, otherwise
"Android emulator view" is listed under the disabled features at the end of
the CMake output, together with what is missing:

* Qt 6.10 or later
* The Qt gRPC and Qt Protobuf modules. In the Qt Online Installer, select
  "Qt Protobuf and Qt gRPC" under "Additional Libraries".
* The Protocol Buffers compiler `protoc`. Qt does not ship it.

On macOS, run

```sh
brew install protobuf
```

On Linux with apt, run

```sh
sudo apt install protobuf-compiler
```

On Windows, download a prebuilt `protoc` from
<https://github.com/protocolbuffers/protobuf/releases>, or install it with
vcpkg (`vcpkg install protobuf`).

CMake looks for `protoc` in the `PATH` and in the `bin` directory of the
prefixes in `CMAKE_PREFIX_PATH` and of the `Protobuf_ROOT` environment variable.
If it is somewhere else, as in a vcpkg installation, add the directory that
contains it with

```text
-DCMAKE_PROGRAM_PATH=/path/to/directory/of/protoc
```

## Build with AddressSanitizer

Set the following CMake definitions to configure and build Qt Creator with AddressSanitizer.
```text
-DWITH_SANITIZE:BOOL=ON
-DSANITIZE_FLAGS:STRING=address
```

## Build Parts of Qt Creator

Set the following CMake definitions in order to configure and build only
parts of Qt Creator. Note that dependencies are not automatically handled.

```text
-DBUILD_EXECUTABLES:STRING=QtCreator;ClangBackend;qtcreator_processlauncher
-DBUILD_PLUGINS:STRING=Core;TextEditor;ProjectExplorer;CppTools;CppEditor;QmakeProjectManager;CMakeProjectManager;Debugger;ResourceEditor;QtSupport;LanguageClient
```

## Getting LLVM/Clang for the Clang Code Model

The Clang code model uses `Clangd` and the ClangFormat plugin depends on the
LLVM/Clang libraries. The currently recommended LLVM/Clang version is 23.1.1.

### Prebuilt LLVM/Clang packages

Prebuilt packages of LLVM/Clang can be downloaded from
<https://download.qt.io/development_releases/prebuilt/libclang/>

This should be your preferred option because you will use the version that is
shipped together with Qt Creator (with backported/additional patches). In
addition, MinGW packages for Windows are faster due to profile-guided
optimization. If the prebuilt packages do not match your configuration, you
need to build LLVM/Clang manually.

If you use the MSVC compiler to build Qt Creator the suggested way is:

1. Download both MSVC and MinGW packages of libclang.
2. Use the MSVC version of libclang during the Qt Creator build.
3. Prepend PATH variable used for the run time with the location of MinGW
   version of libclang.dll.
4. Launch Qt Creator.

### Build LLVM/Clang Manually

You need to install CMake in order to build LLVM/Clang.

Build LLVM/Clang by roughly following the instructions at
<https://llvm.org/docs/GettingStarted.html#git-mirror>:

1. Clone LLVM/Clang and checkout a suitable branch

   ```sh
   git clone -b release_23.1.1-based --recursive https://code.qt.io/clang/llvm-project.git
   ```

2. Build and install LLVM/Clang

   On Linux and macOS, run

   ```sh
   mkdir build
   cd build
   cmake \
     -D CMAKE_BUILD_TYPE=Release \
     -D LLVM_ENABLE_RTTI=ON \
     -D LLVM_ENABLE_PROJECTS="clang;clang-tools-extra" \
     -D CMAKE_INSTALL_PREFIX=<installation location> \
     ../llvm-project/llvm
   cmake --build . --target install
   ```

   On Windows, run

   ```bat
   md build
   cd build
   cmake ^
     -G Ninja ^
     -D CMAKE_BUILD_TYPE=Release ^
     -D LLVM_ENABLE_RTTI=ON ^
     -D LLVM_ENABLE_PROJECTS="clang;clang-tools-extra" ^
     -D CMAKE_INSTALL_PREFIX=<installation location> ^
     ..\llvm-project\llvm
   cmake --build . --target install
   ```

## Installing the Go Compiler

The CmdBridge requires the Go compiler.

On macOS, run

```sh
brew install golang
```

On Linux with apt, run

```sh
sudo apt install golang
```

On Windows, run

```sh
winget install golang.go
```

Alternatively, the Go compiler can be obtained from <https://go.dev/dl>

### Build with Vendored Go Modules

Normally go will download dependencies from the internet while building the
CmdBridge.

To build without access to the internet, you can use vendor mode.

To build the CmdBridge in vendor mode, make sure to have the `CMDBRIDGE_BUILD_VENDOR_MODE`
CMake option set to `ON`. You will also need to have the Go modules vendored
in the `src/libs/gocmdbridge/server/vendor` directory. To vendor the Go modules,
run the following commands in the `src/libs/gocmdbridge/server` directory:

```sh
go mod vendor
```

## Run Qt Creator from Instruments on macOS

To run Qt Creator from the Instruments application, you need to sign Qt Creator with the
necessary entitlements.

```sh
./scripts/common.py codesign -s - ./<path-to>/Qt\ Creator.app
```
