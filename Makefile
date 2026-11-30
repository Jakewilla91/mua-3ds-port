# 3DS build. Requires devkitPro (devkitARM), libctru, citro3d.
# Standard devkitPro 3DS template, trimmed. Run `make` with DEVKITARM set.

.SUFFIXES:

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET      := mua3ds
BUILD       := build-3ds
SOURCES     := src src/game src/platform/n3ds src/platform/common
INCLUDES    := include
ROMFS       := assets_out

APP_TITLE       := MUA 3DS (dev)
APP_DESCRIPTION := Port skeleton
APP_AUTHOR      := Your Team

ARCH   := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS := -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) \
          $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) -I$(DEVKITPRO)/libctru/include \
          -I$(DEVKITPRO)/portlibs/3ds/include -D__3DS__
LDFLAGS = -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
LIBS    := -lcitro3d -lctru -lm
LIBDIRS := $(CTRULIB) $(PORTLIBS)

# See the devkitPro 3ds-examples templates for the full pattern rules
# (smdh/3dsx/romfs generation). Copy those in once the toolchain is installed.
# .cia packaging: makerom + bannertool, driven from a small script once the
# .3dsx runs. Left out here on purpose.
