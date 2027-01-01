# SPDX-License-Identifier: MIT
# The GX runner's own pieces (wii/host), from WiiLibs: the memory card in its file, the disc in pieces and packs, the options
# file, SYSTEM.CNF and the controllers' map.
add_library(runner_pieces STATIC ${WII_DIR}/host/memcard_file.c ${WII_DIR}/host/runner_text.c ${WII_DIR}/host/pad_map.c
    ${WII_DIR}/host/disc/wl_ps2_disc.c)
target_include_directories(runner_pieces PUBLIC ${WII_DIR})
target_link_libraries(runner_pieces PUBLIC wl_platform wl_base)
foreach(t memcard_file runner_text disc_reader)
    wl_add_test(test_${t} SOURCES test_${t}.c LIBS runner_pieces)
endforeach()
# (the runtime's side of it is the test's: only the storage is asked)
wl_add_test(test_memcard_source SOURCES test_memcard_source.cpp ${WII_DIR}/host/memcard_source.cpp LIBS runner_pieces)
target_compile_features(test_memcard_source PRIVATE cxx_std_20)
target_include_directories(test_memcard_source PRIVATE ${WII_DIR}/../third_party/ps2-native-recomp/runtime/include)
