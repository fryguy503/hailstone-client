# All the client's sampler arrays have draw-time (or per-invocation) indices. glslang and glslc can both emit
# a module missing SampledImageArrayDynamicIndexing, even when spirv-val passes (SPIRV-Tools issue 6586).
file(READ "${SOURCE}" glsl)
if(NOT glsl MATCHES "uniform[ \t]+[iu]?sampler[A-Za-z0-9_]*[ \t]+[A-Za-z0-9_]+[ \t]*\\[")
  return()
endif()

# Only inspect actual OpCapability instructions (opcode 17, two words) immediately after the five-word header.
# A matching integer later in the module could be an unrelated constant.
file(READ "${MODULE}" header LIMIT 4096 HEX)
if(header MATCHES "^03022307")
  set(op "11000200")
  set(dynamic "1d000000") # 29
  set(nonuniform "bb140000") # 5307
elseif(header MATCHES "^07230203")
  set(op "00020011")
  set(dynamic "0000001d")
  set(nonuniform "000014bb")
else()
  message(FATAL_ERROR "Invalid SPIR-V header in ${MODULE}")
endif()
string(SUBSTRING "${header}" 40 -1 instructions)
set(caps)
while(instructions MATCHES "^${op}([0-9a-f]+)")
  string(SUBSTRING "${instructions}" 8 8 capability)
  list(APPEND caps "${capability}")
  string(SUBSTRING "${instructions}" 16 -1 instructions)
endwhile()
list(FIND caps "${dynamic}" dynamic_index)
list(FIND caps "${nonuniform}" nonuniform_index)
if(dynamic_index EQUAL -1)
  message(FATAL_ERROR "${MODULE} lacks SampledImageArrayDynamicIndexing. Include texture_indexing.glsl.")
endif()
if(glsl MATCHES "nonuniformEXT[ \t]*\\(" AND nonuniform_index EQUAL -1)
  message(FATAL_ERROR "${MODULE} lacks SampledImageArrayNonUniformIndexing")
endif()
