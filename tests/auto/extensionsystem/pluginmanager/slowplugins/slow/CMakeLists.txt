add_qtc_plugin(slowplugin
  DEPENDS ExtensionSystem Utils
  SOURCES
    slowplugin.cpp slowplugin.h
  PLUGIN_PATH "${TEST_PLUGIN_PATH}"
  SKIP_INSTALL
  INTERNAL_ONLY
)
