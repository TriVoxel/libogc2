/* In libext2_devoptab.c — internal types, not exposed in public header */

#include <sys/iosupport.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/dir.h>
#include <ogc/disc_io.h>
#include <errno.h>
#include <string.h>
#include <malloc.h>
#include <stdio.h>

#include "ext2fs/ext2fs.h"

/* Per-mount state, stored in devoptab_t::deviceData */
typedef struct {
    ext2_filsys         fs;             /* libext2fs filesystem handle */
    const DISC_INTERFACE *disc;         /* hardware interface */
    sec_t               start_sector;  /* partition offset */
    char                cwd_path[512]; /* current working directory path */
    ext2_ino_t          cwd_ino;       /* current directory inode number */
} EXT2_MOUNT;

/* Per-open-file state, stored in the fileStruct slot allocated by newlib */
typedef struct {
    EXT2_MOUNT         *mount;
    ext2_file_t         file;          /* libext2fs file handle */
    ext2_ino_t          ino;
    int                 flags;         /* O_RDONLY / O_RDWR / O_WRONLY */
    uint64_t            offset;        /* current file position */
} EXT2_FILE_STATE;

/* Per-opendir state, stored in DIR_ITER::dirStruct */
typedef struct {
    EXT2_MOUNT         *mount;
    ext2_ino_t          dir_ino;
    struct ext2_dir_entry_2 *entry;    /* current entry pointer */
    char               *block_buf;    /* dir block buffer */
    int                 block_idx;    /* which block we're in */
    uint64_t            pos;          /* byte position in directory */
    struct dirent       dirent;
} EXT2_DIR_STATE;

