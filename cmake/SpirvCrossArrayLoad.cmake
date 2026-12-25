# Run in SPIRV-Cross's source folder before it is built (cmake/SpirvCross.cmake). Its HLSL for a whole array read out of a
# storage buffer loops twice over the array, one level too deep, and FXC refuses that: read_access_chain_array takes the
# access chain's pointer type for the array's own (write_access_chain_array steps through it). SPIR-V that is not
# optimised has such reads wherever a shader hands a function a buffer's array (glslangValidator's; glslc -O takes them
# out). Still so in SPIRV-Cross's main in December 2026.
set(file spirv_hlsl.cpp)
file(READ ${file} text)
set(old "void CompilerHLSL::read_access_chain_array(const string &lhs, const SPIRAccessChain &chain)
{
	auto &type = get<SPIRType>(chain.basetype);")
set(new "void CompilerHLSL::read_access_chain_array(const string &lhs, const SPIRAccessChain &chain)
{
	auto &type = get_pointee_type(chain.basetype);")
string(FIND "${text}" "${new}" done)
if(done GREATER_EQUAL 0)
  return()
endif()
string(FIND "${text}" "${old}" at)
if(at LESS 0)
  message(FATAL_ERROR "SPIRV-Cross's ${file} is not the one cmake/SpirvCrossArrayLoad.cmake was written for")
endif()
string(REPLACE "${old}" "${new}" text "${text}")
file(WRITE ${file} "${text}")
