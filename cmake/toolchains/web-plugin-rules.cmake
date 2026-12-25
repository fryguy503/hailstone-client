# web-plugin.cmake's part that has to come after the platform's own settings.
set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS TRUE)
set(CMAKE_SHARED_MODULE_SUFFIX ".wasm")
set(CMAKE_SHARED_MODULE_CREATE_C_FLAGS "-sSIDE_MODULE=1")
set(CMAKE_SHARED_MODULE_CREATE_CXX_FLAGS "-sSIDE_MODULE=1")
