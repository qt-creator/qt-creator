add_qtc_plugin(slowbase
  DEPENDS ExtensionSystem Utils
  SOURCES
    slowbase.cpp slowbase.h
  PLUGIN_PATH "${TEST_PLUGIN_PATH}"
  SKIP_INSTALL
  INTERNAL_ONLY
)
