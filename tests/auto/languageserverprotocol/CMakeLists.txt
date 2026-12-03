add_qtc_test(tst_languageserverprotocol
  DEPENDS Utils LanguageServerProtocol
  # Optimizing takes minutes.
  PRIVATE_COMPILE_OPTIONS ${QTC_NO_OPTIMIZATION_FLAG}
  SOURCES tst_languageserverprotocol.cpp
)
