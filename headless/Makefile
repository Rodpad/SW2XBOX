# SW2XBOX headless: hakuX's native core on Switch 2 without renderer, audio or input.
# Run tools/setup_third_party.sh and tools/build-fexcore.sh first. Output: sw2xbox-headless.nro
# (a test build: never the name of a release NRO).
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Set DEVKITPRO (export DEVKITPRO=/opt/devkitpro)")
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libounce/switch2_rules

APP_TITLE   := SW2XBOX headless
APP_AUTHOR  := Rodpad
APP_VERSION := 0.1.2
TARGET      ?= sw2xbox-headless
BUILD       := build

ROOT  := $(realpath $(CURDIR)/..)
HAKUX := $(ROOT)/third_party/hakux
FEX   := $(ROOT)/third_party/fex
FEXB  := $(ROOT)/build-fexcore
N     := $(HAKUX)/native

HAKUX_C := \
  core/jmp.c core/vm.c core/xdvdfs.c core/xbe_load.c core/mods.c core/options.c core/cheats.c \
  core/memscan.c core/core.c core/mmio.c core/irq.c \
  dev/nv2a.c dev/ports.c dev/usb.c dev/usb_hub.c dev/xid.c dev/ohci.c dev/aci.c dev/nvnet.c \
  dev/apu/apu.c dev/apu/out.c dev/apu/state.c dev/apu/dsp/debug.c dev/apu/dsp/dsp.c dev/apu/dsp/dsp_cpu.c \
  dev/apu/dsp/dsp_dma.c dev/apu/dsp/gp_ep.c dev/apu/vp/resample.c dev/apu/vp/vp.c \
  $(patsubst $(N)/%,%,$(wildcard $(N)/kernel/*.c))
HAKUX_CXX := cpu/cpu.cpp
APP_C := main.c stubs.c compat.c log.c selftest.c

OBJS := $(addprefix $(BUILD)/native/,$(HAKUX_C:.c=.o) $(HAKUX_CXX:.cpp=.o)) \
        $(BUILD)/hw/xbe.o $(addprefix $(BUILD)/app/,$(APP_C:.c=.o))

ARCH     := $(SWITCH2_CPU) -mtp=soft -fPIE
DEFS     := -D__SWITCH__ -D__SWITCH2__ -DHAKUX_HEADLESS -DHLE_HOST_TEST
INCS     := -I$(CURDIR)/compat -I$(HAKUX) -I$(FEX)/External/xxhash -I$(LIBNX)/include -I$(PORTLIBS_SWITCH2)/include \
            -I$(PORTLIBS)/include
CFLAGS   := -g -O2 -Wall -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -Wno-unused-variable \
            -ffunction-sections -fdata-sections $(ARCH) $(DEFS) $(INCS) -include sw2compat.h
CXXINCS  := -I$(FEX)/FEXCore/include -I$(FEXB)/include -I$(FEX)/External/fmt/include \
            -I$(FEX)/External/unordered_dense/include -I$(FEX)/FEXHeaderUtils -I$(FEX)/FEXCore/Source
CXXFLAGS := $(CFLAGS) $(CXXINCS) -std=gnu++20 -fno-exceptions -Wno-changes-meaning
FEXLIBS  := $(FEXB)/FEXCore/Source/libFEXCore.a $(FEXB)/FEXCore/Source/libFEXCore_Base.a \
	$(FEXB)/FEXCore/Source/libJemallocLibs.a $(FEXB)/External/rpmalloc/librpmalloc.a \
	$(FEXB)/External/fmt/libfmt.a $(FEXB)/External/xxhash/cmake_unofficial/libxxhash.a \
	$(FEXB)/External/cephes/libcephes_128bit.a $(FEXB)/External/SoftFloat-3e/libsoftfloat_3e.a
LDFLAGS  := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map -Wl,--gc-sections \
            -Wl,--wrap=pthread_create,--wrap=pthread_cond_wait,--wrap=pthread_cond_timedwait,--wrap=usleep,--wrap=nanosleep,--wrap=pthread_mutex_lock,--wrap=sem_wait
LIBS     := -Wl,--start-group $(FEXLIBS) -Wl,--end-group -lkaihen -L$(PORTLIBS_SWITCH2)/lib -L$(LIBNX)/lib -lnx -lm

CC  := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
CXX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-g++

.PHONY: all clean
all: $(TARGET).nro

$(BUILD)/native/%.o: $(N)/%.c
	@mkdir -p $(dir $@)
	@echo CC $*.c
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/native/%.o: $(N)/%.cpp
	@mkdir -p $(dir $@)
	@echo CXX $*.cpp
	@$(CXX) -MMD -MP $(CXXFLAGS) -c $< -o $@
$(BUILD)/hw/xbe.o: $(HAKUX)/hw/xbox/hle/core/xbe.c
	@mkdir -p $(dir $@)
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/app/%.o: source/%.c
	@mkdir -p $(dir $@)
	@echo CC app/$*.c
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	@echo LD $@
	@$(CXX) $(LDFLAGS) $(OBJS) $(LIBS) -o $@

$(TARGET).nacp:
	@nacptool --create "$(APP_TITLE)" "$(APP_AUTHOR)" "$(APP_VERSION)" $@

$(TARGET).nro: $(TARGET).elf $(TARGET).nacp
	@elf2nro $< $@ --nacp=$(TARGET).nacp
	@echo built $@

clean:
	rm -rf $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf

-include $(OBJS:.o=.d)
