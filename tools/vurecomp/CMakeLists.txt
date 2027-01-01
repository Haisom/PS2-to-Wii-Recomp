cmake_minimum_required(VERSION 3.20)
project(ps2wii_vurecomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(PS2NR_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../third_party/ps2-native-recomp")

add_executable(vurecomp
    "${PS2NR_ROOT}/recomp/vurecomp.cpp"
    "${PS2NR_ROOT}/recomp/vurecomp_gen.cpp"
    "${PS2NR_ROOT}/recomp/vufast_gen.cpp"
    "${PS2NR_ROOT}/runtime/src/os.cpp"
)
target_include_directories(vurecomp PRIVATE
    "${PS2NR_ROOT}/runtime/include"
    "${PS2NR_ROOT}/runtime/src"
    "${PS2NR_ROOT}/recomp"
)
if(WIN32)
    target_link_libraries(vurecomp PRIVATE shell32)
endif()
