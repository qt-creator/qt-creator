# HarmonyOS Plugin for Qt Creator

The plugin builds, deploys, runs and debugs Qt applications on a HarmonyOS
device. It drives the HarmonyOS command-line tools and talks to the device with
`hdc`. The SDK detection also looks where DevEco Studio keeps its copy, but
DevEco Studio is not available for Linux, so none of this was tried with it.

It covers two setups, and a statement about one is not a statement about the
other:

- **From a host.** Qt Creator runs on a desktop machine, a Linux one in what
  follows, and the HarmonyOS device is the target it builds for and deploys
  to.
- **On the device.** Qt Creator itself is a package installed on the device,
  and builds and runs projects there with a toolchain it carries in its own
  package.

Everything below was measured on a consumer HAD-W32 (OpenHarmony 6.1.0.115,
API 23) with the command-line tools 6.1.0.105 (API 23) and Qt 6.12 for
HarmonyOS, both the installed one and one built from source, from an x86_64
Linux host. Older Qt versions are not supported: the Qt online installer
publishes Qt for HarmonyOS from 6.12 on.

The three lists that follow are deliberately kept apart: what was watched
happening, what is in place but was never watched, and what cannot be done.
Reading the second list as the first is how one ends up debugging the wrong
thing.

## Seen working

### From a host

- **SDK, toolchain, Qt versions, kits.** With the SDK location set in
  Preferences > SDKs > HarmonyOS, Clang toolchains appear for aarch64, armv7
  and x86_64, a Qt for HarmonyOS is recognized by its `ohos` mkspec, and a kit
  for it comes out valid and without complaints.
- **Devices.** `hdc list targets` finds the connected device, the device page
  reports it as ready, and its device test finishes successfully.
- **File access.** Reading and writing files on the device goes through `hdc`,
  with the transfer standing in where `hdc shell` cannot help. The test for it
  passes against the tablet, apart from the two cases that need an SSH build
  device.
- **Getting the SDK and Qt from the settings page.** The page downloads and
  unpacks the OpenHarmony SDK (2.5 GB), and installs Qt for HarmonyOS from a Qt
  repository, which is the only route for Qt Creator on the device. The Qt
  comes out registered with its HarmonyOS version. The SDK downloaded this way
  has no `hvigor`, so packaging still needs the one from DevEco Studio or the
  command line tools.
- **Deploying and installing.** A deploy produced a signed package and put it
  on the device. That the debug session below then ran is also what says the
  debug plugin and the `lldb-server` really were in that package. A deploy
  whose package content did not change skips the packaging and the install,
  which took a deploy from 21 seconds to 9.
- **Running.** The ability is started with `aa start`, the run stays alive for
  as long as the application does by following its `hilog` output, and stopping
  it force-stops the bundle.
- **Running without installing.** With "Run without installing" set on the
  deploy step, the package holds a runner instead of the application. It is
  installed once, carries no Qt, and stays the same whatever the application
  and whatever Qt it is built with. Each run hands the application library and
  the Qt it needs over a channel on the device, and the runner maps them
  itself. Watched with a Qt Widgets project and a Qt 6.12 kit: build, package,
  sign, install and run, with the application's window on the tablet. The
  first run of a Qt copies it to the device before the start (19 files, 512 MB
  in about 10 seconds), and a later run of the same Qt skips that.
- **Debugging through the runner.** The runner starts the debug server, reports
  where it mapped each library, and holds `main()` back. The platform lets
  nobody write into text it made executable, so the libraries are placed at
  those addresses, and the runner is let go from a stop in `qtcHostWaiting`,
  which it calls while it holds. Watched stopping in a `MainWindow`
  constructor, with `main()` of the application and of the runner above it.
  It is slow: the stop came 3.5 minutes after the start, most of it spent at
  the loader's stops, where the memory map is read again each time.
- **Debugging through the platform's debug start.** From a host, an installed
  package on an arm64 device is started as DevEco Studio starts it (`aa start
  -D`, then `aa process -D` with the SDK's HarmonyOS `lldb-server`), and the
  application is let go through its ArkTS debugger after the attach. LLDB
  lists the application's libraries itself. Watched on a HAD-W32 with
  HarmonyOS 7.0.0.130 (API 26) and the command-line tools 26.0.1: a
  breakpoint on a line of `main()` and one in a global constructor hit, Break
  on Main, Interrupt (also during the start), Detach, Stop and Restart, with no
  server left on the device afterwards. The stop in `main()` came about 23
  seconds after the start, against 31 through the gate below. Setting
  `QTC_HARMONYOS_GATE_DEBUG` in Qt Creator's environment takes the gate
  instead. A Debug package deployed for this start carries no debug plugin and
  no `lldb-server` of its own; the deploy packs them only when the gate, the
  runner or Qt Creator's own package needs them.
- **Debugging.** The application starts the debug server itself, Qt Creator
  attaches through the `remote-ohos` platform, and the debugger stops.
- **Breakpoints.** A breakpoint set by function or by file and line resolves,
  in the application's own library as well as in Qt's, and is hit. It was
  watched with one in a widget destructor as the application was closed, and
  with one on the first line of `main()`.
- **Stopping before `main()`.** A debug build links against a small library of
  ours, which the loader initializes before the library that names it as a
  dependency, so before any static initializer of the application. It asks
  whether this launch is being debugged, starts the debug server, and then
  spins on an exported byte until the debugger clears it. What it asks is the
  device's own loopback: Qt Creator leaves a listener there for as long as a
  debug run lasts, through a reverse forward from a host and in its own
  process on the device, because nothing else reaches an
  application that early. The framework passes no environment, the parameter
  store is root-only, and a file the host writes cannot be read from the
  application sandbox. Watched stopping at the first line of `main()`, with
  the frames above it in Qt's HarmonyOS entry point. Nothing in the library
  comes from Qt, so a program that is not a Qt one is held the same way.
- **Symbolized frames**, for the libraries there is a local copy of. The
  platform reports no module list for a process it did not launch, so nothing
  would be loaded, and no frame could be named and no breakpoint placed. What
  fixes it is `placeMappedModules()` in the `remote-ohos` branch of
  `lldbbridge.py`: the memory regions of the process say which file is mapped
  where, so the lowest mapping of a shared object is taken as its load address
  and the copy on this side is placed there. The search paths it looks in are
  the ones the run already passes as `solibSearchPath`.

  The libraries of a HarmonyOS application land at an address that changes
  with every launch, which is why the addresses have to be read at attach time
  rather than assumed. Frames in the system libraries (the musl loader,
  `appspawn`, the OHOS framework) stay nameless, because there is no local
  copy of those to place.
- **Packaging Qt Creator itself.** Qt Creator's own sources, opened with a
  HarmonyOS kit, build, deploy and run on the device. A project declares what
  else belongs in its package in a `<target>-harmonyos-extras.json` file its
  build writes: resource directories, launch arguments, files that have to be
  executable. With `"device-toolchain": true` in it, the deploy step also packs
  the compiler, CMake and ninja from the device-hosted SDK into a native
  package (about 145 MB), and skips that again while nothing changed.
  `scripts/harmonyos/build_creator_for_harmonyos.py` builds and packages Qt
  Creator outside Qt Creator, with bmake, lldb and clangd in the native
  package as well. The device-hosted SDK does not have the first two, and its
  clangd is too old for Qt Creator.

### On the device

- **Kit.** Qt Creator detects the device it runs on as a build device, finds
  the toolchain, CMake, ninja and lldb its package carries, and creates a kit
  with that device as build and run device. Nothing has to be configured by
  hand apart from registering a Qt.
- **Building.** A CMake Qt Widgets project in the user's own storage
  configures and builds with that kit. So does the Qt Quick application the
  new project wizard creates, unchanged, and it runs: its window showed, and
  the dark mode button switched it.
- **Code model.** Qt Creator starts the clangd its package carries, with that
  clangd's own headers, unless the tool detection found another clangd on the
  path. Watched on a HarmonyOS 2-in-1 device running 7.0.0.130 (API 26) with
  SDK 26.0.1: a file that includes all of QtCore and `<arm_neon.h>` showed no
  problems.
- **Running.** A run of a Qt application is a run of the package that "Install
  on this device" installed. Another deploy configuration is refused with a
  message that says so, and so is a build without the deployment settings of
  harmonydeployqt, such as a qmake one, since nothing names its library. A
  plain executable runs in `qtchost` instead, because the device refuses to
  execute what it built. Watched with executables with and without QtCore:
  output, exit code, a crash and Stop showed as in a desktop run.
- **Debugging.** Qt Creator may not execute a file it wrote, so `qtchost` in
  its package maps the binary, reports where, and waits in `qtcHostWaiting`
  until the debugger has placed it and lets it go. Watched stopping at a
  breakpoint in `main()` of a project built on the device, 4 seconds after the
  start, with `main()` of `qtchost` above it.

- **Running an installed package.** With Qt tools that support it, Run
  starts the installed application and shows its standard output and
  standard error together in Application Output; Stop ends it, and a new Run
  stops the current one. Qt Creator listens on the device's loopback and
  opens the application with `aa start -U` and a URI of a scheme the package
  declares. Qt Creator needs `ohos.permission.CUSTOM_SANDBOX` for `aa`:
  without it `aa start` failed without output. The application proves that it
  holds the key made at deployment before Qt Creator hands over the arguments,
  and the ability checks the caller's user id. Watched on a HarmonyOS 2-in-1
  device running 7.0.0.130 (API 26) with SDK 26.0.0, before Qt Creator used
  `aa` for the start: an argument passed, output shown, a second Run replacing
  the first, Stop; a launch from `hdc shell`, with or without a forged caller
  id and `io.qt` parameters, made no connection and ended the application.
  With the start by `aa`, watched on the same device: the caller check accepted
  the launch, the output arrived, and Stop ended the application within a
  second, also while its main thread was blocked.
  Qt for HarmonyOS writes Qt's messages only to hilog, so the template also
  copies them to standard error, except those logged before the run connects
  and those that a message handler of the application takes; watched with
  `console.log()` on the same device.
  Standard output and standard error arrive on one stream and no exit code is
  reported, since the helper does not see how the application ends. The key
  is the main protection: another application can reach the loopback port and
  the package's URI scheme, and can keep a Run from connecting by flooding the
  port, but cannot answer the proof. The template requests
  `ohos.permission.INTERNET` for the connection, so every package made from it
  can use the network.

- **Installing on the device.** The device's kit has a deploy configuration,
  "Install on this device". It packages a debug build of an application from
  the application template of the Qt tools (`harmonyos/template` in the Qt),
  compiles its ArkTS records with es2abc and its resources with restool from
  the toolchain, packs it with the libraries the application needs, signs it
  with the signing material set in the preferences and installs it with `bm`,
  which `ohos.permission.ALLOW_USE_BM` allows (2-in-1 and PC, API 26, developer
  mode). In the sandbox of `ohos.permission.CUSTOM_SANDBOX`, `bm` refuses a
  package in the private storage of Qt Creator (error 9568269) and takes one in
  the user's folders. Qt Creator copies the signed package to a temporary folder
  in the user's folders for every installation, and removes the folder
  afterwards. Where no such folder can be created, it installs from the package
  folder as before. A crash, or a removal that fails (Qt Creator reports it),
  leaves the hidden folder `.qtcreator-install-` followed by random characters
  in the user's folders, and the user has to delete it. While the copy exists,
  the applications that can read the user's folders can read the key with
  which the installed application proves itself to Qt Creator, and the
  applications that can write there can replace the copy, which `bm` then
  installs if its signature is valid. The key stays valid for the installed
  build after the folder is gone. The application accepts a launch only from
  Qt Creator, checked by the caller's user id, and the connection also needs
  the token and port of the run, which are not in the package. They are in the
  arguments of `aa` while it runs.

  The template is for an application that links Qt Gui, Qt Widgets or
  Qt Quick and sets no HarmonyOS target property but its bundle name. The
  plugins of the QML modules it imports go to the libraries of the package,
  and the files of those modules and of its own QML modules (the directories
  below the build directory of the application target whose qmldir names a
  module, placed by the module's URI) go to the resource directory the
  platform looks for QML in. Permissions that the application asks for and
  the template does not request are added to the package when the system
  grants them to every application without asking the user, such as the
  network information that Qt Network asks for. Applications that ask for
  other permissions, and release builds, are refused. Deployment keeps the
  signed package in Qt Creator's app data directory. Watched from Qt Creator
  on the same 2-in-1: packaging, signing and installing, then Run.

- **Debugging an installed package.** A package made by "Install on this
  device" carries `libqtcwait.so` and the toolchain's `lldb-server`, declared
  as an executable of the package, which the installer then lets the
  application run. Debug starts the installed application, holds it before
  its own code runs, and attaches the device LLDB to the server the
  application started. Watched on the same 2-in-1: a breakpoint in `main()`
  hit 5 of 5 times, about 12 seconds after Debug including the deployment,
  then locals, stepping, Break on Main, Restart, Detach with Stop, and Stop.
  That was before Qt Creator started the application with `aa`. With `aa`,
  watched on a 2-in-1 running 7.0.0.136: the breakpoint, Stop at it, Detach
  with Stop, and Stop while the application starts or the debugger attaches.
  One earlier session, the first after the installation of Qt Creator, ended by
  itself before it reached the breakpoint; the cause is not known.

- **Tools on the path of the user's shell.** At start-up Qt Creator asks
  `/usr/bin/zsh -ic`, with `ZDOTDIR` set to the user's folder, for `$PATH` and
  appends the entries it does not have, so that the Terminal pane finds what
  the user's `~/.zshrc` puts there, such as the folders HarmonyBrew installs
  into. The shell runs in the background, so the entries are there a few
  seconds after the start and only for what Qt Creator starts after that. It
  is asked to stop after 10 seconds, and nothing changes if it fails or
  reports no path. Relative entries are ignored. A `ZDOTDIR` of the
  environment of Qt Creator is replaced, because its own home is its sandbox.
  An interactive zsh reads `~/.zshrc` at every start with the permissions of
  Qt Creator, so whoever can write that file, which includes the applications
  that can write the user's folders, runs code as Qt Creator and decides what
  is added to the path. The entries are appended, so they do not shadow a tool
  the system provides. Running the tools needs `ohos.permission.CUSTOM_SANDBOX`:
  an application without it got "Permission denied" for the `node` of
  HarmonyBrew. Watched on the same 2-in-1 with a
  package that requests it: with only `~/.local/bin` in `~/.zshrc` the
  Terminal pane gained that folder, and with the HarmonyBrew line
  `eval "$(~/.harmonybrew/bin/brew shellenv)"` added, `node` and a tool from
  `npm install -g` were found and `node -v` printed its version.

## Implemented but not confirmed

Written and built, but never yet watched doing its job from within Qt Creator:

- **Installing Qt through the maintenance tool.** Where there is one, the
  settings page installs Qt for HarmonyOS through it rather than from a Qt
  repository. Not run, because it changes the installation on the machine.

- **Ending an application with `aa force-stop`.** Run ends a running
  instance with `aa force-stop` before it starts the application. A Stop that
  the application does not answer within 3 seconds, or that comes after the
  start and before it has connected, ends it the same way, as does a start
  that fails or does not connect. So does Debug when the debugger ends before
  the application, except after Detach.
  Called by hand from Qt Creator's process on a HarmonyOS 2-in-1 device
  (API 26), `aa force-stop <bundle>` ended a running application and returned
  once the process was gone. In Debug, a Stop while the debugger attached
  stayed unanswered 3 of 3 times, and `aa force-stop` ended the application
  about 4 seconds after the Stop. Not reached on a device: a Stop of Run that
  stays unanswered or comes before the connection, a Stop while `aa start`
  runs, a start that does not connect while the application runs, a start that
  `aa` reports as failed or does not answer, and a Run that finds an instance
  running, because the install of the new package ended it first. A desktop
  test covers how a run reacts to these, with a script in place of `aa`. It
  does not cover a running instance, a Stop after `aa start` has answered and
  before the connection, and the end of a debugging session.

## What it needs

- Access to the Documents and Download folders for Qt Creator on the device,
  which the user grants. Only the packaging scripts add the request for it, so
  a Qt Creator that the deploy step packaged cannot open the folders until the
  user allows them in the settings of the device.
- A provisioning profile for the application, set as "Provisioning profile" in
  Preferences > SDKs > HarmonyOS. The device installs a package only under the
  bundle name the profile is issued for, and only such a package may be
  debugged, so the deploy step writes that bundle name into the package. The
  restricted permissions the application asks for have to be allowed by the
  profile, and Qt already asks for `ohos.permission.SYSTEM_FLOAT_WINDOW`. The
  deploy step lists in the Issues pane what the profile lacks.
- A Java runtime, which the signing tool and hvigor need, at most Java 23 (see
  below). Qt Creator puts the one `JAVA_HOME` names first.
- For Qt Creator on the device: the SDK Huawei publishes as "native-ohos-x64"
  (its payload is for arm64 despite the name) set as the device-hosted SDK
  when Qt Creator's own package is built in Qt Creator. That SDK has no
  packaging tools, so such a Qt Creator cannot package applications on the
  device. `scripts/harmonyos/build_creator_for_harmonyos.py` takes the
  command-line tools for HarmonyOS hosts instead, which also carry es2abc,
  restool, the packing tool and the signer built for the device.

## Not possible

- **Launching under the debugger.** The device allows `PTRACE_ATTACH` from
  inside an installed application, and refuses `PTRACE_TRACEME` everywhere. So
  the application starts the server and the debugger attaches, rather than the
  server starting the application. This is a property of the device, not
  something left to do. Stopping before the application's own code runs is
  nevertheless possible, by holding it from inside (see "Stopping before
  `main()`" above).

  A release build has no such library and is therefore only ever caught after
  it has started, which is where a breakpoint has to allow for: a location
  reached from `main()` resolves and is never hit, while a destructor or
  anything driven from the event loop works.
- **Loading what an application wrote.** The device refuses to `dlopen` or
  `execve` a file that was not installed with a package, whatever its location,
  mode or signature. That is why an application that Qt Creator builds on the
  device runs as an installed package, and why a plain executable goes through
  `qtchost`. The one exception found is `execve` in the sandbox of
  `ohos.permission.CUSTOM_SANDBOX`: it takes a signed file in the user's
  folders when the device allows applications from unknown sources.

## What the SDK makes awkward

Worked around here, but worth knowing when reading the deploy step:

- `hvigor` 6.0.2 deletes the generated project directly after its `PackageHap`
  task, and would take the finished package with it, so the package is copied
  out before the next run replaces the project. The 6.1 tools leave the project
  alone. Copying the package out costs nothing there and keeps both usable.
- The packing tool deletes the whole generated project as well when `hvigor`
  runs it on Java 24 or later, where `new File("")` came to mean the working
  directory. The next task then fails with "File is not exist" on
  `entry/oh-package.json5`. An `hvigor` daemon keeps the Java it was started
  with.
- `hvigor` signs only with material that DevEco Studio manages, so the package
  is signed here instead, with the `hap-sign-tool` of the SDK.
- `harmonydeployqt` stages the third-party runtime dependencies only if it is
  told where they are, and `qt.toolchain.cmake` points it at the directory of
  the machine Qt was built on, which exists for a Qt built here and not for an
  installed one. The kit therefore carries the configured location as
  `QT_ADDITIONAL_PACKAGES_PREFIX_PATH`. The debug server it stages in no case,
  so that one is put into the package afterwards. Nor does it follow what a
  plugin it stages needs in turn (the JPEG one wants `libjpeg.so`), so the
  deploy step reports by name what no directory supplies.
- The `ohos` mkspec stops with an error unless `NATIVE_OHOS_SDK` is set in the
  environment. A HarmonyOS Qt version sets it when it evaluates its mkspec, but
  when Qt Creator first reads a Qt, before it knows what kind it is, the mkspec
  cannot be evaluated and says nothing about the platform. A Qt version is
  therefore recognized by the name of its mkspec. The Qt online installer
  registers Qt for HarmonyOS
  as a desktop Qt (QTCREATORBUG-34793), and with no ABI, so such a Qt gets its
  HarmonyOS kit by its mkspec too, with the ABI read off `libQt6Core.so`.
- `hdc` writes a log file for every invocation into `TMPDIR`, and the device
  detection runs it every five seconds, so Qt Creator points it at a directory
  that goes away with the session.
- A native package declared "public" shares one namespace on the device with
  every other one, so two applications that each carry an `lldb-server` could
  not both be installed. The packages built here are "private".
