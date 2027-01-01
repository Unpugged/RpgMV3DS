#---------------------------------------------------------------------------------
# RpgMV3DS runtime. Based on the devkitPro 3DS application template.
#
#   make            -> rpgmv3ds.3dsx (+ .elf for makerom)
#   make clean
#
# QuickJS-ng is compiled from third_party/quickjs (a git submodule) into the runtime.
# The runtime's own JavaScript (source/js/*.js) is linked in as data.
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET		:=	rpgmv3ds
BUILD		:=	build
# What both engines share: the PugRpgRuntime repo, next to this one in RpgPug. Its source/*.c and data/* are built like our own.
PUG_DIR		?=	../../PugRpgRuntime
ifeq ($(BUILD),$(notdir $(CURDIR)))
else ifeq ($(wildcard $(PUG_DIR)/source/heap.c),)
$(error "PugRpgRuntime is missing at $(PUG_DIR). In RpgPug: git submodule update --init --recursive (or set PUG_DIR)")
endif
SOURCES		:=	source
JSDIRS		:=	source/js
QJS_DIR		:=	third_party/quickjs
DATA		:=	data
INCLUDES	:=	source $(QJS_DIR) third_party/stb
GRAPHICS	:=	gfx
GFXBUILD	:=	$(BUILD)
ROMFS		:=	romfs

APP_TITLE		:=	RpgMV3DS
APP_DESCRIPTION	:=	RPG Maker MV runtime
APP_AUTHOR		:=	RpgMV3DS

# The parts of QuickJS-ng the runtime needs (not its command-line tools or quickjs-libc).
QJS_CFILES	:=	quickjs.c libregexp.c libunicode.c dtoa.c

#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------
ARCH	:=	-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -mno-unaligned-access

OPT		?=	-O2
QJS_OPT		?=

CFLAGS	:=	-g -Wall $(OPT) -mword-relocations \
			-ffunction-sections \
			$(ARCH)

CFLAGS	+=	$(INCLUDE) -D__3DS__
CFLAGS	+=	-DRUNTIME_GIT=\"$(if $(RUNTIME_GIT),$(RUNTIME_GIT),unknown)\"

CXXFLAGS	:= $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++11

# HEAPCHECK=1: a test build that watches the system's list of free memory (PugRpgRuntime's heapcheck.h). Delete build/ after changing it.
ifneq ($(HEAPCHECK),)
CFLAGS	+=	-DHEAPCHECK=$(HEAPCHECK)
HEAPCHECK_WRAP	:=	,--wrap=svcControlMemory
endif

ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map) -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc$(HEAPCHECK_WRAP)

LIBS	:= -lcitro2d -lcitro3d -lctru -lm

LIBDIRS	:= $(CTRULIB)

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(JSDIRS),$(CURDIR)/$(dir)) \
			$(CURDIR)/$(QJS_DIR) \
			$(foreach dir,$(GRAPHICS),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir)) \
			$(abspath $(PUG_DIR)/source) $(abspath $(PUG_DIR)/data)

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(sort $(notdir $(wildcard source/*.c $(PUG_DIR)/source/*.c)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
PICAFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.v.pica)))
SHLISTFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.shlist)))
GFXFILES	:=	$(foreach dir,$(GRAPHICS),$(notdir $(wildcard $(dir)/*.t3s)))
BINFILES	:=	$(sort $(notdir $(wildcard $(DATA)/*.* $(PUG_DIR)/data/*.*)))
JSFILES		:=	$(foreach dir,$(JSDIRS),$(notdir $(wildcard $(dir)/*.js)))

export LD	:=	$(CC)

ifeq ($(GFXBUILD),$(BUILD))
export T3XFILES :=  $(GFXFILES:.t3s=.t3x)
else
export ROMFS_T3XFILES	:=	$(patsubst %.t3s, $(GFXBUILD)/%.t3x, $(GFXFILES))
export T3XHFILES		:=	$(patsubst %.t3s, $(BUILD)/%.h, $(GFXFILES))
endif

export QJS_OFILES	:=	$(QJS_CFILES:.c=.o)
export OFILES_SOURCES 	:=	$(CFILES:.c=.o) $(SFILES:.s=.o) $(QJS_OFILES)

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES)) $(addsuffix .o,$(JSFILES)) \
			$(PICAFILES:.v.pica=.shbin.o) $(SHLISTFILES:.shlist=.shbin.o) \
			$(addsuffix .o,$(T3XFILES))

export OFILES := $(OFILES_BIN) $(OFILES_SOURCES)

export HFILES	:=	$(PICAFILES:.v.pica=_shbin.h) $(SHLISTFILES:.shlist=_shbin.h) \
			$(addsuffix .h,$(subst .,_,$(BINFILES))) \
			$(addsuffix .h,$(subst .,_,$(JSFILES))) \
			$(GFXFILES:.t3s=.h)

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) -I$(abspath $(PUG_DIR)/source) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export _3DSXDEPS	:=	$(if $(NO_SMDH),,$(OUTPUT).smdh)

ifeq ($(strip $(NO_SMDH)),)
	export _3DSXFLAGS += --smdh=$(CURDIR)/$(TARGET).smdh
endif

ifneq ($(wildcard $(ROMFS)),)
	export _3DSXFLAGS += --romfs=$(CURDIR)/$(ROMFS)
endif

.PHONY: all clean

all: $(BUILD) $(GFXBUILD) $(DEPSDIR) $(ROMFS_T3XFILES) $(T3XHFILES)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

$(BUILD):
	@mkdir -p $@

ifneq ($(GFXBUILD),$(BUILD))
$(GFXBUILD):
	@mkdir -p $@
endif

ifneq ($(DEPSDIR),$(BUILD))
$(DEPSDIR):
	@mkdir -p $@
endif

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).3dsx $(OUTPUT).smdh $(TARGET).elf $(GFXBUILD)

$(GFXBUILD)/%.t3x	$(BUILD)/%.h	:	%.t3s
	@echo $(notdir $<)
	@tex3ds -i $< -H $(BUILD)/$*.h -d $(DEPSDIR)/$*.d -o $(GFXBUILD)/$*.t3x

#---------------------------------------------------------------------------------
else
#---------------------------------------------------------------------------------

$(OUTPUT).3dsx	:	$(OUTPUT).elf $(_3DSXDEPS)

$(OFILES_SOURCES) : $(HFILES)

$(OUTPUT).elf	:	$(OFILES)

# QuickJS is third-party code: build it without our warnings.
$(QJS_OFILES)	:	CFLAGS += -w -DNDEBUG $(QJS_OPT)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

# The runtime's JavaScript, linked in as data: symbols <name>_js and <name>_js_size.
%.js.o	%_js.h :	%.js
	@echo $(notdir $<)
	@$(bin2o)

.PRECIOUS	:	%.t3x %.shbin
%.t3x.o	%_t3x.h :	%.t3x
	$(SILENTMSG) $(notdir $<)
	$(bin2o)

%.shbin.o %_shbin.h : %.shbin
	$(SILENTMSG) $(notdir $<)
	$(bin2o)

-include $(DEPSDIR)/*.d

#---------------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------------
