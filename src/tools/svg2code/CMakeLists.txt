add_qtc_executable(svg2code
  CONDITION TARGET Qt::Svg AND Qt6_VERSION VERSION_GREATER_EQUAL 6.9.0
  SKIP_INSTALL
  DEPENDS Qt::Gui Qt::Svg
  SOURCES
    codegenerator.cpp codegenerator.h
    main.cpp
)

# Regenerates qtdesignicons.h and .cpp in the source tree, with one icon per SP_ id of the SVG file:
#   cmake --build <build directory> --target regenerate_qtdesignicons
if (TARGET svg2code AND NOT CMAKE_CROSSCOMPILING)
  set(icons_dir "${PROJECT_SOURCE_DIR}/src/libs/qtdesignstyle")
  set(icons_svg "${icons_dir}/qtdesignicons.svg")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${icons_svg}")
  file(READ "${icons_svg}" svg)
  string(REGEX MATCHALL "id=\"SP_[A-Za-z_]*\"" icon_ids "${svg}")
  list(TRANSFORM icon_ids REPLACE "^id=\"(.*)\"$" "\\1")

  set(svg2code_env "")
  if (WIN32)
    qtc_windows_runtime_path(env_path)
    string(REPLACE ";" "$<SEMICOLON>" env_path "${env_path}")
    list(APPEND svg2code_env "PATH=${env_path}")
  endif()

  add_custom_target(regenerate_qtdesignicons
    COMMAND ${CMAKE_COMMAND} -E env ${svg2code_env}
      $<TARGET_FILE:svg2code> --name QtDesignIcons
      --output "${icons_dir}/qtdesignicons" "${icons_svg}" ${icon_ids}
    VERBATIM
    COMMENT "Regenerating qtdesignicons.h and qtdesignicons.cpp from qtdesignicons.svg"
  )
endif()
