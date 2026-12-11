# Environment Variables

This lists the environment variables that change how Qt Creator behaves.
Most of them are meant for debugging Qt Creator itself, for working around
problems, or for testing, and are not part of a stable interface: they can
change or disappear between releases.

Variables read with `Utils::qtcEnvironmentVariable()` (most of the ones
below) are looked up in Qt Creator's *modified* system environment, so they
can also be set in **Preferences > Environment > System > Environment**.
Variables read with `qEnvironmentVariable()` or `qgetenv()` must be set in
the environment Qt Creator is started from. Variables read once at startup or
cached in a static only take effect after a restart.

"Set" means that the variable is defined, with any value, unless the
description says otherwise.

## Startup and Application

| Variable | Effect |
|---|---|
| `QTCREATOR_DISABLE_NATIVE_MENUBAR` | If set, the menu bar is shown inside the main window instead of using the native (global) menu bar. This also happens automatically on Unity desktops. |
| `QTCREATOR_TEMPLATES_PATH` | Additional directories (separated by the platform's path list separator) that are searched for JSON wizard templates. |
| `QTC_DO_NOT_PROPAGATE_LD_PRELOAD` | If set, `LD_PRELOAD` is removed from the environment that Qt Creator passes on to processes it starts. |
| `QTC_FORCE_DEFAULT_PROJECTS_DIRECTORY` | Overrides the projects directory (**Preferences > Build & Run > General**) with the given path. |
| `QTC_HELPVIEWER_BACKEND` | Selects the default help viewer backend by ID (for example `textbrowser`, `qtwebengine`, `litehtml`, `native`). Falls back to the default with a warning if the backend is not available. |
| `QTC_IGNORE_PLUGIN_VERSION_CHECK` | If set, a plugin dependency is satisfied by a matching plugin ID alone, regardless of version. Intended for out-of-tree plugin development. |
| `QTC_LEARNING_RECOMMENDATIONSDIR` | Directory that contains the `recommendations.json` for the **Learning** welcome page, instead of the built-in one. |
| `QTC_SHOW_QTQUICKDESIGNER_DEVELOPER_UI` | If set, preference categories hidden with the `HideOptionCategories` setting are shown anyway. |
| `QTC_USE_CRASH_HANDLER` | Enables the crash handler (only in builds with the crash handler). `1`, `all` or `yes` enables it for all Qt Creator binaries; otherwise a comma-separated list of binary names to enable it for. |
| `QTC_USE_EXAMPLE_CATEGORIES` | If set, examples on the welcome page are always sorted into categories. |
| `QT_QPA_PLATFORM` | Standard Qt variable. In builds configured with `QTC_FORCE_XCB`, Qt Creator forces `xcb` on GNOME Wayland sessions unless this variable is set; set it to `wayland` to run on Wayland anyway. |
| `QT_SCALE_FACTOR_ROUNDING_POLICY` | Standard Qt variable. If set, Qt Creator does not apply its own high-DPI scale factor rounding policy setting. |

## Projects and Build Systems

| Variable | Effect |
|---|---|
| `QBS_LOG_LEVEL` | Log level that is passed to the Qbs session for each request. |
| `QTC_CMAKE_JUNCTIONS_DIR` | (Windows) Directory where the CMake junctions are created. Can also be set in the project environment. |
| `QTC_CMAKE_JUNCTIONS_HASH_LENGTH` | (Windows) Length of the hash used in junction names (4 to 31). Can also be set in the project environment. |
| `QTC_CMAKE_USE_JUNCTIONS` | (Windows) Overrides the setting for using junctions for CMake source and build directories (`1` or `0`). Can also be set in the project environment. |
| `QTC_DEFAULT_BUILD_DIRECTORY_TEMPLATE` | Default for the build directory template. Default: `./build/%{FileSystemFriendly:%{Kit:Name}_%{BuildConfig:Name}}`. |
| `QTC_DEFAULT_WORKING_DIRECTORY_TEMPLATE` | Default for the working directory template of run configurations. Default: `%{RunConfig:Executable:Path}`. |
| `QTC_EXTENSION` | File extension used for the per-user project settings file instead of `.user`. |
| `QTC_PROJECT_NO_COMPRESS` | If set, folder nodes in the project tree are not compressed (single-child folders are not merged). |
| `QTC_QBS_PROFILING` | If set, Qbs operations report how long they took in **General Messages**, and Qbs is asked to log timing information. |
| `QTC_SHARED_EXTENSION` | File extension used for the shared project settings file instead of `.shared`. |
| `QTC_USER_FILE_PATH` | Absolute path of a directory in which the `.user` files are stored, instead of next to the project files. The project's directory hierarchy is recreated below it. |
| `VCPKG_ROOT` | Default for the vcpkg installation path. |
| `ZEPHYR_BASE` | Default Zephyr workspace directory (its parent directory). |

## C++ Code Model and Clang Tools

| Variable | Effect |
|---|---|
| `CLANG_FORMAT_CACHE_TIMEOUT` | Time in milliseconds that the ClangFormat style of a file is cached. Default: 1000. |
| `QTC_AUTOTEST_DISABLE_PREFILTER` | If set, the C++ test parsers do not prefilter files by the macros they contain, but parse all files. |
| `QTC_CLANGD_COMPLETION_RESULTS` | Default for the maximum number of completion results requested from clangd (`--limit-results`). Default: 100. |
| `QTC_CLANGD_CORE_DUMPS` | If set, clangd processes are allowed to write core dumps. |
| `QTC_CLANGD_CPU_BLACKLIST` | Colon-separated list of `-mcpu` values that are filtered out of the compiler options passed to clangd. |
| `QTC_CLANGD_RENAMING` | If set to `0`, renaming does not use clangd's rename functionality. |
| `QTC_CLANG_CMD_OPTIONS_BLACKLIST` | Semicolon-separated list of compiler options that are filtered out of the options passed to clangd and the clang tools. |
| `QTC_CLANG_CSA_CMD_APPEND`, `QTC_CLANG_TOOLS_CMD_APPEND` | Additional arguments that are appended to the command line of Clang-Tidy and Clazy runs. |
| `QTC_CLANG_CSA_CMD_PREPEND`, `QTC_CLANG_TOOLS_CMD_PREPEND` | Additional arguments that are prepended to the command line of Clang-Tidy and Clazy runs. |
| `QTC_CLANG_DONT_DELETE_OUTPUT_FILES` | If set to `1`, the temporary output files of the clang tools are not deleted. |
| `QTC_CLANG_NO_DIAGNOSTIC_CHECK` | If set to a non-zero number, diagnostic options entered in diagnostic configurations are not validated. |
| `QTC_CLANG_USE_TOOLCHAIN_MACROS` | If set to a non-zero number, the toolchain's predefined macros are passed to the code model for all toolchains, not only for custom, QNX, WebAssembly and bare metal ones. |
| `QTC_DUMP_PROJECT_INFO` | If set to `1`, the project information that the C++ code model receives is dumped to files for debugging. |
| `QTC_FIND_ERRORS_INDEXING` | If set to `1`, indexing reports parse errors (for debugging the built-in code model). |
| `QTC_LOOKUPCONTEXT_DEBUG` | If set, the built-in C++ code model prints debug output for name lookup and expression resolution. |
| `QTC_NO_CODE_INDEXER` | If set to `1`, disables the built-in C++ indexer. If set at all, disables the QML/JS indexer. |
| `QTC_NO_QML_CODE_INDEXER` | If set, disables the QML/JS indexer. |

## Debugger

| Variable | Effect |
|---|---|
| `DEBUGINFOD_CACHE_PATH`, `DEBUGINFOD_TIMEOUT` | Standard variables. Cache directory and timeout used for debuginfod downloads by the profiler's symbolizer. |
| `DEBUGINFOD_URLS` | Standard variable. Default for the debuginfod servers used by GDB and the profiler's symbolizer. |
| `QTC_DEBUGGER_MULTIPROCESS` | If set to a non-zero number, the run configuration's debugger settings show the option for debugging all child processes. |
| `QTC_DEBUGGER_NATIVE_MIXED` | Overrides whether native mixed (C++ and QML) debugging is used: `1` or `0`. |
| `QTC_DEBUGGER_PATH` | Path of a debugger executable that is used instead of the one configured in the kit. |
| `QTC_DEBUGGER_PYTHON_VERBOSE` | If set, the debugging helpers pass on Python exceptions and print more verbose output. |
| `QTC_DEBUGGER_USE_BRIDGE` | Experimental. If set, GDB debugging uses the new bridge engine instead of the classic GDB engine. |
| `QTC_ENABLE_NATIVE_DAP_DEBUGGERS` | If set to a non-zero number, native debuggers that speak DAP can be used. |
| `QTC_QMLDEBUGGER_FILEEXTENSIONS` | Semicolon-separated list of file extensions that are treated as QML for breakpoints. Default: `.qml;.js;.mjs`. |
| `QTC_USE_GENERIC_DEBUGGER` | Forces the new generic debugger backends on (`1`) or off (`0`), regardless of the setting. |
| `QTC_USE_PTY` | (Unix) If set, the debugged application gets a pseudo terminal for its input and output. |

## Devices and Platforms

| Variable | Effect |
|---|---|
| `ANDROID_SDK_ROOT` | Default Android SDK location. |
| `ANDROID_USER_HOME`, `ANDROID_SDK_HOME`, `ANDROID_AVD_HOME` | Standard Android variables, used to find the Android user directory and AVDs. |
| `BOOT2QT_QDB_FILEPATH`, `BOOT2QT_FLASHWIZARD_FILEPATH` | Paths of the `qdb` tool and the flashing wizard for Boot2Qt, overriding the settings. |
| `DEVECO_SDK_HOME` | Default HarmonyOS SDK location. |
| `GIT_SSH` | Standard variable. SSH executable used for Gerrit. |
| `JAVA_HOME` | Default JDK location. |
| `QTC_CMDBRIDGE_ANSWER_TIMEOUT` | Time in seconds to wait for an answer when deploying the command bridge. Default: 30. |
| `QTC_CMDBRIDGE_WATCHDOG_TIMEOUT` | Watchdog timeout passed to the remote command bridge; `0` disables the watchdog. |
| `QTC_DISABLE_CMDBRIDGE` | If set, the command bridge is not deployed to remote devices (Docker, SSH), and the slower shell-based file access is used instead. |
| `QTC_FORCE_POLLINGIOSRUNNER` | (macOS) If set, the polling iOS runner is used instead of the `devicectl` console output. |
| `QTC_HARMONYOS_GATE_DEBUG` | If set, HarmonyOS debugging does not use the platform debug server start. |
| `SHELL`, `COMSPEC` | Standard variables. Default shell for the terminal. |
| `SSH_ASKPASS` | Standard variable. Default for the askpass program used by SSH and version control. |

## QML and Qt Quick Designer

| Variable | Effect |
|---|---|
| `FORMEDITOR_DEVICE_PIXEL_RATIO` | Device pixel ratio the QML Puppet renders the 2D view with. |
| `LOAD_QML_FROM_SOURCE` | In builds from source, loads the QML of Qt Quick Designer's views from the source directory instead of the installed resources, so that changes take effect without rebuilding. |
| `QDS_QML_IMPORT_OVERRIDE` | Overrides the QML import path for the project storage. |
| `QDS_STORE_PROJECTSTORAGE_IN_PROJECT` | If set, the project storage database uses write-ahead logging instead of being kept in memory. |
| `QMLDESIGNER_RC_PATHS` | Resource files to be registered by the QML Puppet. |
| `QMLDESIGNER_SHOW_QML_ERRORS` | If set, errors in the QML of the property editor are shown. |
| `QMLPUPPET_UNIFIED_RENDER_PATH` | If set, the QML Puppet uses the unified render path. |
| `QML_DESIGNER_TRACE_REWRITER_TRANSACTION` | If set, rewriter transactions are traced for debugging. |
| `QML_IMPORT_PATH` | Standard Qt variable. Additional import paths for the QML code model. |
| `QML_PUPPET_CRASH_IN_RANDOM_SECONDS` | Makes the QML Puppet crash after a random time of up to the given number of seconds, for testing crash recovery. |
| `QTC_STYLE_CURVE_EDITOR` | If set, the curve editor's context menu offers a style editor. |

## Diagnostics and Debugging Qt Creator

| Variable | Effect |
|---|---|
| `QTC_BACKTRACE_MAXDEPTH` | Maximum depth of the backtrace that is printed for soft assertions. `0` (default) prints none. |
| `QTC_DEBUG_DOCUMENTMODEL` | If set, prints debug information about suspended documents and editors. |
| `QTC_DEBUG_EXAMPLESMODEL` | If set, prints debug information about parsing the examples. |
| `QTC_DEBUG_POPUPNOTIFICATION_TYPE` | Forces the type (as number of `InfoLabelType`) of popup notifications. |
| `QTC_DEBUG_POPUPNOTIFICATION` | If set, info bar entries of the main window are shown as popup notifications instead. |
| `QTC_DEBUG_SHOW_WIDGET_WITHOUT_PARENT` | If set, a soft assertion with a backtrace is reported for each widget that is shown as a top-level window without a parent. |
| `QTC_DISABLE_SPECIAL_WIN_SAVEFILE` | (Windows) If set, saving files does not use `ReplaceFile()` to keep file attributes. |
| `QTC_FATAL_ASSERTS` | If set, soft assertions (`QTC_ASSERT` and friends) abort the application instead of only printing a message. |
| `QTC_FREEZE_DETECTOR` | If set, events that block the main thread for longer than the given number of milliseconds (default: 100) are reported. |
| `QTC_INLINE_DIFF_GRAB`, `QTC_INLINE_DIFF_SIDE_GRAB`, `QTC_INLINE_DIFF_COLLAPSE_GRAB`, `QTC_INLINE_DIFF_COLLAPSE_SIDE_GRAB`, `QTC_INLINE_DIFF_WHITESPACE_TOOLBAR_GRAB` | File paths where the diff editor tests save screenshots of the inline diff. |
| `QTC_MEASURE_PROCESS` | If set, collects timing information for processes started by Qt Creator. |
| `QTC_PROCESS_THRESHOLD` | If set to a positive number of milliseconds, blocking process runs in the main thread that take longer are reported. |
| `QTC_SCREENSHOTS_PATH` | Directory where screenshots of specific widgets are saved when they are shown, for the documentation. |
| `QTC_SHOW_CRASHBUTTON` | If set and crash reporting is available, **Preferences > Environment > System** shows a button that crashes Qt Creator. |
| `QTC_SQLITE_LOGGING` | If set, SQLite error logging is activated. |
| `QTC_UI_WATCHDOG` | If set, freezes of the main thread are reported. |

## Running Tests

| Variable | Effect |
|---|---|
| `BOOST_INCLUDE_DIR`, `GOOGLETEST_DIR` | Locations of Boost and Google Test for the auto test plugin's tests. |
| `FAKEVIM_TEST_PLUGINS` | Directory containing the Vim plugins used by the FakeVim tests. |
| `QTC_CLANGD_INDEXING_TIMEOUT`, `QTC_CLANG_BATCH_TIMEOUT`, `QTC_CLANGTOOLS_TEST_TIMEOUT` | Timeouts (in milliseconds) for the clangd and clang tools tests. |
| `QTC_CLANGD` | Path of the clangd executable used by the clangd tests. |
| `QTC_DEBUG_CPPLOCATORFILTERTESTCASE` | If set to `1`, the C++ locator filter tests print debug output. |
| `QTC_DISABLE_LOAD_TEMPLATES_FOR_TEST` | If set to a non-empty value, custom wizard templates are not loaded. |
| `QTC_HARMONYOS_BUILD_DEVICE` | Device specification for the HarmonyOS build device tests. |
| `QTC_KEEP_OPEN_AFTER_TEST` | If set, Qt Creator stays open after running plugin tests with `-test`. |
| `QTC_QUIT_AFTER_BENCHMARK` | `<testsuite>::<testcase>` of a benchmark after which Qt Creator quits. |
| `QTC_SSH_TEST_DEFAULTS`, `QTC_SSH_TEST_HOST`, `QTC_SSH_TEST_<suffix>`, `QTC_SSH_TEST_<variant>_<suffix>` | SSH connection parameters for the tests that need a remote Linux device. `QTC_SSH_TEST_DEFAULTS` uses localhost with default parameters. |
| `QTC_SSH_TEST_WIN_CDBEXTDIR` | CDB extension directory on the remote Windows device in the Windows device tests. |
| `QTC_TEST_EXTRADATALOCATION` | Location of additional test data (for example for the ABI tests). |
| `QTC_TEST_QTTRACE_APPLICATION` | Application traced by the Qt trace sampler tests. |
| `QTC_TEST_QT_PREFIX` | Prefix of a Qt installation to register in the Qt version tests. |
| `QTC_TEST_WAIT_FOR_LOADED_PROJECT` | If set to `1`, the C++ file and token action tests run (otherwise they are skipped). They wait for a project that is opened in Qt Creator and run on its files. |
