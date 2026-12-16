# How running and debugging on HarmonyOS works internally

A reading companion to the code, written because the run and debug paths are
not shaped by what an IDE would normally do but by what this device refuses.
Every unusual move below exists because of one of the refusals in the next
section. Source of truth is the code in `src/plugins/harmonyos` and
`share/qtcreator/harmonyos`; the plugin's own `README.md` says what was watched
working and what was not, and is not repeated here.

Two directions are covered, and they are not the same code:

* Qt Creator on a Linux host, the device as a target. Everything goes through
  `hdc`.
* Qt Creator on the device, the device as a build device. No `hdc` is reachable
  from inside an application sandbox, so almost nothing of the first route
  applies.

## What the device refuses, and what it grants

These are the constraints the rest of the document is a consequence of. All of
them were measured on a consumer HAD-W32.

* `PTRACE_TRACEME` is refused everywhere. So nothing can be launched under a
  debugger, and the debug server has to be started from inside the process it
  will debug.
* `PTRACE_ATTACH` is allowed from inside an installed application that was
  signed with a debug profile. That is the one opening the whole debug path
  goes through.
* `execve` of a file an application wrote itself is refused, and so is
  `dlopen` of it. The SELinux type of the application's own storage carries no
  execute bit.
* `PROT_EXEC` on anonymous memory is granted to a debug-signed application, but
  only while the platform's "jit" `prctl` is on. A plain `mprotect` is refused
  with `EINVAL`.
* An application gets no environment from the framework, the parameter store is
  root-only, and a file the host writes is not readable from the application
  sandbox. So there is no ordinary way to tell a launch anything.
* The device's own loopback is reachable from an application, and `hdc` can put
  a listener on it with a reverse forward (`hdc rport`). That is the only
  channel into a launch, and it is used twice, for two different questions.
* From inside an application sandbox the `aa` command is not reachable, and the
  only Want an application may send is an implicit one. So Qt Creator on the
  device starts things by URI scheme, not by name.
* A package may not `dlopen` a library that was not installed with it.
* The system has its own debug start, the one DevEco Studio uses: `aa start -D`
  holds the application in its ArkTS runtime, and `aa process -D` starts a
  command in the application's context. It runs only the SDK's own
  `lldb-server` (`default/hms/native/lldb`), only from below
  `/data/local/tmp/debugserver`, and only reachable over `hdc`. So it
  serves a host, not Qt Creator on the device.

## The moving parts

Ports, from `harmonyosconstants.h`:

| Port | Name | Direction | What it means |
|---|---|---|---|
| 8123 | debug | forward | the debug server inside the application |
| 8124 | gate | reverse, or a listener on the device | "this launch is being debugged" |
| 8126 | channel | reverse | "here is the application to run" |
| 8022 | ssh | forward | the terminal environment, gone since 2026-09 |

Pieces that travel to the device:

* `qtcwait.cpp` to `libqtcwait.so`. A constructor that holds a debug build at
  startup. Compiled on demand by `Sdk::waitLibrary()` with the SDK's clang,
  cached under `userResourcePath("harmonyos")`, and built again when the
  source in `share/qtcreator/harmonyos` or the compile arguments change
  (`libqtcwait.so.stamp`). In every Debug package, because the kit links every
  debug build against it.
* `qtcrunner.cpp` plus `qtcload.cpp` to `libqtcrunner.so`. Takes the
  application's place in the package when running without installing.
  `Sdk::runnerLibrary()`, same mechanism.
* `qtcdebugplugin.cpp` to `libqtcdebug.so`. A `QGenericPlugin` that starts the
  debug server from inside the process. Only in a Debug package that is
  debugged through the gate and is not a runner package. With it, the deploy
  adds the INTERNET permission the gate's connections need; an application
  that links Qt Network has the permission anyway. The deploy moves the built
  package out of the generated project, so the next deploy generates the
  project again and the manifest loses a permission only the plugin needed; a
  plugin file left over is removed.
* `lldb-server` from the SDK, and `qtchost`, both inside the `qtctools` native
  package at `/data/app/qtctools.org/qtctools_1.0/bin`. The `lldb-server` is
  only in Debug packages: one that is debugged through the gate, a runner
  package, and a package with native package files of its own, such as Qt
  Creator's.
  Which debug start a package is made for is decided as at debug time
  (`usesPlatformDebugStart()`), so a package for the platform's debug start
  carries neither the plugin nor the server, and without other native package
  files no native package at all.
* `bin/lldb-server` of the device toolchain, as
  `libs/arm64-v8a/libqtclldbserver.so`. Every package that "Install on this
  device" makes carries it among its libraries, together with
  `libqtcwait.so`, and declares it in `executableBinaryPaths` of
  `module.json`, so that the installer keeps it executable. It gets no entry
  in `pkgContextInfo.json`. The step fails when restool's `module.json` no
  longer declares it. A toolchain without the server gives a package without
  it. `stagePackageLibraries()` keeps the order: `libqtcwait.so` before the
  library walk, which would otherwise report it missing, the context
  information next, and the server last. When `libqtcwait.so` cannot be built
  and the application library needs it, the step fails.

## Running from a host

`HarmonyOsRunWorkerFactory` in `harmonyosrunconfiguration.cpp`. The recipe is a
task tree, and its shape is dictated by two facts: `aa start` returns as soon
as the ability was launched, so it cannot stand in for the application's
lifetime, and `hilog` keeps waiting once the process is gone, so it cannot say
when the run ended either.

1. The bundle name is read out of the generated `AppScope/app.json5`, comments
   stripped first because the file is JSON5 and a commented-out entry would
   otherwise be picked up. Without a bundle name there is nothing to launch:
   the device installs only under the name the provisioning profile is for.
2. `aa force-stop` the bundle. A launch reaches a running instance instead of
   starting one, which would silently make the run a no-op.
3. `aa start -a QAbility -b <bundle> -m entry`. Launch arguments come from the
   project's `<target>-harmonyos-extras.json` and are passed as
   `--ps io.qt.appArgsJson '<json>'`, quoted because `hdc` hands the whole line
   to a shell on the device.
4. `pidof -s <bundle>` until it answers.
5. In parallel: `hilog -P <pid>` feeds the application output pane and keeps
   the run alive, and a one-second `pidof` loop is what ends the run when the
   process is gone.
6. `aa force-stop` again on the way out.

## Running without installing

The "Run without installing" setting. Installing a package costs about a minute
of packaging, signing and installing per run, and only the application library
actually changes between runs.

The package holds `libqtcrunner.so` in the application's place, and the
application library is dropped from it, which is what keeps the package
identical across edits so it is installed once instead of once per run. The
package is started by its bundle name and declares no scheme, so it does not
answer Qt Creator on the device. At every run:

1. Qt Creator opens a `QTcpServer` on a free host port and `hdc rport`s the
   device's 8126 to it, after removing a stale reverse forward left by a run it
   did not get to clean up after.
2. The runner's `main()` connects to 8126 on the device's loopback and is sent
   a four-byte length and that many bytes, which it writes to
   `/data/storage/el2/base/files/qtcrun/libapp.so`.
3. `QtcLoad::load()` maps it, `QtcLoad::lookup()` finds `main`, and the runner
   calls it as the loader would have. Nothing creates a `QApplication`: the
   Qt main thread, the ability and the platform plugin's surface are already in
   place from the template, and stay valid.
4. The channel stays open for the run. Whatever the runner writes to it lands
   in the application's output, which is the only diagnostic it has before Qt
   is up. Closing it is how the runner says `main()` returned.

Arguments ride ahead of the application on the same channel, announced by
`0xffffffff`, a length no application can have. They are only sent where the
launch cannot carry them.

What this costs in fidelity: the run happens under the runner's identity, so
anything that depends on the application's own manifest has to be checked with
a real installed package.

## Running from Qt Creator on the device

`handoverRecipe()`, selected by a compile-time `Q_OS_OHOS` rather than by
anything the build device says, because a build device reports the Linux its
toolchains target.

The channel is the same, and it is simpler: an application's loopback is the
device's own loopback, so port 8126 is bound directly and no forward is needed.
What is harder is starting the runner at all. `aa` is not reachable and only an
implicit Want may be sent, so the runner package, `qtcrunner.hap`, declares
the `qtcrun` scheme and Creator sends
`QDesktopServices::openUrl("qtcrun://run")`.

Without a package that declares the scheme, the device refuses the URL at
once. Two consequences worth knowing when this fails otherwise. The runner has
30 seconds to ask, and if it does not, the likely cause is that it is already
running, since a launch reaches a running instance. A second installed package
that declares `qtcrun` has the same effect: the platform shows "Open with"
instead of starting the runner, and the 30 seconds run out. And stopping it is
not possible at all: force-stopping an ability is not something an application
may do, so cancelling the run closes the channel and says so, and the
application keeps running.

## Debugging an application on the device, from a host

`HarmonyOsDebugWorkerFactory`. An installed package on an arm64 device is
debugged through the platform's debug start, when the SDK has the HarmonyOS
`lldb-server`. Anything else, and any run with `QTC_HARMONYOS_GATE_DEBUG` set in
Qt Creator's environment, takes the gate in the next section.

`platformDebugRecipe()`:

1. **Copy the server.** `rm -f`, `hdc file send` and `chmod 755` of the SDK's
   `lldb-server` to `/data/local/tmp/debugserver/qtcreator-debug/`, on every
   run: a size or checksum test would cost as much as the copy. All
   applications share this one copy, so nothing piles up on the device. A
   server that still runs keeps its old file through the `rm -f`, but the
   `gdbserver` it starts for an attach comes from the newest copy. The shell
   user may not rename or link files there, so the copy cannot be replaced in
   one step: two runs that copy at the same moment can still disturb each
   other.
2. **`aa start ... -D`.** The application is started and waits in its ArkTS
   runtime before any of its code runs, Qt included, so a breakpoint in a
   global constructor is reached.
3. **`pidof`** until it answers.
4. **`aa process ... -D "<server> platform --listen unix-abstract:///<bundle>/<socket>"`.**
   `hdc` quotes an argument with spaces itself, so the command is passed as
   one plain argument. A server without `--server` serves one connection, so
   each run names its own socket.
5. **Forward the ArkTS debugger** (`ark:<pid>@Debugger`) to a free host port,
   and hand the port to the bridge in `QTC_HARMONYOS_ARK_PORT`.
6. **Attach.** LLDB's `remote-ohos` platform connects with
   `unix-abstract-connect:///<bundle>/<socket>` and makes its own `hdc`
   forwards; `HDC_UTID` picks the device. With the run's solib search path as
   `target.exec-search-paths`, LLDB lists the application's libraries itself,
   so nothing is placed from the memory map.
7. **Let the application go.** At the first running state after the attach,
   the bridge (`releaseFromArk()`, `arkrelease.py`) speaks just enough of the
   DevTools protocol to the ArkTS debugger: `Runtime.enable`,
   `Debugger.enable`, `Runtime.runIfWaitingForDebugger`, and `Debugger.resume`
   at the first pause. A failed connect or attach lets it go too. Neither a
   closed connection nor a removed forward does, so when the debugger ends
   before the release, killed or crashed, the application is still waiting.
8. **End an unused server.** Nothing but a connection ends one, not even the
   end of the application, so every run that started one connects to it and
   holds the connection open half a second. A server that served the debugger
   is gone already; hdc closes such a connection at once. That is also what a
   server started less than two seconds ago does while it does not listen yet,
   so the connection is tried again until then.
9. **Stop a waiting application.** After the debugger ends, `aa dump -a` says
   whether the application's mission is still waiting (`state #INITIAL`). It
   is asked again for three seconds, then once more, and if that last answer
   still says waiting, the application is force-stopped and the run ends. A
   dump that fails stops nothing. Every start passes through that state, so an
   application that needs longer to come up after a failed attach is stopped
   too.

Detach and Stop work as in the gate way; a detached application keeps
running.

The package needs nothing of ours for this start, so a Debug deploy for it
leaves out the debug plugin and the packed `lldb-server`.

## Debugging from a host through the gate

Because `PTRACE_TRACEME` is refused, the shape
is inverted from the usual one: the application starts the server and the
debugger attaches.

A Debug deploy made for this start packs the debug plugin and the
`lldb-server`. A package made for the platform's debug start has no debug
plugin, and the `lldb-server` only when it has native files of its own; that
is the state after `QTC_HARMONYOS_GATE_DEBUG` was set without a new deploy.
So for a Debug build whose deploy configuration has an enabled HarmonyOS
Package step, the recipe first checks that the last packaging in the build directory packed
the `lldb-server` and the generated project still has the debug plugin, and
asks for a deploy instead of waiting 30 seconds for a server that never starts.
The plugin also stands for the INTERNET permission, which the deploy adds with
it. When only the plugin is missing, the message also points at the deploy
output, because a deploy that cannot build the plugin still succeeds. Other
build types and other deploy configurations are not checked.

1. **The gate.** A `QTcpServer` on a free host port, with the device's 8124
   reverse-forwarded to it for as long as the run lasts. A stale forward is
   removed first, as with the channel.
2. **force-stop, then `aa start`** with `--ps io.qt.appArgsJson
   '["-plugin","qtcdebug:8123"]'`. Loading the debug plugin through Qt's
   generic plugin mechanism is what starts the server without the application
   knowing anything about it.
3. **The application decides whether it waits.** A debug build is linked
   against `libqtcwait.so`: the kit inserts `-Wl,--no-as-needed <path>
   -Wl,--as-needed` into the three `*_LINKER_FLAGS_DEBUG` variables, because
   nothing references the library and only being a `DT_NEEDED` entry makes the
   loader initialize it before the library that names it, which is before any
   static initializer of the application and before `main()`. Its constructor
   connects to 8124 on the loopback. A refused connect is an ordinary launch
   and it returns at once. Otherwise it says
   `hello pid <n> uid <n> name <process>` (an application's process is named
   after its bundle) and waits up to 10 seconds for `go` (return at once) or
   `hold`. The host's reverse
   forward answers neither and closes the connection, which counts as a hold.
4. **If it is waiting**, `libqtcwait.so` forks `lldb-server platform --listen
   *:8123 --socket-file <file>` itself, waits until the server has written the
   file, removes it, and then spins for up to 60 seconds on an exported
   `volatile bool qtc_waitForDebugger`. The server is the first one that
   executes of the native package's
   `/data/app/qtctools.org/qtctools_1.0/bin/lldb-server` and the package's own
   `/data/storage/el1/bundle/libs/arm64/libqtclldbserver.so`, else `lldb-server`
   from `PATH`; the child tells the parent over a pipe which one it executed.
   Each gets `LLDB_DEBUGSERVER_PATH` set to its own path, because the platform
   looks for its `gdbserver` as `lldb-server` beside itself. After a `hold` it
   also says `ready <server>` (or `error <text>` when the server did not
   start), then `released` or `error timed out`, and a closed gate ends the
   hold. It also fills an exported `char qtc_launchDump[1024]`, which the
   debugger reads straight out of the process, because nothing else reports
   from that point: `hilog` carries nothing this early.
5. **A platform, not a bare server.** Both the plugin and the wait library
   start `lldb-server platform`, and the run parameters set
   `lldbPlatform("remote-ohos")`. The reason is the next step.
6. **Wait for the port, not the process.** The application starts the server a
   little after its own process appears, so the recipe polls `netstat -ln` for
   8123 in `LISTEN` for up to 30 seconds, then `hdc fport tcp:8123 tcp:8123`.
7. **Attach**, with `AttachToRemoteServer`, `skipDebugServer`,
   `useContinueInsteadOfRun` and the pid the launch produced.
8. **Place the modules.** The platform reports no module list for a process it
   did not launch, so without this nothing is loaded, no frame can be named and
   no breakpoint can be placed. `placeMappedModules()` in the `remote-ohos`
   branch of `lldbbridge.py` reads the process memory regions, which do say
   which file is mapped where, takes the lowest mapping of each shared object
   as its load address, and places the local copy there. The search paths are
   the run's own `solibSearchPath`: the build directory,
   `harmonyos-build/entry/libs/arm64-v8a` and the Qt version's `qtSoPaths()`.
   Addresses change with every launch, which is why they are read at attach
   time rather than assumed. Frames in the musl loader, `appspawn` and the OHOS
   framework stay nameless, because there is no local copy to place.
9. **Release the application.** `releaseApplication()` pokes the
   `qtc_waitForDebugger` byte in `libqtcwait.so` to zero. It is tried after
   every placement rather than once, because that library is mapped together
   with the application's own one, which the framework opens long after the
   process starts.
10. **Keep placing.** `watchLoaderForMappedModules()` sets a breakpoint on
    `_dl_debug_state`, which the loader calls after mapping an object and
    before running its initializers, with a script callback that returns
    `False` so the stop never reaches the engine. That is what lets a library
    loaded later be placed while a breakpoint in it can still resolve.

A release build carries no wait library and is therefore only ever caught after
it has started, which is what a breakpoint has to allow for: a location reached
from `main()` resolves and is never hit, while a destructor or anything driven
from the event loop works.

## Debugging what was built on the device

`HarmonyOsBuildDeviceDebugWorkerFactory` picks one of three ways: an
application library deployed with "Install on this device" is debugged as
the installed package (next section), any other application library through
the runner, and a plain executable in `qtchost`, which is the awkward case
below.

A binary the device just built cannot be debugged where it runs: the
environment that compiled it may not be traced at all, and Qt Creator may not
execute a file it wrote itself. Inside Qt Creator's own application both are
allowed, so the binary is hosted rather than executed.

`qtchost`, from Creator's own package, takes a gate port and a path. It maps
the binary with `QtcLoad::load()`, looks up `main`, reports
`pid <n> slide 0x<n>` over the gate, and then blocks on a `read()` of one byte
before calling it. Creator meanwhile starts `lldb-server platform --listen
*:8123` from the package, polls the port by connecting to it, attaches with
`continueAfterAttach(false)`, and feeds the debugger

    target modules add <path>
    target modules load --file <name> --slide <slide>

because neither the pid nor the slide is known before `qtchost` reports it. The
byte that releases `main()` is written on `RunControl::started`, which is when
breakpoints in the binary can actually be hit. The symbol file is the host path
rather than a device path, because the debugger runs where the build does and
not where the process is. A gate nothing listens on means an ordinary run, and
`qtchost` says so and runs the binary unheld.

A plain executable, which the runner does not load, goes the same way in a
normal run, because the device would refuse to execute it:
`HarmonyOsBuildDeviceRunWorkerFactory` starts `qtchost` with port 0, which
connects to nothing, says nothing and runs the binary unheld. Its output, input
and exit code are the program's. Being hosted shows in three places:
Application Output starts with `Starting .../qtchost 0 <program> ...` and names
`qtchost` again in the line about how the run ended, the program sees `qtchost`
as its executable (`/proc/self/exe`, the prefix of `err()` and `warn()`), and
a stripped executable reports that it has no `main()`.

## Debugging an installed package on the device

`installedDebugRecipe()`, for the "Install on this device" deploy
configuration. The platform starts the package, so the application can only
hold itself, and it does it the way a host debug start does, with the gate on
the device:

1. **The package.** `PackageOnDeviceStep` always stages `libqtcwait.so`, and
   the toolchain's `lldb-server` as `libqtclldbserver.so` declared in
   `executableBinaryPaths` (see "Pieces that travel to the device"). The
   package is signed like any other. `libqtcwait.so` finds that server in
   `/data/storage/el1/bundle/libs/arm64`, because the package has no native
   package. Before it removes its work folder, the step writes
   `<package>.debug-info` beside the signed package: the bundle name, whether
   the server is in the package and declared in the `module.json` that restool
   wrote, whether it staged `libqtcwait.so`, and whether the application
   library needs it. `InstallOnDeviceStep` copies it to
   `<package>.debug-installed` once `bm install` succeeded, so that the note
   always describes what the device has. The device kit links debug shared
   and module libraries against `libqtcwait.so`, but not executables, which
   run through `qtchost`.
2. **The check.** Each time the run starts, also on a re-run or Restart, the
   recipe first checks that the toolchain
   has `bin/lldb-server` and, from `<package>.debug-installed`, that the
   installed package carries them and that the application library needs
   `libqtcwait.so`. A failed check ends the run with what to do; such a
   package is not handed to the runner instead. A build without an
   application library, such as a plain executable, is not debugged this way.
3. **The gate.** A connection to 8123 first ends a platform server that an
   earlier start left behind. Then a `QTcpServer` on 8124 of the loopback. A
   `hello` that names the installed bundle and does not come from Qt
   Creator's own uid gets `hold`, any other one `go`. After the `hold` the
   listener stops listening, so a later launch is an ordinary one. The events
   of the held connection reach the recipe queued, because they may end the
   gate and with it the connection that reads them. A line longer than 4 KB
   counts as an error. A launch that connects in the moment the listener
   closes is closed without an answer and holds as if a host had answered,
   until its wait ends after a minute. The gate believes what a `hello`
   says, as on a host: any application on the device can name the bundle.
4. **The start.** The installed run, as without debugging, with its output
   channel and Stop. The start is reported by the debugger.
5. **Attach** on `ready`, to `127.0.0.1:8123` with the reported pid, the
   application library as symbol file, and its folder, the device Qt and Qt
   Creator's own `libqtcwait.so` in the search path. The bridge releases the
   application as on a host.
6. **The end.** The held connection stays open until the run ends. After
   Detach the run stays with Stop, like a run through the runner. A server
   of a held application that was not released is ended by taking its one
   connection. A Stop before the debugger attached ends the run without an
   error.

## The loader

`qtcload.cpp` is what both the runner and `qtchost` rest on, and it exists
purely because of the exec and `dlopen` refusals. It reads the file, copies the
segments into anonymous writable memory, applies the relocations by hand
(including `DT_RELR` packing, which is newer than the device's musl `elf.h`),
and hands only the text pages to `mprotect` bracketed by the jit `prctl`.

Four things in it are not obvious and each was a failure first:

* **Dependencies are not loaded by it.** Symbols are resolved with `dlsym`
  against what the process already holds, which is the point: the runner
  already has Qt, so only the one library the user just built goes through this
  path. The `DT_NEEDED` entries that the platform will load are loaded by the
  real loader, and the handles are kept, because an application library that
  was itself `dlopen`ed `RTLD_LOCAL` keeps its whole dependency tree out of the
  global scope and then `RTLD_DEFAULT` finds not a single Qt symbol.
* **Exceptions.** The unwinder finds an ordinary library's frames by walking
  the loader's list of images, which this one is not in, so a throw would reach
  no handler and terminate. The frames are handed over one at a time to LLVM's
  unwinder registry, the way a JIT does. `framesRegistered` in the runner's own
  output is the check.
* **`main()` is often not in `.dynsym`.** An executable exports it only when
  linked with `-rdynamic`, but an unstripped build names it in `.symtab`, which
  is in the file and not in any segment, so the local symbols are kept
  separately.
* **Versioned sonames.** A package carries its libraries flat and unversioned,
  because installing a HAP unpacks no symbolic links, so what is there is
  `libQt6Core.so`. A Qt built on the device has an ordinary versioned soname,
  so an application built against it asks for `libQt6Core.so.6`, the same
  library under a name the packaged one does not have. Only the file name
  differs, so the request is answered with the packaged library.

## Where to look

Under `src/plugins/harmonyos/`:

| File | What is in it |
|---|---|
| `harmonyosrunconfiguration.cpp` | both run recipes, the channel, the extras |
| `harmonyosdebugsupport.cpp` | the debug recipes, the platform's debug start, the gate |
| `harmonyosconstants.h` | the ports and the device paths, with the why |
| `harmonyosconfigurations.cpp` | the kit, and the debug link flags |
| `harmonyosdeploystep.cpp` | packaging, signing, installing, what ships when |

Under `share/qtcreator/`:

| File | What is in it |
|---|---|
| `harmonyos/qtcwait.cpp` | holds a debug build at startup |
| `harmonyos/qtcdebugplugin.cpp` | starts the server in-process |
| `harmonyos/qtcrunner.cpp` | takes the application's place |
| `harmonyos/qtchost.cpp` | hosts a binary built on the device |
| `harmonyos/qtcload.cpp` | the hand-rolled ELF loader |
| `debugger/lldbbridge.py` | `remote-ohos`, `placeMappedModules()`, `releaseFromArk()` |
| `debugger/arkrelease.py` | lets a held application go through its ArkTS debugger |
