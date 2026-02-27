#---------------------------------------------------------------------------------
# libext2 — EXT2/3/4 read/write filesystem driver for libogc2
# Drop this directory into the libogc2 tree alongside libiso9660/
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment.")
endif
ifeq ($(strip $(DEVKITPPC)),)
$(error "Please set DEVKITPPC in your environment.")
endif

include $(DEVKITPPC)/base_rules

#---------------------------------------------------------------------------------
# Platform must be set by the parent Makefile (cube or wii)
#---------------------------------------------------------------------------------
ifeq ($(strip $(PLATFORM)),)
$(error "PLATFORM not set. Build via the top-level libogc2 Makefile.")
endif

export LIBDIR  ?= $(BASEDIR)/lib/$(PLATFORM)
export DEPSDIR ?= $(BASEDIR)/deps/$(PLATFORM)
export INCDIR  ?= $(BASEDIR)/include

LIBNAME := libext2

#---------------------------------------------------------------------------------
# Source files
#---------------------------------------------------------------------------------

# Our new files
DRIVER_SRC := disc_io_manager.c \
              libext2_devoptab.c

# Selected files from e2fsprogs lib/ext2fs/
EXT2FS_SRC := ext2fs/alloc.c \
              ext2fs/alloc_sb.c \
              ext2fs/alloc_tables.c \
              ext2fs/bitmaps.c \
              ext2fs/block.c \
              ext2fs/bmap.c \
              ext2fs/check_desc.c \
              ext2fs/closefs.c \
              ext2fs/crc16.c \
              ext2fs/crc32c.c \
              ext2fs/csum.c \
              ext2fs/dir_iterate.c \
              ext2fs/dirblock.c \
              ext2fs/dirhash.c \
              ext2fs/expanddir.c \
              ext2fs/i_block.c \
              ext2fs/inode.c \
              ext2fs/inode_io.c \
              ext2fs/link.c \
              ext2fs/lookup.c \
              ext2fs/mkdir.c \
              ext2fs/namei.c \
              ext2fs/newdir.c \
              ext2fs/openfs.c \
              ext2fs/punch.c \
              ext2fs/read_bb.c \
              ext2fs/rw_bitmaps.c

SRC     := $(DRIVER_SRC) $(EXT2FS_SRC)
OBJ     := $(SRC:.c=.o)
DEPS    := $(SRC:.c=.d)

#---------------------------------------------------------------------------------
# Compiler flags
#---------------------------------------------------------------------------------

CFLAGS := \
    -O2 -Wall \
    -Wno-macro-redefined \
    -I. \
    -I./ext2fs \
    -I$(INCDIR) \
    -DHAVE_CONFIG_H \
    -DWORDS_BIGENDIAN=1 \
    -DNO_UNIX_IO \
    -DENABLE_HTREE \
    -DEXT2_FLAT_INCLUDES \
    -ffunction-sections \
    -fdata-sections

ifeq ($(PLATFORM),cube)
CFLAGS += -mogc -mcpu=750 -meabi -mhard-float
endif
ifeq ($(PLATFORM),wii)
CFLAGS += -mrvl -mcpu=750 -meabi -mhard-float
endif

#---------------------------------------------------------------------------------
# Rules
#---------------------------------------------------------------------------------

.PHONY: all clean install

# Dependency and output directories must exist before any .c → .o rule fires.
# GCC writes ext2fs/alloc.d etc. into $(DEPSDIR)/ext2fs/, which won't be
# created automatically by base_rules.
DEPDIRS := $(DEPSDIR) $(DEPSDIR)/ext2fs

$(DEPDIRS):
	@mkdir -p $@

all: $(DEPDIRS) $(LIBDIR)/$(LIBNAME).a

$(LIBDIR)/$(LIBNAME).a: $(OBJ)
	@mkdir -p $(LIBDIR)
	$(AR) rcs $@ $^

# Install public header
install: $(LIBDIR)/$(LIBNAME).a
	@mkdir -p $(INCDIR)
	cp include/ext2.h $(INCDIR)/ext2.h

clean:
	rm -f $(OBJ) $(DEPS) $(LIBDIR)/$(LIBNAME).a

-include $(DEPS)
