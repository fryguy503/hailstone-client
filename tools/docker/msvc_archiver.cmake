# project() reloads CMAKE_AR from CMake{C,CXX}Compiler.cmake on a reconfigure.
# Set it after compiler detection so existing Ninja builds also use the launcher.
set(CMAKE_AR "${CMAKE_CURRENT_LIST_DIR}/msvc_lib.sh")
