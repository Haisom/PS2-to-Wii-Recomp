ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
.DEFAULT_GOAL := all
PS2WII_BUILD_ROOT ?= $(ROOT)/build
ifeq ($(OS),Windows_NT)
DEVKITPRO ?= C:/devkitPro
PYTHON ?= python
EXE := .exe
else
DEVKITPRO ?= /opt/devkitpro
PYTHON ?= python3
EXE :=
endif
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
# Keep the reservation in sync with include/ps2wii/overlay_config.hpp.
PS2WII_OVERLAY_SLOT_BASE ?= 0x922E0000
PS2WII_OVERLAY_SLOT_BYTES ?= 17825792
PS2WII_OVERLAY_PROFILES ?=
PS2WII_REUSE_PROFILE ?= 1
ifneq ($(PS2WII_REUSE_PROFILE),1)
ifneq ($(PS2WII_REUSE_PROFILE),0)
$(error PS2WII_REUSE_PROFILE must be 0 or 1)
endif
endif
export PS2WII_REUSE_PROFILE
export PS2WII_OVERLAY_PROFILES PS2WII_OVERLAY_SLOT_BASE PS2WII_OVERLAY_SLOT_BYTES

ifeq ($(strip $(PS2WII_GAME_OBJECTS)),)
$(error Set PS2WII_GAME_OBJECTS to a compiled eerecomp object directory)
endif

include $(DEVKITPPC)/wii_rules

TARGET := $(PS2WII_BUILD_ROOT)/ps2wii-strict-aot-probe
BUILD_DIR := $(PS2WII_BUILD_ROOT)/wii-runner-strict-aot
RUNTIME := $(ROOT)/third_party/ps2-native-recomp/runtime

# Strict AOT is diagnostic: EE code may only enter pretranslated code, and
# IOP code may only enter compiled entries from captured or statically linked IRXs.
# PS2 service/device implementations also remain, so it is not a full game.
STRICT_AOT ?= 1
ifneq ($(STRICT_AOT),1)
$(error Wii builds require STRICT_AOT=1. Interpreter fallback is unsupported)
endif
BOOT_DIAGNOSTICS ?= 0
ifneq ($(filter $(BOOT_DIAGNOSTICS),0 1),$(BOOT_DIAGNOSTICS))
$(error BOOT_DIAGNOSTICS must be 0 or 1)
endif
PS2WII_DIAGNOSTIC_COUNTER_ADDRESS ?=
ifneq ($(strip $(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)),)
ifneq ($(BOOT_DIAGNOSTICS),1)
$(error PS2WII_DIAGNOSTIC_COUNTER_ADDRESS requires BOOT_DIAGNOSTICS=1)
endif
endif

CODE_OVERLAYS ?= 0
ifneq ($(filter $(CODE_OVERLAYS),0 1),$(CODE_OVERLAYS))
$(error CODE_OVERLAYS must be 0 or 1)
endif
ifeq ($(CODE_OVERLAYS),1)
ifeq ($(strip $(PS2WII_OVERLAY_PLAN)),)
$(error Set PS2WII_OVERLAY_PLAN to a completed plan-overlays output directory)
endif
ifeq ($(strip $(PS2WII_GENERATED)),)
$(error Set PS2WII_GENERATED to the matching eerecomp generated directory)
endif
TARGET := $(PS2WII_BUILD_ROOT)/ps2wii-overlay-aot-probe
BUILD_DIR := $(PS2WII_BUILD_ROOT)/wii-runner-overlay-aot
OVERLAY_PACKAGE := $(PS2WII_BUILD_ROOT)/ps2wii-overlays
OVERLAY_KEEP_FILE := $(BUILD_DIR)/overlay-plan/overlay_keep.rsp
endif

RUNTIME_SOURCES := \
	$(RUNTIME)/src/memory.cpp \
	$(RUNTIME)/src/os.cpp \
	$(RUNTIME)/src/dispatch.cpp \
	$(RUNTIME)/src/system.cpp \
	$(RUNTIME)/src/kernel.cpp \
	$(RUNTIME)/src/hw.cpp \
	$(RUNTIME)/src/cop.cpp \
	$(RUNTIME)/src/disc.cpp \
	$(RUNTIME)/src/disc_bundle.cpp \
	$(RUNTIME)/src/disc_folder.cpp \
	$(RUNTIME)/src/inflate.cpp \
	$(RUNTIME)/src/dmac.cpp \
	$(RUNTIME)/src/vif.cpp \
	$(RUNTIME)/src/vu_micro.cpp \
	$(RUNTIME)/src/gs/gs.cpp \
	$(RUNTIME)/src/gs/gif.cpp \
	$(RUNTIME)/src/gs/queue.cpp \
	$(RUNTIME)/src/gs/raster.cpp \
	$(RUNTIME)/src/ipu/idct.cpp \
	$(RUNTIME)/src/ipu/ipu.cpp \
	$(RUNTIME)/src/iop/kernel.cpp \
	$(RUNTIME)/src/iop/hw.cpp \
	$(RUNTIME)/src/iop/io.cpp \
	$(RUNTIME)/src/iop/cdvd.cpp \
	$(RUNTIME)/src/iop/cdvdfsv.cpp \
	$(RUNTIME)/src/iop/mcfs.cpp \
	$(RUNTIME)/src/iop/romdir.cpp \
	$(RUNTIME)/src/iop/sif.cpp \
	$(RUNTIME)/src/iop/sio2.cpp \
	$(RUNTIME)/src/iop/spu2.cpp \
	$(RUNTIME)/src/iop/libs.cpp

ifeq ($(CODE_OVERLAYS),1)
RUNTIME_SOURCES += $(ROOT)/wii-runner/overlay_runtime.cpp
endif

RUNTIME_SOURCES += $(RUNTIME)/src/iop/cpu_aot.cpp

# The sound chip's mixing in paired singles (runtime/src/iop/spu2.cpp, the float path).
RUNTIME_ASM := $(ROOT)/wii/iop/spu2_mix_wii.S

RUNTIME_OBJECTS := $(patsubst $(ROOT)/%.cpp,$(BUILD_DIR)/%.o,$(RUNTIME_SOURCES)) $(patsubst $(ROOT)/%.S,$(BUILD_DIR)/%.o,$(RUNTIME_ASM))
GAME_OBJECTS := $(wildcard $(PS2WII_GAME_OBJECTS)/*.o)

# Recorded VU microprograms are translated ahead of time by vurecomp and then
# compiled here for Wii PowerPC. Strict AOT has no interpreter fallback when a
# runtime VU program is absent from this table.
PS2WII_VU_GENERATED ?=
VU_GENERATED_SOURCES :=
VU_GENERATED_OBJECTS :=
ifneq ($(strip $(PS2WII_VU_GENERATED)),)
ifeq ($(wildcard $(PS2WII_VU_GENERATED)/vu1_table.cpp),)
$(error PS2WII_VU_GENERATED must contain vurecomp output including vu1_table.cpp)
endif

ifeq ($(wildcard $(PS2WII_VU_GENERATED)/vurecomp.strict-aot),)
$(error STRICT_AOT=1 requires VU output generated with vurecomp --strict-aot)
endif
VU_GENERATED_SOURCES := $(wildcard $(PS2WII_VU_GENERATED)/vu1_*.cpp)
VU_GENERATED_OBJECTS := $(patsubst $(PS2WII_VU_GENERATED)/%.cpp,$(BUILD_DIR)/vu-generated/%.o,$(VU_GENERATED_SOURCES))
endif

# Optional output from the native IOP translator. The table registers fixed
# instruction entries; the strict runtime verifies each source word before
# entering generated Wii PPC code and fails closed on missing/changed code.
PS2WII_IOP_GENERATED ?=
IOP_GENERATED_SOURCES :=
IOP_GENERATED_OBJECTS :=
ifneq ($(strip $(PS2WII_IOP_GENERATED)),)
ifeq ($(wildcard $(PS2WII_IOP_GENERATED)/iop_table.cpp),)
$(error PS2WII_IOP_GENERATED must contain iop_table.cpp)
endif
ifeq ($(wildcard $(PS2WII_IOP_GENERATED)/iop_module_table.cpp),)
$(error PS2WII_IOP_GENERATED must contain iop_module_table.cpp)
endif
ifeq ($(wildcard $(PS2WII_IOP_GENERATED)/ioprecomp.strict-aot),)
$(error PS2WII_IOP_GENERATED must contain ioprecomp.strict-aot)
endif
IOP_GENERATED_SOURCES := $(filter-out $(PS2WII_IOP_GENERATED)/iop_table.cpp,$(wildcard $(PS2WII_IOP_GENERATED)/iop_*.cpp)) $(PS2WII_IOP_GENERATED)/iop_table.cpp
IOP_GENERATED_OBJECTS := $(patsubst $(PS2WII_IOP_GENERATED)/%.cpp,$(BUILD_DIR)/iop-generated/%.o,$(IOP_GENERATED_SOURCES))
endif

RUNNER_SOURCES := $(ROOT)/wii-runner/main.cpp $(ROOT)/wii-runner/sound.cpp $(ROOT)/wii-runner/atomic64.cpp $(ROOT)/wii-input/src/input.cpp
ifeq ($(BOOT_DIAGNOSTICS),1)
RUNNER_SOURCES += $(ROOT)/wii-runner/vector_probe.cpp
endif
ifeq ($(strip $(PS2WII_IOP_GENERATED)),)
RUNNER_SOURCES += $(ROOT)/wii-runner/iop_aot_stub.cpp
endif
RUNNER_OBJECTS := $(patsubst $(ROOT)/%.cpp,$(BUILD_DIR)/%.o,$(RUNNER_SOURCES))
# Around libfat's cache of the SD card, which loses writes without it (the file says how).
RUNNER_OBJECTS += $(BUILD_DIR)/wii/wl/platform/wii/sd_cache_split.o

ifeq ($(CODE_OVERLAYS),1)
GAME_OBJECTS := $(wildcard $(PS2WII_GAME_OBJECTS)/unit_*.o) $(PS2WII_GAME_OBJECTS)/table.o
OVERLAY_OBJECTS := $(BUILD_DIR)/overlay-plan/overlay_trampolines.o $(BUILD_DIR)/overlay-plan/overlay_metadata.o
GAME_OBJECTS += $(OVERLAY_OBJECTS)
endif
OBJECTS := $(RUNTIME_OBJECTS) $(RUNNER_OBJECTS) $(GAME_OBJECTS) $(VU_GENERATED_OBJECTS) $(IOP_GENERATED_OBJECTS)

INCLUDES := -I$(ROOT)/third_party/ps2-native-recomp/runtime/include \
	-I$(ROOT)/third_party/ps2-native-recomp/runtime/src \
	-I$(ROOT)/third_party/ps2-native-recomp/recomp \
	-I$(ROOT)/wii-input/include \
	-I$(ROOT)/wii-runner/include
WII_CXXFLAGS := -Os -std=gnu++20 -DPS2WII_STATIC_ONLY -DPS2WII_WII=1 $(if $(filter 1,$(STRICT_AOT)),-DPS2WII_STRICT_AOT=1,) $(if $(filter 1,$(CODE_OVERLAYS)),-DPS2WII_CODE_OVERLAYS=1,) $(if $(filter 1,$(BOOT_DIAGNOSTICS)),-DPS2WII_BOOT_DIAGNOSTICS=1,) $(if $(strip $(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)),-DPS2WII_DIAGNOSTIC_COUNTER_ADDRESS=$(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS),) -ffunction-sections -fdata-sections $(INCLUDES) -I$(DEVKITPRO)/libogc/include
WII_LIBS := -lfat -lwiiuse -lbte -laesnd -logc -lm
export STRICT_AOT CODE_OVERLAYS BOOT_DIAGNOSTICS PS2WII_GAME_OBJECTS PS2WII_GENERATED PS2WII_OVERLAY_PLAN PS2WII_VU_GENERATED PS2WII_IOP_GENERATED DEVKITPRO DEVKITPPC CXX MACHDEP WII_CXXFLAGS

CONFIG_STAMP := $(BUILD_DIR)/.ps2wii-build-config
.PHONY: FORCE_BUILD_CONFIG
FORCE_BUILD_CONFIG:

$(CONFIG_STAMP): FORCE_BUILD_CONFIG
	@mkdir -p $(dir $@)
	$(PYTHON) $(ROOT)/wii-runner/write_build_config.py "$@"

$(RUNTIME_OBJECTS) $(RUNNER_OBJECTS) $(VU_GENERATED_OBJECTS) $(IOP_GENERATED_OBJECTS): $(CONFIG_STAMP)
$(TARGET).elf: $(CONFIG_STAMP)

.PHONY: all
all: $(TARGET).dol

$(BUILD_DIR)/%.o: $(ROOT)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) $(WII_CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(ROOT)/%.c
	@mkdir -p $(dir $@)
	$(DEVKITPPC)/bin/powerpc-eabi-gcc $(MACHDEP) -O2 -ffunction-sections -I$(DEVKITPRO)/libogc/include -c $< -o $@

$(BUILD_DIR)/%.o: $(ROOT)/%.S
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) -x assembler-with-cpp -c $< -o $@

$(BUILD_DIR)/third_party/ps2-native-recomp/runtime/src/system.o: $(RUNTIME)/src/quick_keys.inc
$(BUILD_DIR)/third_party/ps2-native-recomp/runtime/src/system.o $(BUILD_DIR)/third_party/ps2-native-recomp/runtime/src/disc.o $(BUILD_DIR)/wii-runner/overlay_runtime.o: $(ROOT)/wii-runner/include/ps2wii/activity.hpp
$(BUILD_DIR)/third_party/ps2-native-recomp/runtime/src/kernel.o $(BUILD_DIR)/third_party/ps2-native-recomp/runtime/src/system.o: $(RUNTIME)/src/kernel.hpp
$(RUNTIME_OBJECTS): $(RUNTIME)/include/ps2/pace.hpp
$(BUILD_DIR)/wii-runner/vector_probe.o: $(RUNTIME)/include/ps2/vu.hpp
$(BUILD_DIR)/wii-runner/main.o: $(ROOT)/wii-runner/include/ps2wii/trace_history.hpp
$(BUILD_DIR)/wii-runner/main.o: $(ROOT)/wii-runner/include/ps2wii/vu_recording.hpp
$(BUILD_DIR)/wii-runner/main.o: $(ROOT)/wii-input/include/ps2wii/controls.hpp
$(BUILD_DIR)/wii-runner/main.o $(BUILD_DIR)/wii-runner/sound.o: $(ROOT)/wii-runner/include/ps2wii/sound.hpp $(ROOT)/wii-runner/include/ps2wii/sound_ring.hpp
$(BUILD_DIR)/wii-runner/main.o $(BUILD_DIR)/wii-input/src/input.o: $(ROOT)/wii-input/include/ps2wii/input.hpp

$(BUILD_DIR)/vu-generated/%.o: $(PS2WII_VU_GENERATED)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) $(WII_CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/iop-generated/%.o: $(PS2WII_IOP_GENERATED)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) $(WII_CXXFLAGS) -c $< -o $@

ifeq ($(CODE_OVERLAYS),1)
$(BUILD_DIR)/wii-runner/overlay_runtime.o: $(ROOT)/wii-runner/include/ps2wii/overlay_profile.hpp $(BUILD_DIR)/.overlay-config
ifeq ($(PS2WII_REUSE_PROFILE),0)
$(BUILD_DIR)/wii-runner/overlay_runtime.o: private WII_CXXFLAGS += -DPS2WII_NO_REUSE_PROFILE
endif
$(BUILD_DIR)/wii-runner/overlay_runtime.o: $(ROOT)/wii-runner/include/ps2wii/overlay_lookup.hpp
$(BUILD_DIR)/wii-runner/overlay_runtime.o $(BUILD_DIR)/wii-runner/main.o: $(ROOT)/wii-runner/include/ps2wii/overlay_dispatch.hpp $(ROOT)/wii-runner/include/ps2wii/overlay_config.hpp
$(BUILD_DIR)/overlay-plan/overlay_trampolines.o: $(PS2WII_OVERLAY_PLAN)/overlay_trampolines.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) $(WII_CXXFLAGS) -I$(PS2WII_GENERATED) -c $< -o $@

$(BUILD_DIR)/overlay-plan/overlay_metadata.o: $(PS2WII_OVERLAY_PLAN)/overlay_metadata.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) $(WII_CXXFLAGS) -I$(PS2WII_GENERATED) -c $< -o $@

$(OVERLAY_KEEP_FILE): $(ROOT)/ps2wii.py $(wildcard $(PS2WII_GAME_OBJECTS)/*.o)
	@mkdir -p $(dir $@)
	$(PYTHON) $(ROOT)/ps2wii.py overlay-imports $(PS2WII_GAME_OBJECTS) --output $@

$(TARGET).elf: $(OVERLAY_KEEP_FILE) $(ROOT)/wii-runner/Makefile
endif

$(RUNTIME_OBJECTS) $(RUNNER_OBJECTS) $(IOP_GENERATED_OBJECTS): $(ROOT)/wii-runner/include/ps2wii/thread_local.hpp $(RUNTIME)/include/ps2/memory.hpp $(RUNTIME)/include/ps2/cpu.hpp $(RUNTIME)/src/iop/iop.hpp $(RUNTIME)/src/iop/kernel.hpp

OBJECTS_RESPONSE := $(BUILD_DIR)/objects.rsp
$(OBJECTS_RESPONSE): $(OBJECTS)
	@mkdir -p $(dir $@)
	@$(file >$@,$(foreach object,$(OBJECTS),"$(object)"))

$(TARGET).elf: $(OBJECTS_RESPONSE)
	@mkdir -p $(dir $@)
	$(CXX) $(MACHDEP) @$(OBJECTS_RESPONSE) $(if $(filter 1,$(CODE_OVERLAYS)),@$(OVERLAY_KEEP_FILE),) -Wl,--gc-sections -Wl,--wrap=dvmDiscCacheCreate -Wl,-Map,$(TARGET).map -L$(LIBOGC_LIB) $(WII_LIBS) -o $@

$(TARGET).dol: $(ROOT)/wii-runner/package_dol.py

$(TARGET).dol: $(TARGET).elf
	$(PYTHON) $(ROOT)/wii-runner/package_dol.py $< $@

ifeq ($(CODE_OVERLAYS),1)
$(BUILD_DIR)/.overlay-config: FORCE_BUILD_CONFIG
	@mkdir -p $(dir $@)
	$(PYTHON) $(ROOT)/wii-runner/write_build_config.py "$@" --overlays

$(OVERLAY_PACKAGE)/build-report.json: $(TARGET).elf $(ROOT)/ps2wii.py $(PS2WII_OVERLAY_PLAN)/overlay-plan.json $(BUILD_DIR)/.overlay-config $(PS2WII_OVERLAY_PROFILES)
	$(PYTHON) $(ROOT)/ps2wii.py build-overlays $(PS2WII_OVERLAY_PLAN)/overlay-plan.json $(PS2WII_GAME_OBJECTS) --resident-elf $(TARGET).elf --linker $(DEVKITPPC)/bin/powerpc-eabi-ld$(EXE) --objcopy $(DEVKITPPC)/bin/powerpc-eabi-objcopy$(EXE) --slot-base $(PS2WII_OVERLAY_SLOT_BASE) --slot-bytes $(PS2WII_OVERLAY_SLOT_BYTES) $(foreach profile,$(PS2WII_OVERLAY_PROFILES),--profile $(profile)) --output $(OVERLAY_PACKAGE)

all: $(OVERLAY_PACKAGE)/build-report.json
endif
