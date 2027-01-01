cmake_minimum_required(VERSION 3.20)
project(ps2wii_runtime_tests LANGUAGES C CXX)

# The runtime's own tests, without a game: the I/O processor and its services, the disc, the memory card, SIF, VIF, GIF and the GS's
# queue. From ps2-native-recomp by Samir Nuri, exoteric33 and contributors. They run here on the host, and on big-endian PowerPC
# with -DCMAKE_TOOLCHAIN_FILE=wii/cmake/powerpc-linux-gnu.cmake.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(NATIVE "${CMAKE_CURRENT_LIST_DIR}/../../third_party/ps2-native-recomp")

file(GLOB _sources "${NATIVE}/runtime/src/*.cpp" "${NATIVE}/runtime/src/gs/*.cpp" "${NATIVE}/runtime/src/iop/*.cpp" "${NATIVE}/runtime/src/ipu/*.cpp")
list(FILTER _sources EXCLUDE REGEX "/(cpu_aot|vu_jit)\\.cpp$")
add_library(ps2runtime STATIC ${_sources} "${NATIVE}/recomp/r5900.cpp")
target_include_directories(ps2runtime PUBLIC "${NATIVE}/runtime/include" "${NATIVE}/runtime/src" "${NATIVE}/recomp")
target_compile_definitions(ps2runtime PUBLIC PS2_NO_LIVE=1)
target_compile_options(ps2runtime PUBLIC -O1 -w)
target_compile_options(ps2runtime PUBLIC -pthread)
target_link_libraries(ps2runtime PUBLIC -pthread atomic)

enable_testing()
file(GLOB _tests "${CMAKE_CURRENT_LIST_DIR}/*.cpp")
foreach(_test IN LISTS _tests)
    get_filename_component(_name "${_test}" NAME_WE)
    add_executable(${_name} "${_test}")
    target_compile_options(${_name} PRIVATE -UNDEBUG)
    target_link_libraries(${_name} PRIVATE ps2runtime)
    add_test(NAME ${_name} COMMAND ${_name})
    set_tests_properties(${_name} PROPERTIES TIMEOUT 900 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endforeach()

# (the roots again from an estimate one part in 32 off, the worst a PowerPC may give)
add_executable(exact_roots_coarse exact_roots.cpp)
target_compile_definitions(exact_roots_coarse PRIVATE PS2_COARSE_ESTIMATE=1)
target_link_libraries(exact_roots_coarse PRIVATE ps2runtime)
add_test(NAME exact_roots_coarse COMMAND exact_roots_coarse)
