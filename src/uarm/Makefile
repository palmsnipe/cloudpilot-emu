-include ../Makefile.local

CFLAGS_COMMON := \
	-Wextra -Wall -Wno-unused-parameter -Wno-unknown-pragmas \
	-Wno-visibility -Wno-constant-conversion -Wno-constant-logical-operand -Wno-array-bounds \
	-D_FILE_OFFSET_BITS=64

CFLAGS_EMCC_EXTRA = -g

LDFLAGS_TEST_EXTRA ?= -lgtest_main

LDFLAGS_EMCC = $(EMCC_OPT) -Wno-version-check -Wl,-u,fileno -g \
	--post-js $(WEBIDL_BINDING_JS) \
	-s EXIT_RUNTIME=0 \
	-s MODULARIZE=1 \
	-s ENVIRONMENT="web,worker" \
	-s EXPORT_NAME=createModule \
	-s ALLOW_MEMORY_GROWTH=1 \
	-s INITIAL_MEMORY=33554432 \
	-s WASM_BIGINT=1 \
	-s ALLOW_TABLE_GROWTH=1 \
	-s FILESYSTEM=0 \
	-s BINARYEN_IGNORE_IMPLICIT_TRAPS=1 \
	-s EXPORTED_RUNTIME_METHODS=["wasmTable","callMain","HEAPU8","HEAPU32"]

WEBIDL_BINDING_SRC = $(WEBIDL_BINDING_DIR)/uarm.idl ../common/web/session_file5.idl

INCLUDE = -I./uarm -I. -I../common -I../common/zip -I../argparse

STD_C ?= -std=gnu11

WASMOPT ?= $(if $(strip $(BINARYEN_ROOT)),$(BINARYEN_ROOT)/bin/wasm-opt,$${EMSDK}/upstream/bin/wasm-opt)
WASM_FEATURE_FLAGS = --enable-bulk-memory --enable-bulk-memory-opt --enable-sign-ext --enable-nontrapping-float-to-int
WASMOPT_FLAGS = $(WASM_FEATURE_FLAGS) --inlining-optimizing \
	-fimfs 1000 -ifwl -pii 1000  -aimfs 10 -tnh -lmu -O4

WASMSTRIP ?= wasm-strip
YARN ?= yarn
JUMP_TABLE_DIR = ./tools/build-jump-table
JUMP_TABLE_RUNNER = $(JUMP_TABLE_DIR)/node_modules/.bin/tsx

SOURCE_C = 								\
	cputil.c							\
	uarm/uae/cpudefs.c 					\
	uarm/uae/cpuemu.c 					\
	uarm/uae/cpustbl.c 					\
	uarm/uae/readcpu.c 					\
	uarm/uae/newcpu.c

SOURCE_CXX =		 					\
	uarm/SoC.cpp \
	uarm/soc_PXA.cpp \
	uarm/soc_pv.cpp \
	uarm/pv_ic.cpp \
	uarm/pv_timer.cpp \
	uarm/pv_uart.cpp \
	uarm/pv_hypercall_interface.cpp \
	uarm/pv_display.cpp \
	uarm/pv_keys.cpp \
	uarm/pv_rtc.cpp \
	uarm/pv_audio.cpp \
	uarm/pv_touch.cpp \
	uarm/pv_sysctl.cpp \
	uarm/pv_storage.cpp \
	uarm/device_configuration.cpp \
	uarm/patch68k.cpp \
	uarm/peephole.cpp \
	uarm/pace_patch.cpp \
	uarm/app_launcher.cpp \
	uarm/timeutil.cpp \
	uarm/keys.cpp \
	uarm/gdbstub.cpp \
	uarm/ROM.cpp \
	uarm/RAM.cpp \
	uarm/memory_buffer.cpp \
	uarm/mem.cpp \
	uarm/syscall.cpp \
	uarm/sdcard.cpp \
	uarm/patches.cpp \
	uarm/palm_wave.cpp \
	uarm/netlib.cpp \
	uarm/netlib_backend.cpp \
	uarm/netlib_native.cpp \
	MainLoop.cpp						\
	uarm/patch_dispatch.cpp				\
	uarm/icache.cpp						\
	uarm/CPU.cpp						\
	uarm/pace.cpp 						\
	uarm/MMU.cpp						\
	uarm/MPU.cpp						\
	uarm/pxa270_WMMX.cpp				\
	uarm/pxa270_KPC.cpp					\
	uarm/pxa270_IMC.cpp					\
	uarm/pxa270_UDC.cpp					\
	uarm/pxa_TIMR.cpp 					\
	uarm/pxa_IC.cpp						\
	uarm/pxa_LCD.cpp					\
	uarm/pxa_DMA.cpp					\
	uarm/pxa_UART.cpp 					\
	uarm/pxa_SSP.cpp					\
	uarm/pxa_GPIO.cpp 					\
	uarm/pxa_AC97.cpp 					\
	uarm/pxa_I2S.cpp					\
	uarm/pxa_I2C.cpp					\
	uarm/pxa_MemCtrl.cpp				\
	uarm/pxa_PwrClk.cpp 				\
	uarm/pxa_PWM.cpp					\
	uarm/pxa_MMC.cpp					\
	uarm/pxa_RTC.cpp					\
	uarm/pxa270_CIF.cpp				\
	uarm/pxa255_DSP.cpp					\
	uarm/pxa255_UDC.cpp					\
	uarm/ac97dev_WM9712L.cpp			\
	uarm/nand.cpp 						\
	uarm/mmiodev_DirectNAND.cpp			\
	uarm/uartdev_bcm2035.cpp			\
	uarm/vSD.cpp						\
	uarm/devicePalmTungstenE2.cpp 		\
	uarm/cp15mmu.cpp 					\
	uarm/cp15mpu.cpp 					\
	uarm/memcpy.cpp						\
	uarm/syscall_dispatch.cpp			\
	uarm/db_installer.cpp				\
	uarm/audio_queue.cpp				\
	uarm/db_list.cpp					\
	uarm/db_backup.cpp					\
	uarm/system_state.cpp

SOURCE_C_NATIVE = $(SOURCE_C)
SOURCE_CXX_NATIVE =						\
	$(SOURCE_CXX)						\
	native/Silkscreen.cpp				\
	native/SdlRenderer.cpp				\
	native/SdlEventHandler.cpp			\
	native/SdlAudioDriver.cpp			\
	native/SdlMicDriver.cpp				\
	native/HostCamera.cpp				\
	native/Commands.cpp					\
	native/main.cpp

SOURCE_C_EMCC = $(SOURCE_C)
SOURCE_CXX_EMCC = 						\
	$(SOURCE_CXX)						\
	web/main.cpp						\
	web/uarm.cpp						\
	web/bridge.cpp

SOURCE_C_TEST = $(SOURCE_C)

SOURCE_CXX_TEST =						\
	$(SOURCE_CXX)						\
	web/uarm.cpp \
	test/scheduler.cpp 					\
	test/pxa270_mmu.cpp 				\
	test/pxa270_dma.cpp 				\
	test/pxa270_cpu.cpp 				\
	test/pxa270_state.cpp 				\
	test/pxa270_soc.cpp 				\
	test/queue.cpp						\
	test/vsd.cpp \
	test/palm_pxa_touch.cpp \
	test/rom_info5.cpp \
	test/web_uarm.cpp \
	test/palm_wave.cpp \
	test/palm_system_sound.cpp \
	test/pen_queue.cpp

OBJECTS_EXTRA_NATIVE = ../common/libcommon.a
OBJECTS_EXTRA_TEST = ../common/libcommon.a
OBJECTS_EXTRA_EMCC = ../common/libcommon-wasm.a

BINARY_NATIVE = cp-uarm$(EXE_SUFFIX)
BINARY_EMCC = uarm_web.wasm
BINARY_TEST = test/test

PROCESSED_BINARY_WASM = uarm_web_processed.wasm
OPTIMIZED_BINARY_WASM = uarm_web_optimized.wasm

GARBAGE_EXTRA = 						\
	$(PROCESSED_BINARY_WASM)			\
	$(PROCESSED_BINARY_WASM).s			\
	$(OPTIMIZED_BINARY_WASM)

include ../Makefile.common

ifeq ($(shell uname -s),Darwin)
LDFLAGS_NATIVE_EXTRA += -framework AVFoundation -framework CoreMedia -framework CoreVideo \
	-framework Foundation -Wl,-sectcreate,__TEXT,__info_plist,native/Info.plist

$(BUILDDIR_NATIVE)/native/HostCamera.o: native/HostCamera.cpp
	$(MKDIR_NATIVE) && $(CXX_NATIVE) -MT $@ -MMD -MP \
		-MF $(DEPDIR_NATIVE)/native/HostCamera.d $(STD_CXX) $(CXXFLAGS_COMMON) \
		$(CXXFLAGS_NATIVE) $(CXXFLAGS_NATIVE_EXTRA) $(INCLUDE) $(INCLUDE_EXTRA) \
		-fobjc-arc -x objective-c++ -c -o $@ $<
endif

bin: $(BINARY_NATIVE)

test: $(BINARY_TEST)
	$(BINARY_TEST)

emscripten: $(OPTIMIZED_BINARY_WASM)

$(PROCESSED_BINARY_WASM): $(BINARY_EMCC) $(JUMP_TABLE_DIR)/main.ts $(JUMP_TABLE_DIR)/dispatcher.ts \
	$(JUMP_TABLE_DIR)/remap.ts $(JUMP_TABLE_DIR)/package.json $(JUMP_TABLE_DIR)/yarn.lock
	if test -z "$(DEVELOP)"; then \
		if command -v "$(YARN)" >/dev/null 2>&1; then $(YARN) --cwd "$(JUMP_TABLE_DIR)" install --frozen-lockfile || exit 1; \
		elif test ! -x "$(JUMP_TABLE_RUNNER)"; then echo "Install Yarn to set up the jump-table dependencies" >&2; exit 1; fi; \
		"$(JUMP_TABLE_RUNNER)" "$(JUMP_TABLE_DIR)/main.ts" "$$(pwd)/$<" "$$(pwd)/$@"; \
	else cp $< $@; fi

$(OPTIMIZED_BINARY_WASM): $(PROCESSED_BINARY_WASM)
	if test -n "$(DEVELOP)"; then cp $^ $@; else "$(WASMOPT)" $(WASMOPT_FLAGS) -o $@ $^; fi
	if test -z "$(DEVELOP)"; then \
		if command -v "$(WASMSTRIP)" >/dev/null 2>&1; then "$(WASMSTRIP)" $@; \
		else "$(WASMOPT)" $(WASM_FEATURE_FLAGS) --strip-debug --strip-dwarf --strip-producers -o $@ $@; fi; \
	fi

.DELETE_ON_ERROR:

.PHONY: bin emscripten clean test
