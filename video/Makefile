# SW2XBOX video: hakuX's native core with its Vulkan HLE renderer (hw/xbox/hle) on OunceVK,
# presenting to the Switch 2 screen, with SW2UI's game list, settings and in-game menu (ui/, sw2ui/).
# Run git submodule update --init sw2ui, tools/setup_third_party.sh, tools/build-fexcore.sh and
# tools/build-glslang.sh first; tools/make_ss_dev.sh for box art downloads (your ScreenScraper developer ID).
# Output: sw2xbox-video.nro (a test build: never the name of a release NRO).
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Set DEVKITPRO (export DEVKITPRO=/opt/devkitpro)")
endif
TOPDIR ?= $(CURDIR)
ROOT  := $(realpath $(CURDIR)/..)
# The OunceVK release to link ahead of the devkit's (tools/setup_third_party.sh).
OUNCEVK ?= $(ROOT)/third_party/ouncevk-20261117.1
OVERLAY_LIBPATHS := -L$(OUNCEVK)/lib
include $(DEVKITPRO)/libounce/switch2_rules

APP_TITLE   := SW2XBOX
APP_AUTHOR  := Rodpad
APP_VERSION := 0.1.2
TARGET      ?= sw2xbox-video
BUILD       := build

HAKUX := $(ROOT)/third_party/hakux
FEX   := $(ROOT)/third_party/fex
FEXB  := $(ROOT)/build-fexcore
GLS   := $(ROOT)/third_party/glslang
GLSB  := $(ROOT)/build-glslang
VOLK  := $(ROOT)/third_party/volk
VSH   := $(ROOT)/third_party/nv2a_vsh_cpu
HL    := $(ROOT)/headless
UI    := $(ROOT)/ui
SW2UI := $(ROOT)/sw2ui
N     := $(HAKUX)/native
H     := $(HAKUX)/hw/xbox/hle

HAKUX_C := \
  core/jmp.c core/vm.c core/xdvdfs.c core/xbe_load.c core/mods.c core/options.c core/cheats.c \
  core/memscan.c core/core.c core/mmio.c core/irq.c \
  dev/nv2a.c dev/ports.c dev/usb.c dev/usb_hub.c dev/xid.c dev/ohci.c dev/aci.c dev/nvnet.c \
  dev/apu/apu.c dev/apu/out.c dev/apu/state.c dev/apu/dsp/debug.c dev/apu/dsp/dsp.c dev/apu/dsp/dsp_cpu.c \
  dev/apu/dsp/dsp_dma.c dev/apu/dsp/gp_ep.c dev/apu/vp/resample.c dev/apu/vp/vp.c \
  $(patsubst $(N)/%,%,$(wildcard $(N)/kernel/*.c)) \
  hle/glue.c hle/host_native.c compat/glib/glib.c
HAKUX_CXX := cpu/cpu.cpp
HLE_C := hle.c hitch.c core/title.c core/probe.c core/xbe.c core/xbe_guest.c front/arena.c front/fe.c \
  front/ring.c mem/barrier.c mem/guestmem.c mem/pageuse.c pb/kelvin.c pb/pbdraw.c pb/pbmode.c pb/pbres.c \
  pb/pbstate.c pb/pusher.c shader/ff_gen.c shader/ffhw.c shader/glsl_compile.c shader/psh.c shader/vsh.c \
  tex/xdk_res.c tex/xg_swizzle.c uma/uma.c util/thread.c vk/back.c vk/display.c vk/swapchain.c vk/batch.c \
  vk/compat.c vk/draw.c vk/quirks.c vk/gamma.c vk/guest_ram.c vk/pcache.c vk/pipeasync.c vk/surf.c \
  vk/timeline.c vk/vkdev.c vk/zread.c
VSH_C := nv2a_vsh_disassembler.c nv2a_vsh_cpu.c nv2a_vsh_emulator.c nv2a_vsh_emulator_execution_state.c
HL_C  := compat.c log.c selftest.c main.c stubs.c mods_sw2.c
APP_C := video.c dirty.c aaudio_nx.c osd.c
UI_CXX := front.cpp uigfx_vk.cpp picture_vk.cpp
SW2UI_CXX := boxart.cpp updater.cpp stb_image.cpp

OBJS := $(addprefix $(BUILD)/native/,$(HAKUX_C:.c=.o) $(HAKUX_CXX:.cpp=.o)) \
        $(addprefix $(BUILD)/hle/,$(HLE_C:.c=.o)) $(addprefix $(BUILD)/vsh/,$(VSH_C:.c=.o)) \
        $(BUILD)/volk.o $(addprefix $(BUILD)/hl/,$(HL_C:.c=.o)) $(addprefix $(BUILD)/app/,$(APP_C:.c=.o)) \
        $(addprefix $(BUILD)/ui/,$(UI_CXX:.cpp=.o)) $(addprefix $(BUILD)/sw2ui/,$(SW2UI_CXX:.cpp=.o))

ARCH     := $(SWITCH2_CPU) -mtp=soft -fPIE
DEFS     := -D__SWITCH__ -D__SWITCH2__ -DSW2XBOX_VIDEO -DCONFIG_VULKAN=1 -DHAKUX_HLE_GPU=1 -DHAKUX_NATIVE_CORE=1 \
            -DVK_NO_PROTOTYPES -DVK_USE_PLATFORM_VI_NN
INCS     := -I$(UI)/source -I$(HL)/compat -I$(HAKUX) -I$(BUILD)/root -I$(N)/compat/glib -I$(VOLK) -I$(GLS) -I$(GLSB)/include \
            -I$(FEX)/External/xxhash -I$(OUNCEVK)/include -I$(LIBNX)/include -I$(PORTLIBS_SWITCH2)/include \
            -I$(PORTLIBS)/include
CFLAGS   := -g -O2 -Wall -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -Wno-unused-variable \
            -ffunction-sections -fdata-sections $(ARCH) $(DEFS) -DAPP_VERSION=\"$(APP_VERSION)\" $(INCS) -include sw2compat.h
CXXINCS  := -I$(FEX)/FEXCore/include -I$(FEXB)/include -I$(FEX)/External/fmt/include \
            -I$(FEX)/External/unordered_dense/include -I$(FEX)/FEXHeaderUtils -I$(FEX)/FEXCore/Source
CXXFLAGS := $(CFLAGS) $(CXXINCS) -std=gnu++20 -fno-exceptions -Wno-changes-meaning
# The front end: its own flags (no emulator compat header; the shared code's sockets are main.c's, see front.cpp).
# ui/ holds ss_dev.h, when it was made.
UIFLAGS  := -g -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-function -Wno-unused-result \
            -Wno-deprecated-enum-float-conversion -Wno-deprecated-enum-enum-conversion -std=gnu++20 -fno-exceptions -fno-rtti \
            -ffunction-sections -fdata-sections $(ARCH) $(DEFS) -DAPP_VERSION=\"$(APP_VERSION)\" \
            -DsocketInitialize=sw2_socket_initialize -I$(UI)/source -I$(UI) -I$(SW2UI)/source -I$(SW2UI)/third_party/stb \
            -I$(HAKUX) -I$(VOLK) -I$(OUNCEVK)/include -I$(LIBNX)/include \
            -I$(PORTLIBS_SWITCH2)/include -I$(PORTLIBS)/include -I$(PORTLIBS)/include/freetype2 -I$(PORTLIBS)/include/harfbuzz
UILIBS   := -L$(PORTLIBS)/lib -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lfreetype -lharfbuzz -lpng16 -lbz2 -lz
FEXLIBS  := $(FEXB)/FEXCore/Source/libFEXCore.a $(FEXB)/FEXCore/Source/libFEXCore_Base.a \
	$(FEXB)/FEXCore/Source/libJemallocLibs.a $(FEXB)/External/rpmalloc/librpmalloc.a \
	$(FEXB)/External/fmt/libfmt.a $(FEXB)/External/xxhash/cmake_unofficial/libxxhash.a \
	$(FEXB)/External/cephes/libcephes_128bit.a $(FEXB)/External/SoftFloat-3e/libsoftfloat_3e.a
GLSLIBS  := $(GLSB)/glslang/libglslang.a $(GLSB)/glslang/libglslang-default-resource-limits.a
LDFLAGS  := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map -Wl,--gc-sections \
            -Wl,--wrap=pthread_create,--wrap=pthread_cond_wait,--wrap=pthread_cond_timedwait,--wrap=usleep,--wrap=nanosleep,--wrap=pthread_mutex_lock,--wrap=sem_wait,--wrap=abort,--wrap=__assert_func,--wrap=diagAbortWithResult,--wrap=exit,--wrap=_exit,--wrap=svcBreak,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=memalign,--wrap=aligned_alloc,--wrap=posix_memalign
# OunceVK with its vk* entry points renamed ovk_vk* (volk defines every vk* as a pointer):
# the app takes ovk_vkGetInstanceProcAddr and volk loads the rest through it.
OVK      := $(BUILD)/libovk.a
LIBS     := -Wl,--start-group $(FEXLIBS) $(GLSLIBS) -Wl,--end-group $(OVK) -Wl,--start-group $(UILIBS) -Wl,--end-group -lstdc++ \
            -lkaihen -L$(PORTLIBS_SWITCH2)/lib -L$(LIBNX)/lib -lnx -lm

CC  := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
CXX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-g++

.PHONY: all clean
all: $(TARGET).nro

# hakuX includes nv2a_vsh_cpu as subprojects/nv2a_vsh_cpu/src/... (its NC_DEPS/root)
$(BUILD)/root/subprojects/nv2a_vsh_cpu:
	@mkdir -p $(dir $@)
	@ln -sfn $(VSH) $@

$(OBJS): | $(BUILD)/root/subprojects/nv2a_vsh_cpu

$(BUILD)/native/%.o: $(N)/%.c
	@mkdir -p $(dir $@)
	@echo CC $*.c
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/native/%.o: $(N)/%.cpp
	@mkdir -p $(dir $@)
	@echo CXX $*.cpp
	@$(CXX) -MMD -MP $(CXXFLAGS) -c $< -o $@
$(BUILD)/hle/%.o: $(H)/%.c
	@mkdir -p $(dir $@)
	@echo CC hle/$*.c
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/vsh/%.o: $(VSH)/src/%.c
	@mkdir -p $(dir $@)
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/volk.o: $(VOLK)/volk.c
	@mkdir -p $(dir $@)
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/hl/%.o: $(HL)/source/%.c
	@mkdir -p $(dir $@)
	@echo CC headless/$*.c
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@
$(BUILD)/app/%.o: source/%.c
	@mkdir -p $(dir $@)
	@echo CC app/$*.c
	@$(CC) -MMD -MP -std=gnu11 $(CFLAGS) -c $< -o $@

$(BUILD)/ui/%.o: $(UI)/source/%.cpp
	@mkdir -p $(dir $@)
	@echo CXX ui/$*.cpp
	@$(CXX) -MMD -MP $(UIFLAGS) -c $< -o $@
$(BUILD)/ui/front.o $(BUILD)/hl/main.o: Makefile
$(BUILD)/sw2ui/%.o: $(SW2UI)/source/%.cpp
	@mkdir -p $(dir $@)
	@echo CXX sw2ui/$*.cpp
	@$(CXX) -MMD -MP $(UIFLAGS) -c $< -o $@

$(OVK): $(OUNCEVK)/lib/libouncevk.a ovk-syms.sh
	@mkdir -p $(dir $@)
	@sh ovk-syms.sh $< $@

$(TARGET).elf: $(OBJS) $(OVK) $(FEXLIBS)
	@echo LD $@
	@$(CXX) $(LDFLAGS) $(OBJS) $(LIBS) -o $@

# (the title and the version are this file's)
$(TARGET).nacp: Makefile
	@nacptool --create "$(APP_TITLE)" "$(APP_AUTHOR)" "$(APP_VERSION)" $@

$(TARGET).nro: $(TARGET).elf $(TARGET).nacp $(UI)/sw2xbox.jpg $(shell find $(UI)/romfs -type f 2>/dev/null)
	@elf2nro $< $@ --nacp=$(TARGET).nacp --icon=$(UI)/sw2xbox.jpg --romfsdir=$(UI)/romfs
	@echo built $@

clean:
	rm -rf $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf

-include $(OBJS:.o=.d)
