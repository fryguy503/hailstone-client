#!/bin/bash
# CMAKE_AR for MSVC under Wine (msvc_build.sh): lib.exe, run through msvc_launcher.sh. CMake's linker launcher covers
# executables and DLLs only, and a static library's lib.exe meets the same failed file opens (LNK1104).
#   msvc_lib.sh <lib arguments ...>
# LIB_TOOL is the lib to run (default: lib on PATH, which msvc_build.sh points at msvc-wine's install).
exec "$(dirname "$0")/msvc_launcher.sh" "${LIB_TOOL:-lib}" "$@"
