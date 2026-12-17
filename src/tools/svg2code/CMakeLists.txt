add_qtc_executable(svg2code
  CONDITION TARGET Qt::Svg AND Qt6_VERSION VERSION_GREATER_EQUAL 6.9.0
  SKIP_INSTALL
  DEPENDS Qt::Gui Qt::Svg
  SOURCES
    codegenerator.cpp codegenerator.h
    main.cpp
)
