# SPDX-License-Identifier: MIT
# The portable core (heap, memory system, ring, async files) on the host stubs; all of it is
# byte-order independent, so it also runs on the big-endian ppc-be build.
wl_add_test(test_platform_mem_heap SOURCES test_platform_mem_heap.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_mem SOURCES test_platform_mem.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_mem_fixed SOURCES test_platform_mem_fixed.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_mem_limit SOURCES test_platform_mem_limit.c LIBS wl_platform LABELS unit be)
# The console's memory map as numbers (mem_bats.h): exact BATs, MEM2's claim and the drivers' reserve, IOS's MEM2 top.
wl_add_test(test_platform_mem_bats SOURCES test_platform_mem_bats.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_ring SOURCES test_platform_ring.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_log_ring SOURCES test_platform_log_ring.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_log_writer SOURCES test_platform_log_writer.c LIBS wl_platform LABELS unit be)
# The display queue (present.c) against a simulated video interface.
wl_add_test(test_platform_present SOURCES test_platform_present.c LIBS wl_platform LABELS unit be)
# The video mode the console's settings ask for (video_mode.c): every combination.
wl_add_test(test_platform_video_mode SOURCES test_platform_video_mode.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_xfb SOURCES test_platform_xfb.c LIBS wl_platform LABELS unit be)
# The libogc replacements' arithmetic against the SDK's and libogc's (sdk_ogc.c).
wl_add_test(test_platform_sdk_ogc SOURCES test_platform_sdk_ogc.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_fs SOURCES test_platform_fs.c suite_fs.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_backtrace SOURCES test_platform_backtrace.c LIBS wl_platform LABELS unit be)
# The floating-point catcher (fpcatch.h): its decode, record and log; on ppc-be (qemu models FPSCR[VE] and the
# precise mode) the FPSCR's read and clear after each invalid operation and a real trap's round trip.
wl_add_test(test_platform_fpcatch SOURCES test_platform_fpcatch.c LIBS wl_platform LABELS unit be)
# The FP unit's owner (fpowner.h): the rule, a thread's end that owns the unit (with a model of the lazy FP's
# save into a freed block), the probes' records, the sentinel's patterns and compare, and the log's lines.
wl_add_test(test_platform_fpowner SOURCES test_platform_fpowner.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_net SOURCES test_platform_net.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_net_stream SOURCES test_platform_net_stream.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_posix SOURCES test_platform_posix.c suite_posix.c LIBS wl_platform LABELS unit be)
# Crash-safe file replacement and the sweep after a cut one; the directory listing cache (POSIX paths, a temp folder).
wl_add_test(test_platform_file_replace SOURCES test_platform_file_replace.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_dircache SOURCES test_platform_dircache.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_fat_map SOURCES test_platform_fat_map.c LIBS wl_platform LABELS unit be)
# Writes straight to the SD card: which go straight, their commands along a file's runs (fs.h).
wl_add_test(test_platform_fs_write SOURCES test_platform_fs_write.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_random SOURCES test_platform_random.c LIBS wl_platform LABELS unit be)
# The time base's conversions (timebase.h) against a bit-by-bit division: edges, wrap, random counts.
wl_add_test(test_platform_timebase SOURCES test_platform_timebase.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_host SOURCES test_platform_host.c LIBS wl_platform LABELS unit be)
# The FIFO checker (host/gx_fifo_check_host.h): vertices read back as GX reads them, by slot.
wl_add_test(test_platform_gx_fifo_check SOURCES test_platform_gx_fifo_check.c LIBS wl_platform LABELS unit be)
# The render targets (the owner of the EFB, parking, resolving, clearing) and the ramp, on the host stub.
wl_add_test(test_platform_target SOURCES test_platform_target.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_thread SOURCES test_platform_thread.c suite_threads.c LIBS wl_platform LABELS unit be)

# TEV programs: the builder, validator and evaluator (portable, also on ppc-be) ...
wl_add_test(test_platform_tev SOURCES test_platform_tev.c LIBS wl_platform LABELS unit be)
# The shadow of the texture maps' registers and the vertex arrays (gx_shadow.c), shared by both backends.
wl_add_test(test_platform_gx_shadow SOURCES test_platform_gx_shadow.c LIBS wl_platform LABELS unit be)
# The GX state ledger (gx_ledger.c): a helper's state read by the renderer's next primitive, fed by hand.
wl_add_test(test_platform_gx_ledger SOURCES test_platform_gx_ledger.c LIBS wl_platform LABELS unit be)
# The texture event trace (tex_trace.c): its rings and dumps.
wl_add_test(test_platform_tex_trace SOURCES test_platform_tex_trace.c LIBS wl_platform LABELS unit be)

# ... and the Wii apply step (wii/tev_wii.c) compiled against a recording stand-in for libogc's GX.
# It must not link wl_platform, whose host backend has its own wl_tev_apply_unchecked.
wl_add_test(test_platform_tev_gx
    SOURCES test_platform_tev_gx.c gx_stub/gx_stub.c
            ${WII_DIR}/wl/platform/tev.c ${WII_DIR}/wl/platform/wii/tev_wii.c
            ${WII_DIR}/wl/platform/gx_shadow.c gx_stub/tex_trace_stub.c
    LIBS wl_base LABELS unit be)
target_include_directories(test_platform_tev_gx BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gx_stub)

# The render targets' GPU half (wii/gx_target_wii.c) with their bookkeeping (gx_target.c): the exact GX calls,
# in order, against the same recording stand-in. Not wl_platform either (the stand-in provides the rest).
wl_add_test(test_platform_target_gx
    SOURCES test_platform_target_gx.c gx_stub/gx_stub.c
            ${WII_DIR}/wl/platform/gx_target.c ${WII_DIR}/wl/platform/gx_common.c
            ${WII_DIR}/wl/platform/wii/gx_target_wii.c ${WII_DIR}/wl/platform/gx_reach.c
            ${WII_DIR}/wl/platform/wii/dabr_wii.c ${WII_DIR}/wl/platform/fault_note.c
            gx_stub/tex_trace_stub.c
    LIBS wl_base LABELS unit be)
target_include_directories(test_platform_target_gx BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gx_stub)

# The GPU's reach in memory (gx_reach.h: textures with their levels, TLUT loads, EFB copies; fifoverify's) with
# planted overruns, and the switch targetverify's compare (wii/gx_target_wii.c against the same recording stand-in,
# a memory view of the test's own for the uncached mirror: a line left in the cache across a copy found).
wl_add_test(test_platform_gx_reach
    SOURCES test_platform_gx_reach.c gx_stub/gx_stub.c
            ${WII_DIR}/wl/platform/gx_target.c ${WII_DIR}/wl/platform/gx_common.c
            ${WII_DIR}/wl/platform/wii/gx_target_wii.c ${WII_DIR}/wl/platform/gx_reach.c
            ${WII_DIR}/wl/platform/wii/dabr_wii.c ${WII_DIR}/wl/platform/fault_note.c
            gx_stub/tex_trace_stub.c
    LIBS wl_base LABELS unit be)
target_include_directories(test_platform_gx_reach BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gx_stub)

# The transform unit's flush for a renderer's own vertex formats (wii/gx_flush_wii.c, gx_vertex.c's sizes):
# the bytes sent before a primitive, against the same recording stand-in (OpenCE-Wii's device draws through it).
wl_add_test(test_platform_flush_gx
    SOURCES test_platform_flush_gx.c gx_stub/gx_stub.c
            ${WII_DIR}/wl/platform/gx_vertex.c ${WII_DIR}/wl/platform/wii/gx_flush_wii.c
    LIBS wl_base LABELS unit be)
target_include_directories(test_platform_flush_gx BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gx_stub)

# The loops that write a vertex into the write-gather pipe (gx_pipe_words.h): every store against the plain
# loops, over a recorder. bench_gx_pipe counts their instructions under qemu (tools/qemu_icount.py).
wl_add_test(test_platform_gx_pipe SOURCES test_platform_gx_pipe.c LIBS wl_base LABELS unit be)
# The FIFO read back's record and search (gx_fifo_verify.h, the switch fifoverify): against the loops above.
wl_add_test(test_platform_gx_fifo_verify SOURCES test_platform_gx_fifo_verify.c LIBS wl_base LABELS unit be)
# The FIFO's commands decoded as GX reads them (gx_fifo_decode.c: the hang report's window, fifoverify's rules).
wl_add_test(test_platform_gx_fifo_decode SOURCES test_platform_gx_fifo_decode.c LIBS wl_platform LABELS unit be)
# The GX recording (gx_record.c: the console's FIFO and the memory it reads, for xbox/tools/gxfifo_play).
wl_add_test(test_platform_gx_record SOURCES test_platform_gx_record.c LIBS wl_platform LABELS unit be)
# The switch gxstatefull's bytes (gx_statefull.c: every state register sent again from the recording's shadow).
wl_add_test(test_platform_gx_statefull SOURCES test_platform_gx_statefull.c LIBS wl_platform LABELS unit be)
# What the recording's shadow costs, counted under qemu (tools/qemu_icount.py --per): bench_gx_shadow <file.gxf|-> <runs>
add_executable(bench_gx_shadow bench_gx_shadow.c)
wl_target_defaults(bench_gx_shadow)
target_link_libraries(bench_gx_shadow PRIVATE wl_platform)
add_test(NAME bench_gx_shadow_runs COMMAND bench_gx_shadow - 2)
set_tests_properties(bench_gx_shadow_runs PROPERTIES LABELS "unit;be")
# The recording played again on a GX (gx_replay.c: what wl_gxplay.dol sends the real GX), on a synthetic recording.
wl_add_test(test_platform_gx_replay SOURCES test_platform_gx_replay.c LIBS wl_platform LABELS unit be)
# The GX command stream's hardware rules (gx_rules.c: fifoverify's validator), a planted violation per rule.
wl_add_test(test_platform_gx_rules SOURCES test_platform_gx_rules.c LIBS wl_platform LABELS unit be)
# What the rules cost a draw, counted under qemu (tools/qemu_icount.py --per): bench_gx_rules <frames of 500 draws>.
add_executable(bench_gx_rules bench_gx_rules.c)
wl_target_defaults(bench_gx_rules)
target_link_libraries(bench_gx_rules PRIVATE wl_platform)
add_test(NAME bench_gx_rules_runs COMMAND bench_gx_rules 2)
set_tests_properties(bench_gx_rules_runs PROPERTIES LABELS "unit;be")
add_executable(bench_gx_pipe bench_gx_pipe.c bench_gx_pipe_data.c)
wl_target_defaults(bench_gx_pipe)
target_link_libraries(bench_gx_pipe PRIVATE wl_platform) # (gxmat: the lists' recorders)
add_test(NAME bench_gx_pipe_runs COMMAND bench_gx_pipe new_words 6 1000)
set_tests_properties(bench_gx_pipe_runs PROPERTIES LABELS "unit;be")
# What stalls the console's processor: instruction patterns timed in loops (bench_pipeline.c). The Wii
# builds it as a DOL of its own (tests/console); here it only runs (the times mean nothing off the console).
add_executable(bench_pipeline bench_pipeline.c)
wl_target_defaults(bench_pipeline)
target_link_libraries(bench_pipeline PRIVATE wl_platform)
add_test(NAME bench_pipeline_runs COMMAND bench_pipeline 4096)
set_tests_properties(bench_pipeline_runs PROPERTIES LABELS "unit;be")
add_test(NAME bench_pipeline_tuned COMMAND bench_pipeline 4096 l2fast dcfa0)
set_tests_properties(bench_pipeline_tuned PROPERTIES LABELS "unit;be")

# The spill-over heap: the portable core against a fake primary allocator ...
wl_add_test(test_platform_heap_overflow SOURCES test_platform_heap_overflow.c LIBS wl_platform LABELS unit be)
# ... and the newlib wrap layer (wii/heap_wrap_wii.c, which includes no libogc header) against a fake newlib.
# (Host builds of wl_platform do not carry that file, so there is no second copy to clash with.)
wl_add_test(test_platform_heap_wrap SOURCES test_platform_heap_wrap.c
            ${WII_DIR}/wl/platform/wii/heap_wrap_wii.c LIBS wl_platform LABELS unit be)
# Who holds the heap: the accounting by call site that the wrap layer feeds.
wl_add_test(test_platform_heap_sites SOURCES test_platform_heap_sites.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_mem_census SOURCES test_platform_mem_census.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_profile SOURCES test_platform_profile.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_stop SOURCES test_platform_stop.c LIBS wl_platform LABELS unit be)
# Leaving the program: shutdown hooks, the system buttons' thread, the GX FIFO's size from its budget.
wl_add_test(test_platform_shutdown SOURCES test_platform_shutdown.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_profile_arm SOURCES test_platform_profile_arm.c LIBS wl_platform LABELS unit be)
# The hardware counters' engine (hwcount.c) on a fake machine: groups, windows, medians, the verdict, the log.
wl_add_test(test_platform_hwcount SOURCES test_platform_hwcount.c LIBS wl_platform LABELS unit be)

# Input shaping (sticks, triggers, the Remote's pointer): portable, also on ppc-be ...
wl_add_test(test_platform_input_shape SOURCES test_platform_input_shape.c LIBS wl_platform LABELS unit be)
# ... and the folding of a frame's reports into one (input_reports.c).
wl_add_test(test_platform_input_reports SOURCES test_platform_input_reports.c LIBS wl_platform LABELS unit be)

# ... and a Nunchuk's thrust found in synthetic acceleration traces (input_gesture.c).
wl_add_test(test_platform_input_gesture SOURCES test_platform_input_gesture.c LIBS wl_platform LABELS unit be)

# ... and the Wii input backend (wii/input_wii.c) compiled against stand-ins for libogc's WPAD, PAD
# and keyboard, which answer from what the test sets up. It links wl_base for the log only.
wl_add_test(test_platform_input_wii
    SOURCES test_platform_input_wii.c input_stub/input_stub.c
            ${WII_DIR}/wl/platform/wii/input_wii.c ${WII_DIR}/wl/platform/input_shape.c
            ${WII_DIR}/wl/platform/input_reports.c
    LIBS wl_base LABELS unit be)
target_include_directories(test_platform_input_wii BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/input_stub)
target_link_libraries(test_platform_input_wii PRIVATE m)

# The frame overlay hook, its drawing helpers and font (overlay.c) on the host GX stub, and the audio
# output's master fade (audio_gain.c).
wl_add_test(test_platform_overlay SOURCES test_platform_overlay.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_audio_fade SOURCES test_platform_audio_fade.c LIBS wl_platform LABELS unit be)

# The HOME menu and its notices, the wrist strap reminder, and the shell that joins them to the
# console and the frame overlay (home_menu.c, strap_screen.c, home_shell.c and their drawing).
wl_add_test(test_platform_home_menu SOURCES test_platform_home_menu.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_strap_screen SOURCES test_platform_strap_screen.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_home_shell SOURCES test_platform_home_shell.c LIBS wl_platform LABELS unit be)
# The Broadway block operations (memfast.h) against the C library at every length 0..300 and
# alignment, plain and as the program's memcpy & co. through --wrap (the file compiled in, with the
# switch off and on); bench_memfast counts them under qemu (tools/qemu_icount.py).
wl_add_test(test_platform_memfast SOURCES test_platform_memfast.c LIBS wl_platform LABELS unit be)
wl_add_test(test_platform_memfast_wrap SOURCES test_platform_memfast.c ${WII_DIR}/wl/platform/wii/memfast_wii.c
            LIBS wl_platform LABELS unit be)
target_compile_definitions(test_platform_memfast_wrap PRIVATE WL_MEMFAST_WRAP=1 WL_MEMFAST_HIST=1)
target_link_options(test_platform_memfast_wrap PRIVATE "LINKER:--wrap=memcpy,--wrap=memmove,--wrap=memset,--wrap=memcmp")
set_source_files_properties(${WII_DIR}/wl/platform/wii/memfast_wii.c PROPERTIES
                            COMPILE_OPTIONS "-fno-builtin;-fno-tree-loop-distribute-patterns")
add_executable(bench_memfast bench_memfast.c)
wl_target_defaults(bench_memfast)
target_link_libraries(bench_memfast PRIVATE wl_platform)
add_test(NAME bench_memfast_runs COMMAND bench_memfast copy fast 300 3 1 10)
set_tests_properties(bench_memfast_runs PROPERTIES LABELS "unit;be")
# gxmat: the projection's shadow in place and the display lists' recorders a store a store (gx_shadow.h,
# gx_direct_list_words.c): the old ways' answers and bytes.
wl_add_test(test_platform_gxmat SOURCES test_platform_gxmat.c LIBS wl_platform LABELS unit be)

# The SD card's cache, libdvm's with a fix for transfers across two of its pages (wii/dvm_cache_fix.c), over a disc in memory:
# as the Wii programs link it, and as libfat.a has it.
foreach(v "" _bug)
    wl_add_test(test_dvm_cache${v} SOURCES test_dvm_cache.c ${WII_DIR}/wl/platform/wii/dvm_cache_fix.c)
    target_include_directories(test_dvm_cache${v} BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/dvm_stub)
endforeach()
target_compile_definitions(test_dvm_cache_bug PRIVATE DVM_CACHE_UPSTREAM_BUG)
