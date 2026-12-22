# An unqualified register in SM 5.0 has the same meaning as space0 in
# SM 5.1+. Don't silently alias any other descriptor sets.
file(READ "${SOURCE}" hlsl)
if(hlsl MATCHES "register\\([^)]*space[1-9]")
  message(FATAL_ERROR "Direct3D post stages must use descriptor set zero")
endif()
string(REPLACE ", space0)" ")" hlsl "${hlsl}")
file(WRITE "${SOURCE}" "${hlsl}")
