#pragma once
#ifndef LIBOGC2_EXT2_H
#define LIBOGC2_EXT2_H

/*
 * libext2 — EXT2/3/4 read/write filesystem driver for libogc2
 *
 * Based on libext2fs from e2fsprogs 1.47.3 (LGPL v2)
 * devoptab integration modelled after libiso9660 in libogc2
 */

#include <stdbool.h>
#include <ogc/disc_io.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * EXT2_Mount - Mount an EXT2/3/4 filesystem partition
 *
 * @name:         Device name (max 8 chars), e.g. "sd" → accessible as "sd:/"
 * @disc:         Block device interface (e.g. &__io_gcsda)
 * @start_sector: First sector of the EXT2 partition (0 for whole-device)
 *
 * Returns true on success, false on failure.
 *
 * After success, use standard C file I/O:
 *   fopen("sd:/path/file.txt", "r+")
 *   mkdir("sd:/newdir", 0755)
 *   opendir("sd:/")
 *   etc.
 *
 * Notes:
 *   - The filesystem must have been created with mkfs.ext2/ext3/ext4 on a PC.
 *   - For GameCube (24MB RAM), recommend: mkfs.ext2 -b 1024 -I 128 /dev/sdXN
 *   - EXT3/EXT4 with journal is supported; journaling is not replayed on mount
 *     (use fsck on PC if the filesystem was not cleanly unmounted).
 */
bool EXT2_Mount(const char *name, const DISC_INTERFACE *disc,
                sec_t start_sector);

/**
 * EXT2_Unmount - Flush and unmount a previously mounted EXT2 filesystem
 *
 * @name: The name used in EXT2_Mount (without the colon), e.g. "sd"
 *
 * Returns true on success. Always call this before powering off to
 * ensure all dirty blocks are written back to the device.
 */
bool EXT2_Unmount(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* LIBOGC2_EXT2_H */
