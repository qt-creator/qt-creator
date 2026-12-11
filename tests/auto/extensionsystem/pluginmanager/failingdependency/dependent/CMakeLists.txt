add_qtc_plugin(failingdependency_dependent
  DEPENDS ExtensionSystem Utils
  SOURCES
    dependent.cpp
  PLUGIN_PATH "${TEST_PLUGIN_PATH}"
  SKIP_INSTALL
  INTERNAL_ONLY
)
