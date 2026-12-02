# 3DS build: .3dsx via devkitARM + libctru + citro3d.
# Needs the devkitPro 3ds-dev package (picasso, bin2s, smdhtool, 3dsxtool).
# The devkitpro/devkitarm Docker image has them. Run `make`; `make clean` wipes build-3ds/.
#
# Flat on purpose (one directory, no recursive make): the explicit tool calls below
# are easier to debug than the stock template's macros. If you later want .t3x textures
# or .cia packaging, add rules here.

.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO (the devkitpro/devkitarm image does this)")
endif
DEVKITARM ?= $(DEVKITPRO)/devkitARM

TARGET   := mua3ds
BUILD    := build-3ds
SRC_DIRS := src src/game src/net src/platform/n3ds src/platform/common
SHADERS  := shaders
ROMFS    := assets_out

APP_TITLE       := MUA 3DS (dev)
APP_DESCRIPTION := Port skeleton
APP_AUTHOR      := Your Team
APP_ICON        := $(DEVKITPRO)/libctru/default_icon.png

CC      := $(DEVKITARM)/bin/arm-none-eabi-gcc
TOOLS   := $(DEVKITPRO)/tools/bin
PICASSO := $(TOOLS)/picasso
BIN2S   := $(TOOLS)/bin2s
SMDHTOOL:= $(TOOLS)/smdhtool
DSXTOOL := $(TOOLS)/3dsxtool

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -std=gnu11 -g -Wall -Wextra -O2 -mword-relocations -ffunction-sections $(ARCH) \
           -D__3DS__ -Iinclude -I$(BUILD) -Isrc/platform/n3ds \
           -I$(DEVKITPRO)/libctru/include -I$(DEVKITPRO)/portlibs/3ds/include
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map -Wl,--gc-sections \
           -L$(DEVKITPRO)/libctru/lib -L$(DEVKITPRO)/portlibs/3ds/lib
LIBS    := -lcitro3d -lctru -lm

CFILES   := $(foreach d,$(SRC_DIRS),$(wildcard $(d)/*.c))
OBJS     := $(patsubst %.c,$(BUILD)/%.o,$(CFILES))
PICAS    := $(wildcard $(SHADERS)/*.v.pica)
# shaders/vshader.v.pica -> build-3ds/vshader.shbin -> vshader_shbin.s/.h (+ .o)
SHBINS   := $(patsubst $(SHADERS)/%.v.pica,$(BUILD)/%.shbin,$(PICAS))
SHOBJS   := $(SHBINS:.shbin=.shbin.o)
SHHDRS   := $(SHBINS:.shbin=_shbin.h)
DEPS     := $(OBJS:.o=.d)

.PHONY: all clean
all: $(BUILD)/$(TARGET).3dsx

$(BUILD)/$(TARGET).3dsx: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).smdh
	$(DSXTOOL) $< $@ --smdh=$(BUILD)/$(TARGET).smdh --romfs=$(ROMFS)

$(BUILD)/$(TARGET).smdh: Makefile
	@mkdir -p $(BUILD)
	$(SMDHTOOL) --create "$(APP_TITLE)" "$(APP_DESCRIPTION)" "$(APP_AUTHOR)" $(APP_ICON) $@

$(BUILD)/$(TARGET).elf: $(OBJS) $(SHOBJS)
	$(CC) $(LDFLAGS) $(OBJS) $(SHOBJS) $(LIBS) -o $@

# Every C object needs the generated shader headers to exist first.
$(BUILD)/%.o: %.c $(SHHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# picasso -> .shbin ; bin2s turns it into assembly + a header declaring
# vshader_shbin[], vshader_shbin_end[], vshader_shbin_size.
$(BUILD)/%.shbin: $(SHADERS)/%.v.pica
	@mkdir -p $(BUILD)
	$(PICASSO) -o $@ $<

$(BUILD)/%_shbin.h $(BUILD)/%.shbin.s: $(BUILD)/%.shbin
	$(BIN2S) -a 4 -H $(BUILD)/$*_shbin.h $< > $(BUILD)/$*.shbin.s

$(BUILD)/%.shbin.o: $(BUILD)/%.shbin.s
	$(CC) $(ARCH) -x assembler-with-cpp -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(DEPS)
