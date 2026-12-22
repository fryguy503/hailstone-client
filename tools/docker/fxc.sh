#!/bin/bash
# The Windows SDK's shader compiler (fxc.exe) under Wine, for the Direct3D 12 renderer's shaders
# (cmake/D3D12Shaders.cmake). msvc-wine has wrappers for cl, link and the rest but none for it; this goes through the
# same one, which writes absolute paths as z: paths, so that /home/... is not read as the option /h.
# MSVC_DIR is msvc-wine's install (msvc_build.sh).
bin=${MSVC_DIR:?set MSVC_DIR to the msvc-wine install}/bin/x64
. "$bin/msvcenv.sh"
# The SDK's own compiler library, beside fxc.exe, not Wine's.
export WINEDLLOVERRIDES="d3dcompiler_47=n${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"
exec "$bin/wine-msvc.sh" "$SDKBINDIR/fxc.exe" "$@"
