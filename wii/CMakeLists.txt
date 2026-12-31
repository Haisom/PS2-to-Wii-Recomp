# SPDX-License-Identifier: MIT
# The Wii port: a recompiled PS2 title as one DOL (wii/README.md).
# WL_PLATFORM selects wii, host (x86-64, for checks) or ppc-be (32-bit big-endian Linux under qemu-ppc).
cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED WL_PLATFORM)
    if(CMAKE_TOOLCHAIN_FILE MATCHES "Wii\\.cmake$")
        set(WL_PLATFORM wii)
    elseif(CMAKE_TOOLCHAIN_FILE MATCHES "powerpc-linux-gnu\\.cmake$")
        set(WL_PLATFORM ppc-be)
    else()
        set(WL_PLATFORM host)
    endif()
endif()
set(WL_PLATFORM "${WL_PLATFORM}" CACHE STRING "Target platform: host, wii or ppc-be")
if(NOT WL_PLATFORM MATCHES "^(host|wii|ppc-be)$")
    message(FATAL_ERROR "WL_PLATFORM must be host, wii or ppc-be (got '${WL_PLATFORM}')")
endif()

project(ps2wii LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(WL_WERROR "Treat warnings in the vendored WiiLibs code as errors" OFF)
include(cmake/WiiLibs.cmake)

# No unwind tables on the Wii: nothing there unwinds, and .eh_frame would sit in MEM1.
if(WL_PLATFORM STREQUAL "wii")
    add_compile_options(-fno-asynchronous-unwind-tables -fno-unwind-tables)
endif()

# WiiLibs' modules (wii/wl, copied from github.com/wize-logic/WiiLibs): base first.
foreach(m base codec platform gxsoft)
    add_subdirectory(wl/${m})
endforeach()
