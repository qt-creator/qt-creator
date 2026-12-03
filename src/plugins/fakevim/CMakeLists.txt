add_qtc_plugin(FakeVim
  DEPENDS McpServerLib
  PLUGIN_DEPENDS Core TextEditor
  PLUGIN_TEST_DEPENDS CppEditor VcsBase
  SOURCES ${TEST_SOURCES}
    fakevimactions.cpp fakevimactions.h
    fakevimhandler.cpp fakevimhandler.h
    fakevimplugin.cpp
    fakevimtr.h
    mcpsupport.cpp mcpsupport.h
)

extend_qtc_plugin(FakeVim
  CONDITION WITH_TESTS
  DEPENDS VcsBase
  SOURCES fakevim_test.cpp fakevim_test.h
  # Optimizing takes minutes, and the optimized PCH would be rejected.
  SOURCES_PROPERTIES
    COMPILE_OPTIONS "$<IF:$<BOOL:${MSVC}>,/Od,-O0>"
    SKIP_PRECOMPILE_HEADERS ON
)

qtc_add_resources(FakeVim "images"
  PREFIX "/fakevim"
  FILES
    images/settingscategory_fakevim.png
    images/settingscategory_fakevim@2x.png
)
