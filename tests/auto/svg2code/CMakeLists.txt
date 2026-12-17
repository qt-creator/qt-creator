if (TARGET svg2code AND NOT CMAKE_CROSSCOMPILING)
  set(svg_file "${CMAKE_CURRENT_SOURCE_DIR}/drawingfeatures.svg")
  set(generated "${CMAKE_CURRENT_BINARY_DIR}/drawingfeatures")

  set(svg2code_env "")
  if (WIN32)
    qtc_windows_runtime_path(env_path)
    string(REPLACE ";" "$<SEMICOLON>" env_path "${env_path}")
    list(APPEND svg2code_env "PATH=${env_path}")
  endif()

  # svg2code converts the elements with the ids it gets, which are not all elements with an id:
  # here one element per drawing feature, without the ones they use
  add_custom_command(
    OUTPUT "${generated}.h" "${generated}.cpp"
    COMMAND ${CMAKE_COMMAND} -E env ${svg2code_env}
      $<TARGET_FILE:svg2code> --name DrawingFeatures --output "${generated}" "${svg_file}"
      fillrules mask mirrored opacity rotated stretched strokes thinstrokes
    DEPENDS svg2code "${svg_file}"
    VERBATIM
  )

  set(svg2code_dir "${PROJECT_SOURCE_DIR}/src/tools/svg2code")
  add_qtc_test(tst_svg2code
    NEEDS_GUI
    DEPENDS Qt::Gui Qt::Svg
    DEFINES SVG_FILE="${svg_file}"
    INCLUDES "${CMAKE_CURRENT_BINARY_DIR}" "${svg2code_dir}"
    SOURCES
      tst_svg2code.cpp
      "${generated}.cpp" "${generated}.h"
      "${svg2code_dir}/codegenerator.cpp" "${svg2code_dir}/codegenerator.h"
  )
endif()
