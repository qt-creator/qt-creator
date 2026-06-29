add_qtc_plugin(Welcome
  DEPENDS
  PLUGIN_DEPENDS Core
  SOURCES
    introductionwidget.cpp introductionwidget.h
    welcomeplugin.cpp
    welcometr.h
)

qtc_add_resources(Welcome "images"
  PREFIX "/welcome"
  FILES
    images/border.png
    images/link.png
    images/link@2x.png
)
