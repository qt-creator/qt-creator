Qt Creator 21.0.1
=================

Qt Creator version 21.0.1 adds spell checking to the QDoc editor,
fixes many crashes, and contains many other bug fixes.
It is a free upgrade for all users.

The most important changes are listed in this document. For a complete list of
changes, see the Git log for the Qt Creator sources that you can check out from
the public Git repository or view online at

<https://code.qt.io/cgit/qt-creator/qt-creator.git/log/?id=v21.0.0..v21.0.1>

General
-------

Fixed

* A crash when applying settings triggers a mode switch
* A crash when the main window closes during shutdown
  ([QTCREATORBUG-35350](https://qt-project.atlassian.net/browse/QTCREATORBUG-35350))
* A crash at startup when a plugin dependency fails to initialize
* A deadlock when configuring a project with the native KDE file dialog
  ([QTCREATORBUG-34895](https://qt-project.atlassian.net/browse/QTCREATORBUG-34895))
* That the file dialog that is used on Linux and for remote paths did not ask
  before overwriting files
* That the file dialog that is used on Linux and for remote paths always sorted
  by name
* That the default exclusion pattern for file searches was not restored after a
  restart or session switch
* That extension repository URLs with user information could not be used

### Agent Client Protocol (ACP)

Fixed

* A freeze when an agent replied with a large table

Editing
-------

Fixed

* A crash after closing the last editor in a split with tabbed editors

### C++

Fixed

* A potential crash after using `Add missing Q_PROPERTY members`
* A crash at shutdown with projects on Docker devices

### QML

Fixed

* A crash at shutdown while updating semantic information
* That `qmlls` did not start when settings were written by a later version of
  Qt Creator
  ([QTCREATORBUG-35197](https://qt-project.atlassian.net/browse/QTCREATORBUG-35197))

### Language Server Protocol

Fixed

* A crash on a null folding range response
* A crash when deleting a client with pending requests
* That folding ranges could be mixed up between documents

### Diff Viewer

Fixed

* A crash when hovering over collapsed lines in inline diffs
* A crash when the baseline of an inline diff shrinks

### QDoc

Added

* Spell checking

### Widget Designer

Fixed

* A crash when saving a form after reloading it
* A crash when an error message is shown while loading the first form

### FakeVim

Fixed

* That a bare `:e` did not open the locator
  ([QTCREATORBUG-35204](https://qt-project.atlassian.net/browse/QTCREATORBUG-35204))
* That `<C-W> hjkl` moved to editors of other modes
  ([QTCREATORBUG-35212](https://qt-project.atlassian.net/browse/QTCREATORBUG-35212))
* `<C-g>` and `<CR>` in expression mappings
* That a bare `:!` jumped to line 1
* That the cursor of a new split was reset when running autocommands
* That `CTRL-O` did not go back to the previous file after following a symbol

### GLSL

Fixed

* Code folding of comments and blocks
  ([QTCREATORBUG-35286](https://qt-project.atlassian.net/browse/QTCREATORBUG-35286))

Projects
--------

Fixed

* A crash with several project trees
* A crash when parsing finishes while a project is removed
* A crash when re-detecting toolchains twice
* A crash when opening kit settings without a valid default kit
* A crash when changing environment settings

### CMake

Fixed

* That library directories of imported libraries were wrong for builds on
  remote devices

### Meson

Fixed

* That the parse context could not be selected for targets with C and C++
  sources
  ([QTCREATORBUG-35213](https://qt-project.atlassian.net/browse/QTCREATORBUG-35213))

Debugging
---------

Fixed

* That changes to auto-detected debuggers were not stored

### C++

Fixed

* CDB
    * That Locals and Expressions were empty when debugging on a remote Windows
      device
      ([QTCREATORBUG-35323](https://qt-project.atlassian.net/browse/QTCREATORBUG-35323))
    * Attaching to a remote CDB server
      ([QTCREATORBUG-35323](https://qt-project.atlassian.net/browse/QTCREATORBUG-35323))

Analyzer
--------

### QML Profiler

Fixed

* A crash when closing a trace that is still recording

### CMake Profiler

Fixed

* That a half-written trace was shown when running the profiler again
  ([QTCREATORBUG-35280](https://qt-project.atlassian.net/browse/QTCREATORBUG-35280))
* That the trace could be opened after an unrelated parse

Version Control Systems
-----------------------

Changed

* Improved the context menu of the changes view

### Git

Fixed

* Crashes when the branch model resets during an operation
* That `Diff Against Parent` from `Instant Blame` opened at the wrong line
* That views like the branch view were not updated after committing from the
  changes view

Platforms
---------

### Android

Fixed

* A crash when the settings page is recreated while a dialog is shown
* That the device ABIs and SDK version could stay invalid after a failure to
  update them, for example after rejecting the debugging authorization on the
  device

### Remote SSH

Fixed

* That projects were deployed by default when building on the device they run
  on

### Boot to Qt

Fixed

* That the Performance Analyzer was not available
  ([QTCREATORBUG-34894](https://qt-project.atlassian.net/browse/QTCREATORBUG-34894))

Credits for these changes go to:
--------------------------------
Alessandro Portale  
Alexandre Laurent  
André Pönitz  
Christian Kandeler  
David Schulz  
Eike Ziller  
Gabriel Gazzán  
Knut Petter Svendsen  
Marcus Tillmanns  
Michael Weghorn  
Sebastian Mosiej  
