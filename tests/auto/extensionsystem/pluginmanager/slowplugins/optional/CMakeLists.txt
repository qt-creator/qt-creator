add_qtc_plugin(slowoptional
  DEPENDS ExtensionSystem Utils
  SOURCES
    slowoptional.cpp slowoptional.h
  PLUGIN_PATH "${TEST_PLUGIN_PATH}"
  SKIP_INSTALL
  INTERNAL_ONLY
)
