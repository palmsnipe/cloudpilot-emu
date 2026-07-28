SHELL := /bin/bash

ROOT := $(CURDIR)
REPO_ROOT := $(abspath $(ROOT)/../..)
TOOLCHAIN_ROOT := $(if $(PALM_TOOLCHAIN_ROOT),$(PALM_TOOLCHAIN_ROOT),$(abspath $(REPO_ROOT)/../palm-toolchain))
PREFIX := $(if $(PALM_TOOLCHAIN_PREFIX),$(PALM_TOOLCHAIN_PREFIX),$(TOOLCHAIN_ROOT)/.toolchain/prefix)
SDK := $(PREFIX)/palmdev/sdk/include
CC := $(PREFIX)/bin/m68k-none-elf-gcc
OBJCOPY := $(PREFIX)/bin/m68k-none-elf-objcopy
SIZE := $(PREFIX)/bin/m68k-none-elf-size
PILRC := $(PREFIX)/bin/pilrc
BUILD_PRC := $(PREFIX)/bin/build-prc
ARM_CC := $(PREFIX)/bin/arm-none-eabi-gcc
ARM_OBJCOPY := $(PREFIX)/bin/arm-none-eabi-objcopy
ARM_OBJDUMP := $(PREFIX)/bin/arm-none-eabi-objdump
ARM_READELF := $(PREFIX)/bin/arm-none-eabi-readelf

APP_NAME := BLX LR Test
APP_ID := BlxLrTest
APP_CREATOR := BLxT
APP_TYPE := appl
BUILD_DIR := $(ROOT)/build
ELF := $(BUILD_DIR)/code0001.68k.elf
CODE := $(BUILD_DIR)/code0001.bin
BASE_RO := $(BUILD_DIR)/$(APP_ID)-base.ro
PRC := $(BUILD_DIR)/$(APP_ID).prc
ARMLET_OBJECT := $(BUILD_DIR)/armlet.o
ARMLET_CODE := $(BUILD_DIR)/armc0001.bin
ARMLET_PAD := $(BUILD_DIR)/PadR0001.bin
OBJECTS := $(BUILD_DIR)/main.o $(BUILD_DIR)/startup.o
DEPS := $(OBJECTS:.o=.d)

SDK_INCLUDES := -isystem$(SDK) -isystem$(SDK)/Core \
	-isystem$(SDK)/Core/Hardware -isystem$(SDK)/Core/System \
	-isystem$(SDK)/Core/UI -isystem$(SDK)/Dynamic \
	-isystem$(SDK)/Libraries
ABI_FLAGS := -Wno-multichar -m68000 -mno-align-int -mpcrel -fpic \
	-fshort-enums -mshort
CFLAGS := $(ABI_FLAGS) -std=gnu17 -Os -Wall -Wextra -Werror \
	-Wno-old-style-declaration -MMD -MP -ffunction-sections -fdata-sections \
	-I$(ROOT)/resources $(SDK_INCLUDES)
LDFLAGS := $(ABI_FLAGS) -Os -nostartfiles -Wl,--gc-sections \
	-Wl,-T,$(ROOT)/linker.lkr -Wl,-Map,$(BUILD_DIR)/$(APP_ID).map

.PHONY: all test clean

all: $(PRC)

$(BUILD_DIR):
	@mkdir -p $@

$(BUILD_DIR)/%.o: src/%.c resources/resource.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(ELF): $(OBJECTS) linker.lkr
	$(CC) -o $@.stage1 $(LDFLAGS) -Wl,--emit-relocs $(OBJECTS)
	node $(TOOLCHAIN_ROOT)/tools/generate-m68k-relocs.mjs \
		$@.stage1 $(BUILD_DIR)/reloc_offsets.s $(PREFIX)/bin/m68k-none-elf-readelf
	$(CC) $(ABI_FLAGS) -c $(BUILD_DIR)/reloc_offsets.s -o $(BUILD_DIR)/reloc_offsets.o
	$(CC) -o $@ $(LDFLAGS) -Wl,--emit-relocs $(OBJECTS) $(BUILD_DIR)/reloc_offsets.o
	rm -f $@.stage1

$(CODE): $(ELF)
	$(OBJCOPY) -O binary $< $@ -j .vec -j .text

$(ARMLET_OBJECT): arm/armlet.S | $(BUILD_DIR)
	$(ARM_CC) -mcpu=arm926ej-s -marm -c $< -o $@
	@test "$$($(ARM_READELF) -r $@ | grep -c ' R_ARM_')" -eq 0

$(ARMLET_CODE): $(ARMLET_OBJECT)
	$(ARM_OBJCOPY) -O binary -j .text.armlet $< $@

$(BASE_RO): $(CODE) resources/app.rcp resources/resource.h
	cd $(BUILD_DIR) && $(PILRC) -ro -o $@ -creator $(APP_CREATOR) \
		-type $(APP_TYPE) -name '$(APP_NAME)' -I $(ROOT)/resources \
		$(ROOT)/resources/app.rcp

$(ARMLET_PAD): $(BASE_RO) tools/generate-pad.mjs
	node tools/generate-pad.mjs $(BASE_RO) $@

$(PRC): $(BASE_RO) $(ARMLET_PAD) $(ARMLET_CODE)
	$(BUILD_PRC) --no-check -o $@ -n '$(APP_NAME)' -c $(APP_CREATOR) \
		-t $(APP_TYPE) $(BASE_RO) $(ARMLET_PAD) $(ARMLET_CODE)
	$(SIZE) $(ELF)
	@echo "Built $@"

test: $(PRC)
	node tools/validate-test-prc.mjs $(PRC)
	$(ARM_OBJDUMP) -d $(ARMLET_OBJECT)

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
