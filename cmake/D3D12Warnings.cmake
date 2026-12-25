# What SPIRV-Cross's HLSL makes FXC warn of for every shader, none of it a fault of the shader: X3557, a loop that runs
# once (SPIRV-Cross writes `do { ... } while (false)` round a block it breaks out of), and X3570, a gradient instruction
# (a derivative, an implicit-LOD sample) inside such a block, which FXC then unrolls. A loop FXC cannot unroll is still
# an error (X3511). Prepended to the translation, once; the bytecode is the same.
file(READ "${SOURCE}" hlsl)
set(pragma "#pragma warning(disable : 3557 3570)\n")
string(FIND "${hlsl}" "${pragma}" found)
if(NOT found EQUAL 0)
  file(WRITE "${SOURCE}" "${pragma}${hlsl}")
endif()
