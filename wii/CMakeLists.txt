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
list(APPEND PS2_RT_SOURCES ${PS2_RT}/gs/gs.cpp ${PS2_RT}/gs/raster.cpp ${PS2_RT}/gs/queue.cpp gs/gx_gpu.cpp gs/vu_strips.cpp host/platform_start.cpp)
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
if(WL_PLATFORM STREQUAL "wii")
    # (nothing calls the software rasteriser there, so without its row-at-a-time paths, 400 KB)
    set_source_files_properties(${PS2_RT}/gs/raster.cpp PROPERTIES COMPILE_DEFINITIONS PS2_GS_NO_ROWS=1)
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
    target_compile_options(ps2rt PUBLIC -pthread)
    target_link_libraries(ps2rt PUBLIC -pthread atomic)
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
    # (the console's time by stretch of the runtime on the runner's report lines: ps2/spans.hpp; only the files that
    # hold a stretch are compiled with it, so that turning it on does not build the game's units again)
    option(PS2_SPANS "Time the runtime's stretches from the console's time base" OFF)
    if(PS2_SPANS)
        # (the runner and a title's own code get it where they are built: cmake/Ps2Title.cmake)
        set_property(SOURCE ${PS2_RT}/kernel.cpp ${PS2_RT}/hw.cpp ${PS2_RT}/dmac.cpp ${PS2_RT}/vif.cpp ${PS2_RT}/vu_micro.cpp ${PS2_RT}/system.cpp ${PS2_RT}/iop/kernel.cpp gs/gx_gpu.cpp
                     APPEND PROPERTY COMPILE_DEFINITIONS PS2_SPANS=1)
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

# The runner's pieces: its options and SYSTEM.CNF text, the controllers' map, the launcher's screen, the disc reader.
add_library(ps2host STATIC host/runner_text.c host/pad_map.c host/launcher.c host/disc/wl_ps2_disc.c
    host/memcard_file.c)
target_include_directories(ps2host PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(ps2host PUBLIC wl_platform wl_base)
if(WL_PLATFORM STREQUAL "wii")
    target_sources(ps2host PRIVATE host/guest_mem_wii.c host/stdio_log_wii.c)
    # The EE's memory by pages, the ones a frame uses in MEM1 (host/runner_wii.h, PS2WII_RAM_PAGES). Dolphin runs
    # such a build only with its MMU on (Core.MMU).
    option(PS2_RAM_PAGES "Wii: the EE's memory mapped by pages, its hot ones in a pool of MEM1" ON)
    if(PS2_RAM_PAGES)
        target_compile_definitions(ps2host PUBLIC PS2WII_RAM_PAGES=1)
        # (a load or store that lands in the window outside its pages done as the guest's access, through the
        # runtime's far path: host/guest_fault_wii.c, the runner's --guest-faults and --fault-test)
        target_sources(ps2host PRIVATE host/guest_fault_wii.c host/guest_fault_glue.cpp)
        set_source_files_properties(host/guest_fault_glue.cpp PROPERTIES
            INCLUDE_DIRECTORIES "$<TARGET_PROPERTY:ps2rt,INTERFACE_INCLUDE_DIRECTORIES>"
            COMPILE_DEFINITIONS "$<TARGET_PROPERTY:ps2rt,INTERFACE_COMPILE_DEFINITIONS>"
            COMPILE_OPTIONS "$<TARGET_PROPERTY:ps2rt,INTERFACE_COMPILE_OPTIONS>")
    endif()
    # With the pages: the loads and stores the translation names near (eerecomp --far) and the title's host
    # functions add the guest's address to the window's start and test nothing (ps2/unit_memory.hpp); an address
    # that is neither main memory nor the scratchpad faults and is served from the fault (host/guest_fault_wii.c).
    option(PS2_RAM_UNCHECKED "Wii, PS2_RAM_PAGES: near loads and stores without the test of their address" ON)
    if(PS2_RAM_PAGES AND PS2_RAM_UNCHECKED)
        target_compile_definitions(ps2rt PUBLIC PS2_RAM_UNCHECKED=1)
    endif()
endif()

# ---------------------------------------------------------------------------------------------------------------------
# The titles. Everything above is the same for every game; a runner is that with one game's translation and the code
# written for that game, if any (cmake/Ps2Title.cmake, host/title.hpp).
set(PS2_WII_DIR ${PROJECT_SOURCE_DIR})
# (On the Wii the units that are not hot are built for size, and all without exceptions: the translated code throws none and
# none passes through it, and the tables to unwind it were 2.5 MB of Tekken 5's 24 MB of MEM1.)
if(WL_PLATFORM STREQUAL "wii")
    set(_title_flags "-Os -fno-exceptions")
else()
    set(_title_flags "-O1")
endif()
set(PS2_TITLE_FLAGS "${_title_flags}" CACHE STRING "Optimisation of the generated code (a title may say its own)")
option(PS2_COLD_BLOCKS "Wii: the units' code that no run of the title's cover began goes to MEM2 (eerecomp --cover)" ON)
# (The compiler divides a function into run and never-run blocks only when it optimises for speed, not at -Os: the
# divided units are built -O2 with -Os's ways named one by one: no padding before labels, stmw/lmw, a call's link
# register saved once a function. A unit of 195 KB at -Os is 204 KB so.
# r12 and the count register are kept out of the code (the compiler holds plain values in CTR too): a jump between a function's two parts is a branch the linker
# sends through an island (--relax: MEM1 and MEM2 are further apart than a branch reaches), and the island loads
# its target with r12 and CTR. A call may lose both, a jump inside a function may not: a first build ran a
# register of the game's with an island's address in it.)
set(PS2_COLD_FLAGS "-O2;-falign-functions=4;-falign-jumps=1;-falign-loops=1;-falign-labels=1;-mmultiple;-fno-shrink-wrap;-fno-shrink-wrap-separate;-ffixed-r12;-ffixed-ctr;-fno-branch-count-reg" CACHE STRING "Wii, PS2_COLD_BLOCKS: the optimisation of the divided units")
set(PS2_SMALL_FLAGS "--param=max-inline-insns-single=4;--param=max-inline-insns-auto=4;--param=early-inlining-insns=4;-fno-partial-inlining" CACHE STRING "Wii, PS2_COLD_BLOCKS: what the divided units built small are compiled with besides")
set(PS2_HI_SHARE "" CACHE STRING "Wii: percent of a title's units that are not hot placed in MEM2 (0: none; empty: 80 with a list of hot units, 40 without)")
set(PS2_HOT_FLAGS "-O2;-ffp-contract=off" CACHE STRING "Wii: what the hot units are compiled with besides the title's flags")
if(WL_PLATFORM STREQUAL "wii")
    option(PS2_HEAP_SITES "The runner's --census lists the call sites that hold the heap" OFF)
    # The Wii's units are assembled through tools/ppc_islands.py: the likely way of a test does not take a branch.
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-prog-name=as OUTPUT_VARIABLE PS2_REAL_AS OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(PS2_ISLANDS_PY "${CMAKE_CURRENT_SOURCE_DIR}/tools/ppc_islands.py")
    configure_file(tools/as_islands.sh.in "${CMAKE_BINARY_DIR}/islands/as" @ONLY
                   FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endif()
include(cmake/Ps2Title.cmake)

# The generic runner: any game, as eerecomp translated it and nothing more. -DPS2_GENERATED=<folder eerecomp wrote>
# (never in the repository) makes the targets ps2wii and, off the Wii, ps2check.
set(PS2_GENERATED "" CACHE PATH "The generic runner: the folder with the C++ generated for a game")
set(PS2WII_TITLE "title" CACHE STRING "The generic runner: the title's folder name on the SD card (sd:/ps2/<name>)")
set(PS2_HOT_UNITS "" CACHE FILEPATH "The generic runner, Wii: the units to build for speed (a list of names; empty: hot_units.txt of PS2_GENERATED, if there is one); the others are built small")
if(PS2_GENERATED)
    set(_generic GENERATED "${PS2_GENERATED}" SD_NAME "${PS2WII_TITLE}")
    # (tools/explore.py leaves the list it found beside the code)
    if(PS2_HOT_UNITS)
        list(APPEND _generic HOT_UNITS "${PS2_HOT_UNITS}")
    elseif(EXISTS "${PS2_GENERATED}/hot_units.txt")
        list(APPEND _generic HOT_UNITS "${PS2_GENERATED}/hot_units.txt")
    endif()
    ps2_add_title("" ${_generic})
endif()

# The titles with code of their own: each folder of games/ says what it needs (its own GENERATED folder among it:
# a translation made with the title's list of host functions is not the generic one) and makes ps2wii_<name>.
file(GLOB _titles RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/games CONFIGURE_DEPENDS games/*/CMakeLists.txt)
foreach(_title IN LISTS _titles)
    get_filename_component(_title ${_title} DIRECTORY)
    add_subdirectory(games/${_title})
endforeach()

# The receiver: xi-on-anything's, as it is there (receiver/README.md says from where). An app of the card's that takes one
# program after another from wiiload, from the PC it was paired with. What runs here it gets the loader of (tools/wii_net_run.py).
if(WL_PLATFORM STREQUAL "wii")
    enable_language(ASM)
    set(_rx ${CMAKE_CURRENT_SOURCE_DIR}/receiver)
    add_executable(xi-receiver ${_rx}/loader/loader.c ${_rx}/loader/go.S ${_rx}/loader/return_stub.S ${_rx}/exit_wii.c ${_rx}/loader/wiiload.c
        ${_rx}/loader/receiver.c ${_rx}/loader/peer.c ${_rx}/launcher/launcher_core.c wl/platform/wii/sd_cache_split.c)
    add_executable(xi-return-test ${_rx}/tests/wii_return.c)
    foreach(_t xi-receiver xi-return-test)
        set_target_properties(${_t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" C_STANDARD 17 C_EXTENSIONS ON)
        target_include_directories(${_t} PRIVATE ${_rx} ${DEVKITPRO}/portlibs/ppc/include)
        # (its own build's flags, tools/build_wii.py there)
        target_compile_options(${_t} PRIVATE -Os -ffunction-sections -fdata-sections -fno-strict-aliasing)
        target_compile_definitions(${_t} PRIVATE FFXI_WII XI_WII_TRANSLATION WL_HITCLOCK_NONE)
        ogc_create_dol(${_t})
    endforeach()
    target_compile_definitions(xi-receiver PRIVATE XI_RECEIVER=1)
    target_link_options(xi-receiver PRIVATE "LINKER:--gc-sections" "LINKER:--wrap=dvmDiscCacheCreate")
    target_link_libraries(xi-receiver PRIVATE ${DEVKITPRO}/portlibs/ppc/lib/libz.a fat ogc m)
    target_link_libraries(xi-return-test PRIVATE ogc m)
    # (the same with itself inside, to start it once through the Homebrew Channel on a card without it)
    get_target_property(_rx_sources xi-receiver SOURCES)
    add_executable(xi-receiver-start ${_rx_sources} ${_rx}/loader/image.S)
    set_target_properties(xi-receiver-start PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" C_STANDARD 17 C_EXTENSIONS ON)
    foreach(_p INCLUDE_DIRECTORIES COMPILE_OPTIONS COMPILE_DEFINITIONS LINK_OPTIONS LINK_LIBRARIES)
        get_target_property(_v xi-receiver ${_p})
        set_target_properties(xi-receiver-start PROPERTIES ${_p} "${_v}")
    endforeach()
    set_source_files_properties(${_rx}/loader/image.S PROPERTIES OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/xi-receiver.dol"
        COMPILE_DEFINITIONS "XI_RECEIVER_IMAGE=\"${CMAKE_BINARY_DIR}/xi-receiver.dol\"")
    add_dependencies(xi-receiver-start xi-receiver)
    ogc_create_dol(xi-receiver-start)
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/PS2-Wiiload-Receiver.zip"
        COMMAND ${CMAKE_COMMAND} -E make_directory receiver-sd/apps/xi-receiver
        COMMAND ${CMAKE_COMMAND} -E copy xi-receiver.dol receiver-sd/apps/xi-receiver/boot.dol
        COMMAND ${CMAKE_COMMAND} -E copy ${_rx}/loader/meta.xml receiver-sd/apps/xi-receiver/meta.xml
        COMMAND ${CMAKE_COMMAND} -E chdir receiver-sd ${CMAKE_COMMAND} -E tar cf "${CMAKE_BINARY_DIR}/PS2-Wiiload-Receiver.zip" --format=zip apps
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}" DEPENDS xi-receiver ${_rx}/loader/meta.xml VERBATIM)
    add_custom_target(receiver_app DEPENDS "${CMAKE_BINARY_DIR}/PS2-Wiiload-Receiver.zip" xi-receiver-start xi-return-test)
endif()
