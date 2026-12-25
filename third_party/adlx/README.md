# AMD ADLX SDK headers

The headers the client needs to read a Radeon card's board power, clock and load at run time
(`src/platform/gpu_power.cpp`), from AMD's ADLX SDK, unchanged:
https://github.com/GPUOpen-LibrariesAndSDKs/ADLX, `SDK/Include`, commit 58f816d5e2d362cdd8ab6962bda0d16d0705d79f.

MIT licence (`LICENSE`). Only these seven headers are kept: `ADLX.h` and what it and `IPerformanceMonitoring.h`
include. The library itself, `amdadlx64.dll`, comes with AMD's graphics driver and is loaded at run time; nothing of
ADLX is linked or shipped.
