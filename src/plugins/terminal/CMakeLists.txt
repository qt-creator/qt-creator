
add_qtc_plugin(Terminal
  PLUGIN_DEPENDS Core ProjectExplorer
  DEPENDS TerminalLib
  LONG_DESCRIPTION_MD TerminalDescription.md
  SOURCES
    consolehost.cpp consolehost.h
    shellintegration.cpp shellintegration.h
    shellmodel.cpp shellmodel.h
    shellprofilesaspect.cpp shellprofilesaspect.h
    shortcutmap.cpp shortcutmap.h
    terminalconstants.h
    terminaleditor.cpp terminaleditor.h
    terminalicons.h
    terminalpane.cpp terminalpane.h
    terminalplugin.cpp
    terminalprocessimpl.cpp terminalprocessimpl.h
    terminalsessions.cpp terminalsessions.h
    terminalsettings.cpp terminalsettings.h
    terminaltr.h
    terminalwidget.cpp terminalwidget.h
  SBOM_ARGS
    USE_ATTRIBUTION_FILES
    CREATE_SBOM_FOR_EACH_ATTRIBUTION
    ATTRIBUTION_FILE_PATHS
      "${QtCreator_SOURCE_DIR}/qt_attributions.json"
    ATTRIBUTION_IDS
      terminal-shellintegrations
      terminal-shellintegrations-clink
)

extend_qtc_plugin(Terminal
  CONDITION WITH_TESTS
  SOURCES
    shellprofilesaspect_test.cpp
    shellprofilesaspect_test.h
    terminaleditor_test.cpp
    terminaleditor_test.h
    terminalsessions_test.cpp
    terminalsessions_test.h
)

qtc_add_resources(Terminal "images"
  PREFIX "/terminal"
  FILES
    images/keyboardlock.png
    images/keyboardlock@2x.png
    images/settingscategory_terminal.png
    images/settingscategory_terminal@2x.png
    images/terminal.png
    images/terminal@2x.png
    shellintegrations/shellintegration-bash.sh
    shellintegrations/shellintegration-env.zsh
    shellintegrations/shellintegration-login.zsh
    shellintegrations/shellintegration-profile.zsh
    shellintegrations/shellintegration-rc.zsh
    shellintegrations/shellintegration.fish
    shellintegrations/shellintegration.ps1
    shellintegrations/shellintegration-clink.lua
)
