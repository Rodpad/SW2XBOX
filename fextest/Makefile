# On-console FEXCore test (flat vs software page table). Run tools/setup_third_party.sh and tools/build-fexcore.sh first.
.SUFFIXES:
TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libounce/switch2_rules
APP_TITLE := SW2XBOX FEX test
APP_AUTHOR := Rodpad
APP_VERSION := 0.1.0
TARGET := sw2xbox-fextest
BUILD := build
ROOT := $(realpath $(dir $(firstword $(MAKEFILE_LIST)))..)
FEX := $(ROOT)/third_party/fex
FEXB := $(ROOT)/build-fexcore
ARCH := $(SWITCH2_CPU) -mtp=soft -fPIE
CFLAGS := -g -Wall -O2 -ffunction-sections $(ARCH) $(INCLUDE) -D__SWITCH__
CXXFLAGS := $(CFLAGS) -std=gnu++20 -fno-exceptions -Wno-changes-meaning
ASFLAGS := -g $(ARCH)
LDFLAGS = -specs=$(DEVKITPRO)/libounce/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
FEXLIBS := $(FEXB)/FEXCore/Source/libFEXCore.a $(FEXB)/FEXCore/Source/libFEXCore_Base.a \
	$(FEXB)/FEXCore/Source/libJemallocLibs.a $(FEXB)/External/rpmalloc/librpmalloc.a \
	$(FEXB)/External/fmt/libfmt.a $(FEXB)/External/xxhash/cmake_unofficial/libxxhash.a \
	$(FEXB)/External/cephes/libcephes_128bit.a $(FEXB)/External/SoftFloat-3e/libsoftfloat_3e.a
LIBS := -Wl,--start-group $(FEXLIBS) -Wl,--end-group -lkaihen -lnx
LIBDIRS := $(PORTLIBS) $(LIBNX)
ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT := $(CURDIR)/$(TARGET)
export VPATH := $(CURDIR)/source
export DEPSDIR := $(CURDIR)/$(BUILD)
export LD := $(CXX)
export OFILES := main.o
export INCLUDE := $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(FEX)/FEXCore/include -I$(FEXB)/include \
	-I$(FEX)/External/fmt/include -I$(FEX)/External/unordered_dense/include -I$(FEX)/FEXHeaderUtils
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
.PHONY: $(BUILD) all clean
all: $(BUILD)
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
clean:
	@rm -rf $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf
else
DEPENDS := $(OFILES:.o=.d)
all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp
$(OUTPUT).elf: $(OFILES)
-include $(DEPENDS)
endif
