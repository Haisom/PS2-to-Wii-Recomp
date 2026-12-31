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

# ---------------------------------------------------------------------------------------------------------------------
# The PS2 runtime (../third_party/ps2-native-recomp) for this side. PS2_NO_LIVE: nothing is translated or compiled while the game runs.
# PS2_NO_EE_INTERPRETER: main processor code nobody translated stops the run (dispatch.cpp) and is not interpreted.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(PS2_ROOT ${PROJECT_SOURCE_DIR}/../third_party/ps2-native-recomp CACHE PATH "The PS2 runtime and recompiler")
set(PS2_RT ${PS2_ROOT}/runtime/src)
set(PS2_RT_SOURCES
    ${PS2_RT}/memory.cpp ${PS2_RT}/os.cpp ${PS2_RT}/dispatch.cpp ${PS2_RT}/cover.cpp ${PS2_RT}/ee_native.cpp ${PS2_RT}/system.cpp ${PS2_RT}/kernel.cpp ${PS2_RT}/hw.cpp
    ${PS2_RT}/cop.cpp ${PS2_RT}/disc.cpp ${PS2_RT}/dmac.cpp ${PS2_RT}/vif.cpp ${PS2_RT}/vu_micro.cpp ${PS2_RT}/vu_jit_web.cpp
    ${PS2_RT}/live_build.cpp ${PS2_RT}/vu_live.cpp ${PS2_RT}/ee_live.cpp ${PS2_RT}/ipu/ipu.cpp ${PS2_RT}/gs/gif.cpp
    ${PS2_RT}/iop/cpu.cpp ${PS2_RT}/iop/kernel.cpp ${PS2_RT}/iop/libs.cpp ${PS2_RT}/iop/hw.cpp ${PS2_RT}/iop/spu2.cpp
    ${PS2_RT}/iop/sio2.cpp ${PS2_RT}/iop/io.cpp ${PS2_RT}/iop/cdvd.cpp ${PS2_RT}/iop/sif.cpp ${PS2_RT}/iop/cdvdfsv.cpp
    ${PS2_RT}/iop/mcfs.cpp ${PS2_RT}/iop/romdir.cpp ${PS2_RT}/ipu/idct.cpp
    ${PS2_RT}/disc_bundle.cpp ${PS2_RT}/disc_folder.cpp ${PS2_RT}/inflate.cpp)
# The GS: its front end (registers, transfers, the display) with GX as the drawing backend (gs/gx_gpu.cpp, PS2_GPU).
# The software rasteriser is linked too: on the host and ppc-be it is the reference picture (PS2_GS=soft, or =both),
# on the Wii nothing calls it.
list(APPEND PS2_RT_SOURCES ${PS2_RT}/gs/gs.cpp ${PS2_RT}/gs/raster.cpp ${PS2_RT}/gs/queue.cpp gs/gx_gpu.cpp host/platform_start.cpp)
# PS2_WII_CONTRACT: whether the Wii's vector code may use a multiply and add in one instruction. "fast" is what the
# console's processor does best, and with the programs in double precision (PS2_VU_DOUBLE, the Wii's default, whose
# bits are not the other hosts' anyway) Dolphin runs it a little faster too: the default. "off" with
# -DPS2_VU_DOUBLE=OFF gives the Wii the bits x86 and ppc-be have.
set(PS2_WII_CONTRACT "fast" CACHE STRING "Wii: -ffp-contract for the vector unit programs (fast or off)")
# (its small loops over a setup's words are not made calls of memcpy: gx_gpu.cpp, same_words)
# PS2_PATH_OPT: options more for the two files a model's part is drawn through (gs/gx_gpu.cpp and a title's reader of
# its lists, which takes the variable too), after all others: an optimisation level of their own, to try what their
# code's size is worth on the console, whose instruction cache holds less than that path's code ("-O2", "-Os").
set(PS2_PATH_OPT "" CACHE STRING "Wii: options more for gs/gx_gpu.cpp and a title's list reader (an experiment's)")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set_source_files_properties(gs/gx_gpu.cpp PROPERTIES COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns;${PS2_PATH_OPT}")
endif()
if(WL_PLATFORM STREQUAL "wii")
    enable_language(ASM)
    # (the sound chip's mixing: a voice's sample into left and right in a dozen instructions)
    list(APPEND PS2_RT_SOURCES iop/spu2_mix_wii.S)
endif()
add_library(ps2rt STATIC ${PS2_RT_SOURCES})
set(PS2_WII_OPT "-O3" CACHE STRING "Wii: the optimisation of the runtime and of a title's own code")
if(WL_PLATFORM STREQUAL "wii")
    # (the Wii's time is the instructions it runs: the runtime is built for the fewest, -O3, and so is a title's own
    # code, cmake/Ps2Title.cmake)
    target_compile_options(ps2rt PRIVATE ${PS2_WII_OPT})
endif()
if(NOT WL_PLATFORM STREQUAL "wii")
    # (a host that is not the Wii can compare a title's host functions with the translation as it runs:
    # runtime/src/ee_native.cpp)
    target_compile_definitions(ps2rt PUBLIC PS2_EE_NATIVE_CHECK=1)
endif()
target_include_directories(ps2rt PUBLIC ${PS2_ROOT}/runtime/include ${PROJECT_SOURCE_DIR} PRIVATE ${PS2_RT} ${PS2_ROOT}/recomp)
target_compile_definitions(ps2rt PRIVATE PS2WII_STATIC_ONLY=1 PS2_NO_EE_INTERPRETER=1)
target_compile_definitions(ps2rt PUBLIC PS2_NO_LIVE=1 PS2_GPU=1 PS2_GPU_STRIPS=1 PS2_GPU_NATIVE_STRIPS=1 PS2_GPU_NATIVE_TRANSFORM=1)
# The host's floats instead of the console's bit-exact arithmetic (runtime/include/ps2/fpu.hpp, vu_fast.hpp): what a
# Wii has time for. OFF gives the exact machine, for comparing hosts (x86 against ppc-be).
# The first vector unit's sums in runs (eerecomp's vu_run, ps2/vu.hpp): 1 as paired singles with the registers kept
# from one sum to the next, 2 that and the calls, compared (a check build), 0 the calls.
set(PS2_VU0_RUNS "1" CACHE STRING "Wii: runs of VU0's sums as one piece of paired singles (0, 1, or 2 to compare)")
if(WL_PLATFORM STREQUAL "wii" AND NOT PS2_VU0_RUNS STREQUAL "0")
    set(PS2_VU0_RUNS_DEFINITION "PS2_VU0_RUNS=${PS2_VU0_RUNS}")
endif()
option(PS2_FAST_FP "The host's floats instead of the console's bit-exact arithmetic" ON)
if(PS2_VU0_RUNS_DEFINITION)
    target_compile_definitions(ps2rt PUBLIC ${PS2_VU0_RUNS_DEFINITION})
endif()
if(PS2_FAST_FP)
    target_compile_definitions(ps2rt PUBLIC PS2_FAST_FP=1)
endif()
# The vector units' data memories with their words in the host's order (runtime/include/ps2/cpu.hpp, kVuMemNative):
# only a big-endian host is changed by it.
# (on by default for the Wii: what Dolphin runs twice as fast; off elsewhere, where frames are compared bit for bit)
if(WL_PLATFORM STREQUAL "wii")
    option(PS2_VU_DOUBLE "Vector unit programs compute in double precision (vu_fast.hpp)" ON)
else()
    option(PS2_VU_DOUBLE "Vector unit programs compute in double precision (vu_fast.hpp)" OFF)
endif()
if(PS2_VU_DOUBLE)
    target_compile_definitions(ps2rt PUBLIC PS2_VU_DOUBLE=1)
endif()
option(PS2_VU_MEM_NATIVE "VU data memory words in the host's order" ON)
if(PS2_VU_MEM_NATIVE)
    target_compile_definitions(ps2rt PUBLIC PS2_VU_MEM_NATIVE=1)
endif()
target_link_libraries(ps2rt PUBLIC wl_platform wl_codec)
if(NOT WL_PLATFORM STREQUAL "wii")
    target_link_libraries(ps2rt PUBLIC wl_gxsoft)
endif()
target_compile_options(ps2rt PRIVATE -Wall -Wextra -ffp-contract=off)
if(NOT WL_PLATFORM STREQUAL "wii")
    find_package(Threads REQUIRED)
    target_link_libraries(ps2rt PUBLIC Threads::Threads atomic)
endif()

if(WL_PLATFORM STREQUAL "wii")
    # the guest's memories are placed by the runner (host/guest_mem_wii.c), and no array stands for the GS's memory
    target_compile_definitions(ps2rt PUBLIC PS2_GUEST_MEMORY_EXTERNAL=1 PS2_GS_NO_MEMORY=1 PS2_IOP_PAGED_TABLES=1 PS2_NO_WATCH=1 PS2_NO_VU_THREAD=1)
    # (the VIF keeps no history and no counts of its commands: src/vif.cpp)
    target_compile_definitions(ps2rt PRIVATE PS2_VIF_LEAN=1)
    # (and the sound chip works out 64 samples at a time: src/iop/spu2.cpp)
    target_compile_definitions(ps2rt PRIVATE PS2_SPU2_BATCH=64)
    # (the translated code keeps main memory's place and end in registers: ps2/memory.hpp)
    target_compile_definitions(ps2rt PUBLIC PS2_RAM_OPAQUE=1)
    # A load or store by the stack pointer or the global pointer is main memory's without being asked
    # (ps2/unit_memory.hpp; a build with PS2_STACK_TRAP on a PC says whether a game keeps to that: Tekken 5 does).
    # (the console's time by stretch of the runtime on the runner's report lines: ps2/spans.hpp; only the files that
    # hold a stretch are compiled with it, so that turning it on does not build the game's units again)
    option(PS2_SPANS "Time the runtime's stretches from the console's time base" OFF)
    if(PS2_SPANS)
        # (the runner and a title's own code get it where they are built: cmake/Ps2Title.cmake)
        set_property(SOURCE ${PS2_RT}/kernel.cpp ${PS2_RT}/hw.cpp ${PS2_RT}/dmac.cpp ${PS2_RT}/vif.cpp ${PS2_RT}/vu_micro.cpp ${PS2_RT}/system.cpp ${PS2_RT}/iop/kernel.cpp gs/gx_gpu.cpp
                     APPEND PROPERTY COMPILE_DEFINITIONS PS2_SPANS=1)
    endif()
    option(PS2_STACK_IN_RAM "The stack and global pointers point into main memory" ON)
    if(PS2_STACK_IN_RAM)
        target_compile_definitions(ps2rt PUBLIC PS2_STACK_IN_RAM=1)
    endif()
    # (Dolphin's translator leaves a byte-reversed store whose address is one register to its interpreter: ps2/cpu.hpp)
    target_compile_definitions(ps2rt PUBLIC PS2_STORES_INDEXED=1)
    # (and makes the FPU's sums in double precision, which that translator does in less than half the time: ps2/fpu.hpp)
    target_compile_definitions(ps2rt PUBLIC PS2_FP_DOUBLE=1)
    # (and keeps a sum or a product as the processor made it, without the three instructions that ask whether it is an
    # infinity: ps2/fpu.hpp, PS2_FP_LOOSE. OFF has the console's largest number and zero in their places.)
    option(PS2_FP_LOOSE "Wii: sums and products without the test for an infinity or a NaN" ON)
    if(PS2_FP_LOOSE)
        target_compile_definitions(ps2rt PUBLIC PS2_FP_LOOSE=1)
    endif()
    # One thread runs the emulation: a function's static variable needs no lock around its first use. (GCC's check of
    # the guard ends in an isync on PowerPC, in every call of every function that has such a variable: the runtime
    # reads its environment switches that way, in the VIF's and the vector units' inner functions.)
    target_compile_options(ps2rt PUBLIC -fno-threadsafe-statics)
    # No condition is kept in the fields of the condition register a function must preserve: a function that uses
    # one saves the register on entry (mfcr) and restores it on return (mtcrf), and an emulator's translator pays for
    # both as it does not for other instructions (Dolphin calls a routine for mfcr): every recompiled EE function,
    # every vector unit program.
    target_compile_options(ps2rt PUBLIC -ffixed-cr2 -ffixed-cr3 -ffixed-cr4)
    # (and no global common subexpressions: that pass keeps the result of a compare it finds twice, the test of an
    # address most of all, across the calls between the two, which is an mfcr and an mtcrf for each)
    # (Both also make for fewer instructions, which is the Wii's own time: with the three fields free and the pass
    # on, a frame of Tekken 5 is 0.03 ms longer.)
    target_compile_options(ps2rt PUBLIC -fno-gcse)
endif()
