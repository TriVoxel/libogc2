# libext2 — EXT2/3/4 read/write driver for libogc2

Drop this directory into your libogc2 source tree alongside `libiso9660/`.

## What's in here

```
libext2/
├── include/
│   └── ext2.h              ← Public API (EXT2_Mount / EXT2_Unmount)
├── ext2fs/                 ← Selected files from e2fsprogs 1.47.3 lib/ext2fs/
│   ├── *.c                 ← libext2fs portable filesystem engine
│   └── *.h
├── config.h                ← devkitPPC-specific build configuration
├── disc_io_manager.c       ← io_manager bridge: libext2fs ↔ DISC_INTERFACE
├── libext2_devoptab.c      ← devoptab_t callbacks + EXT2_Mount/Unmount
├── Makefile
└── README.md
```

## Design

This driver is built on **libext2fs** from e2fsprogs (the same library
used by `mkfs.ext2`, `fsck.ext2`, etc.) rather than the Linux kernel
driver in `fs/ext2/`. The kernel driver cannot be ported to bare-metal —
it depends on ~20 Linux kernel subsystems (page cache, VFS, SMP primitives,
slab allocator, etc.) that don't exist in the libogc2/newlib environment.

libext2fs is a self-contained, portable C library that implements the same
on-disk format and handles big-endian byte-swapping internally.

```
Your app (fopen / fread / fwrite / mkdir / ...)
        ↓  newlib devoptab
libext2_devoptab.c  (devoptab_t callbacks)
        ↓  libext2fs API
ext2fs/*.c          (portable filesystem engine)
        ↓  io_manager interface
disc_io_manager.c   (readSectors / writeSectors)
        ↓  DISC_INTERFACE
SD / USB / MemCard hardware
```

## Building

The `Makefile` is designed to be invoked by the top-level libogc2 `Makefile`
with `PLATFORM`, `BASEDIR`, `LIBDIR`, `DEPSDIR`, and `INCDIR` already set.

To wire it in, add to the top-level libogc2 `Makefile`:

```makefile
export LIBEXT2DIR  := $(BASEDIR)/libext2
EXT2LIB            := $(LIBDIR)/libext2

$(EXT2LIB).a:
	$(MAKE) -C $(LIBEXT2DIR) PLATFORM=$(PLATFORM) BASEDIR=$(BASEDIR)

LIBRARIES += $(EXT2LIB).a
```

## Usage

```c
#include <ext2.h>
#include <ogc/card.h>       // or sdcard.h / usbstorage.h etc.

// Mount the first partition of the SD card at sector 0
// (use a partition table parser like libfat's to find the real start sector)
if (!EXT2_Mount("sd", &__io_gcsda, 0)) {
    // handle error
}

// Standard C I/O now works on "sd:/"
FILE *f = fopen("sd:/hello.txt", "w");
fprintf(f, "Hello from GameCube EXT2!\n");
fclose(f);

mkdir("sd:/saves", 0755);

// Always unmount cleanly before power-off
EXT2_Unmount("sd");
```

## Filesystem creation (PC side)

```bash
# Format a partition for GameCube (1KB blocks saves RAM, 128-byte inodes save space)
mkfs.ext2 -b 1024 -I 128 /dev/sdXN

# For Wii (more RAM available), 4KB blocks are fine
mkfs.ext2 -b 4096 /dev/sdXN
```

EXT3/EXT4 (with journal) formatted partitions can also be mounted.
The journal is not replayed on mount — run `fsck.ext2` on a PC if the
filesystem was not cleanly unmounted.

## Memory notes

GameCube has 24 MB main RAM. libext2fs keeps bitmaps and group
descriptors in memory. For a 2 GB partition with 1KB blocks:
- Block bitmap: ~256 KB
- Inode bitmap: ~32 KB
- Group descriptors: ~8 KB

Total overhead is well within budget. Use `EXT2_Unmount()` before
power-off to flush the superblock and group descriptor updates.

## License

- `ext2fs/*.c` and `ext2fs/*.h`: LGPL v2 (e2fsprogs)
- `disc_io_manager.c`, `libext2_devoptab.c`, `include/ext2.h`: LGPL v2
