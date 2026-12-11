add_qtc_plugin(failingdependency_failing
  DEPENDS ExtensionSystem Utils
  SOURCES
    failing.cpp
  PLUGIN_PATH "${TEST_PLUGIN_PATH}"
  SKIP_INSTALL
  INTERNAL_ONLY
)
