cmake_minimum_required(VERSION 3.20)
project(ps2wii_iopblocks LANGUAGES CXX)

# The I/O processor's hot blocks as C++, for the runner in wii/. The strict runner's translator is tools/ioprecomp.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(iopblocks "${CMAKE_CURRENT_LIST_DIR}/../../third_party/ps2-native-recomp/recomp/ioprecomp.cpp")
