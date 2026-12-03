add_qtc_plugin(SerialTerminal
  CONDITION TARGET Qt::SerialPort
  DEPENDS Qt::SerialPort
  PLUGIN_DEPENDS Core ProjectExplorer TextEditor
  SOURCES
    consolelineedit.cpp consolelineedit.h
    serialcontrol.cpp serialcontrol.h
    serialdevicemodel.cpp serialdevicemodel.h
    serialdisconnectstep.cpp serialdisconnectstep.h
    serialoutputpane.cpp serialoutputpane.h
    serialterminalconstants.h
    serialterminalplugin.cpp
    serialterminalsettings.cpp serialterminalsettings.h
    serialterminaltr.h
)
