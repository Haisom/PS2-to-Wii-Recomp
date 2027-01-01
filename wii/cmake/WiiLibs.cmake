# SPDX-License-Identifier: MIT
# Shared build helpers: warning flags for WiiLibs code and the wl_add_test helper.

set(WL_WARNING_FLAGS
    -Wall -Wextra -Wshadow -Wconversion -Wstrict-prototypes -Wmissing-prototypes
    -Wvla -Wundef)

# wl_target_defaults(<target> [DETERMINISTIC]): warnings and the include root (so headers are
# included as "wl/<module>/<file>.h"). DETERMINISTIC adds -ffp-contract=off, for code whose
# results must match bit for bit across CPUs.
function(wl_target_defaults target)
    cmake_parse_arguments(A "DETERMINISTIC" "" "" ${ARGN})
    target_compile_options(${target} PRIVATE ${WL_WARNING_FLAGS})
    if(WL_WERROR)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
    if(A_DETERMINISTIC)
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
    target_include_directories(${target} PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>)
endfunction()

# wl_gpu_path(<library>): a library on the Xbox side's GPU path takes that path's compiler settings.
# xbox/cmake/XboxGpuPath.cmake defines it (the top level includes it when WL_XBOX is on); without the Xbox
# side it does nothing.
function(wl_gpu_path target)
endfunction()

# wl_add_test(<name> SOURCES <files...> [LIBS <targets...>] [LABELS <labels...>] [ARGS <args...>])
# Builds a greatest test executable and registers it with ctest. Labels: unit, be (also runs
# on the big-endian ppc-be build), dump (needs real game files, skipped without them).
function(wl_add_test name)
    cmake_parse_arguments(A "" "" "SOURCES;LIBS;LABELS;ARGS" ${ARGN})
    if(NOT A_LABELS)
        set(A_LABELS unit)
    endif()
    add_executable(${name} ${A_SOURCES})
    wl_target_defaults(${name})
    target_link_libraries(${name} PRIVATE greatest ${A_LIBS})
    add_test(NAME ${name} COMMAND ${name} ${A_ARGS})
    set_tests_properties(${name} PROPERTIES LABELS "${A_LABELS}")
endfunction()

# wl_platform_trace_exits(<executable>): the program logs every way out of itself ("exit(0) from
# 80001234 ...", wl/platform/backtrace.h) by wrapping exit, _exit, abort and SYS_ResetSystem with
# the functions in wl/platform/wii/trace_wii.c. Wii only; elsewhere it does nothing.
function(wl_platform_trace_exits target)
    if(WL_PLATFORM STREQUAL "wii")
        target_link_options(${target} PRIVATE
            "LINKER:--wrap=exit,--wrap=_exit,--wrap=abort,--wrap=SYS_ResetSystem")
    endif()
endfunction()

# wl_platform_heap_overflow(<executable>): malloc and its relatives spill from newlib's heap into a
# wl_mem heap (wl/platform/heap_overflow.h) once newlib's is full, by wrapping them with the
# functions in wl/platform/wii/heap_wrap_wii.c. Call wl_heap_overflow_enable(tag) after
# wl_mem_init to arm it. Wii only; elsewhere it does nothing. A build without CMake passes
# --wrap=<name> for each name in WL_HEAP_OVERFLOW_WRAPS and -u __wrap_malloc itself.
# (a cache entry: a title project calls the function from its own scope, as with WL_CMAKE_DIR)
set(WL_HEAP_OVERFLOW_WRAPS malloc calloc realloc free memalign aligned_alloc malloc_usable_size
    _malloc_r _calloc_r _realloc_r _free_r _memalign_r _malloc_usable_size_r
    CACHE INTERNAL "the names wl_platform_heap_overflow wraps")
function(wl_platform_heap_overflow target)
    if(WL_PLATFORM STREQUAL "wii")
        set(flags "")
        foreach(name IN LISTS WL_HEAP_OVERFLOW_WRAPS)
            list(APPEND flags "--wrap=${name}")
        endforeach()
        list(JOIN flags "," joined)
        # -u pulls the wrappers out of libwl_platform.a even when only libc's objects call malloc
        target_link_options(${target} PRIVATE "LINKER:${joined}" "LINKER:-u,__wrap_malloc")
    endif()
endfunction()

# wl_gfx_wrap_sqrtf(<executable>): every call of sqrtf in the program, the libraries' too, is
# wl_sqrtf_exact (wl/gfx/gfx_sqrt.h): the correctly rounded root, bit for bit newlib's, without
# newlib's loop of a bit a step (about 60 instructions on Broadway against about 290). The program
# links wl_gfx, which holds __wrap_sqrtf. On any platform with GNU ld; a build without CMake passes
# -Wl,--wrap=sqrtf -Wl,-u,__wrap_sqrtf and links libwl_gfx.a.
function(wl_gfx_wrap_sqrtf target)
    target_link_libraries(${target} PRIVATE wl_gfx)
    # -u pulls __wrap_sqrtf out of libwl_gfx.a even when only libc's objects call sqrtf
    target_link_options(${target} PRIVATE "LINKER:--wrap=sqrtf" "LINKER:-u,__wrap_sqrtf")
endfunction()

# wl_gfx_wrap_sqrt(<executable>): the same for sqrt, double: every call is wl_sqrt_exact (wl/gfx/gfx_sqrt.h),
# the bits newlib's sqrt gives, without its bit-a-step loop.
function(wl_gfx_wrap_sqrt target)
    target_link_libraries(${target} PRIVATE wl_gfx)
    target_link_options(${target} PRIVATE "LINKER:--wrap=sqrt" "LINKER:-u,__wrap_sqrt")
endfunction()
