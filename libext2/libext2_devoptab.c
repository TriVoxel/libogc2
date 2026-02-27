/*
 * libext2_devoptab.c
 *
 * newlib devoptab integration for libext2fs on libogc2.
 * Provides EXT2_Mount() / EXT2_Unmount() and all devoptab_t callbacks,
 * mapping standard C file I/O to the libext2fs API.
 *
 * Modelled after libiso9660/iso9660.c in libogc2, but with full
 * read/write support.
 */

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/dir.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <ogc/disc_io.h>
#include <ogcsys.h>

#include "config.h"
#include "ext2fs/ext2fs.h"
#include "include/ext2.h"

/* Declared in disc_io_manager.c */
extern io_manager disc_io_manager;

/* ================================================================== */
/*  Internal state types                                               */
/* ================================================================== */

/*
 * Per-mount state.  One of these is allocated for each EXT2_Mount()
 * call and stored in devoptab_t::deviceData.
 */
typedef struct {
    ext2_filsys          fs;
    const DISC_INTERFACE *disc;
    sec_t                start_sector;
    ext2_ino_t           cwd_ino;
    char                 cwd_path[512];
} EXT2_MOUNT;

/*
 * Per-open-file state.  newlib allocates sizeof(EXT2_FILE_STATE) bytes
 * for each open file handle (devoptab_t::structSize controls this).
 */
typedef struct {
    EXT2_MOUNT  *mount;
    ext2_file_t  file;
    ext2_ino_t   ino;
    int          flags;    /* original open() flags */
    uint64_t     offset;   /* current seek position */
} EXT2_FILE_STATE;

/*
 * Per-opendir state.  newlib allocates sizeof(EXT2_DIR_STATE) bytes
 * inside DIR_ITER::dirStruct (devoptab_t::dirStateSize controls this).
 */

/* Linked list node for pre-loaded directory entries */
typedef struct _ext2_dirent_node {
    struct dirent              entry;
    struct _ext2_dirent_node  *next;
} ext2_dirent_node;

typedef struct {
    EXT2_MOUNT        *mount;
    ext2_ino_t         dir_ino;
    ext2_dirent_node  *head;   /* first entry in list */
    ext2_dirent_node  *curr;   /* iterator position   */
} EXT2_DIR_STATE;

/* ================================================================== */
/*  Path helpers                                                       */
/* ================================================================== */

/*
 * Strip the "devname:" prefix that newlib prepends to all paths
 * before handing them to devoptab callbacks.
 */
static const char *strip_prefix(const char *path)
{
    const char *p = strchr(path, ':');
    if (p) path = p + 1;
    if (path[0] == '\0') return "/";
    return path;
}

/*
 * Resolve a path (already stripped of device prefix) to an inode.
 * Handles both absolute ("/foo/bar") and relative ("foo/bar") paths.
 * Returns 0 on success, or an errno value on failure.
 */
static int ext2_resolve(EXT2_MOUNT *mnt, const char *path,
                        ext2_ino_t *ino_out)
{
    errcode_t err;
    ext2_ino_t base;

    if (path[0] == '/') {
        base = EXT2_ROOT_INO;
        path++;                /* skip leading slash */
        if (*path == '\0') {
            /* Asking for root itself */
            *ino_out = EXT2_ROOT_INO;
            return 0;
        }
    } else {
        base = mnt->cwd_ino;
    }

    err = ext2fs_namei(mnt->fs, EXT2_ROOT_INO, base, path, ino_out);
    if (err == EXT2_ET_FILE_NOT_FOUND) return ENOENT;
    if (err) return EIO;
    return 0;
}

/*
 * Split "/a/b/c" into parent="/a/b" and name="c".
 * Caller must provide buffers of at least EXT2_NAME_LEN+1 and 512 bytes.
 */
static void split_path(const char *path, char *parent, char *name)
{
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) {
        /* "file" or "/file" */
        strcpy(parent, (slash && slash == path) ? "/" : ".");
        strcpy(name, slash ? slash + 1 : path);
    } else {
        size_t len = (size_t)(slash - path);
        strncpy(parent, path, len);
        parent[len] = '\0';
        strcpy(name, slash + 1);
    }
}

/* ================================================================== */
/*  stat helper                                                        */
/* ================================================================== */

static void inode_to_stat(ext2_filsys fs, ext2_ino_t ino,
                           struct ext2_inode *inode, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_dev     = 0;
    st->st_ino     = (ino_t)ino;
    st->st_mode    = inode->i_mode;
    st->st_nlink   = inode->i_links_count;
    st->st_uid     = inode->i_uid;
    st->st_gid     = inode->i_gid;
    st->st_size    = (off_t)inode->i_size;
    if (inode->i_size_high)
        st->st_size |= (off_t)inode->i_size_high << 32;
    st->st_blksize = fs->blocksize;
    st->st_blocks  = inode->i_blocks;
    st->st_atime   = (time_t)inode->i_atime;
    st->st_mtime   = (time_t)inode->i_mtime;
    st->st_ctime   = (time_t)inode->i_ctime;
}

/* ================================================================== */
/*  open_r                                                             */
/* ================================================================== */

static int _EXT2_open_r(struct _reent *r, void *fileStruct,
                         const char *path, int flags, int mode)
{
    EXT2_FILE_STATE *fs_state = (EXT2_FILE_STATE *)fileStruct;
    devoptab_t      *devops   = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT      *mnt;
    ext2_ino_t       ino      = 0;
    int              ext2_flags = 0;
    int              err;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt = (EXT2_MOUNT *)devops->deviceData;

    path = strip_prefix(path);

    /* Determine libext2fs open flags */
    if ((flags & O_ACCMODE) != O_RDONLY)
        ext2_flags |= EXT2_FILE_WRITE;

    err = ext2_resolve(mnt, path, &ino);

    if (err == ENOENT && (flags & O_CREAT)) {
        /* Create a new regular file */
        struct ext2_inode new_inode;
        char parent[512], name[EXT2_NAME_LEN + 1];
        ext2_ino_t parent_ino;

        split_path(path, parent, name);

        if (ext2_resolve(mnt, parent, &parent_ino)) {
            r->_errno = ENOENT; return -1;
        }
        if (ext2fs_new_inode(mnt->fs, parent_ino,
                              LINUX_S_IFREG | (mode & 0777),
                              NULL, &ino)) {
            r->_errno = ENOSPC; return -1;
        }

        memset(&new_inode, 0, sizeof(new_inode));
        new_inode.i_mode        = LINUX_S_IFREG | (mode & 0777);
        new_inode.i_atime       = (uint32_t)time(NULL);
        new_inode.i_ctime       = new_inode.i_atime;
        new_inode.i_mtime       = new_inode.i_atime;
        new_inode.i_links_count = 1;
        new_inode.i_size        = 0;

        if (ext2fs_write_new_inode(mnt->fs, ino, &new_inode)) {
            r->_errno = EIO; return -1;
        }
        if (ext2fs_link(mnt->fs, parent_ino, name, ino, EXT2_FT_REG_FILE)) {
            r->_errno = EIO; return -1;
        }
        ext2fs_inode_alloc_stats2(mnt->fs, ino, +1, 0);

    } else if (err) {
        r->_errno = err; return -1;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        r->_errno = EEXIST; return -1;
    }

    if (ext2fs_file_open(mnt->fs, ino, ext2_flags, &fs_state->file)) {
        r->_errno = EIO; return -1;
    }

    if (flags & O_TRUNC)
        ext2fs_file_set_size(fs_state->file, 0);

    fs_state->mount  = mnt;
    fs_state->ino    = ino;
    fs_state->flags  = flags;
    fs_state->offset = (flags & O_APPEND)
                       ? (uint64_t)ext2fs_file_get_size(fs_state->file)
                       : 0;
    return (int)ino;
}

/* ================================================================== */
/*  close_r                                                            */
/* ================================================================== */

static int _EXT2_close_r(struct _reent *r, void *fd)
{
    EXT2_FILE_STATE *fstate = (EXT2_FILE_STATE *)fd;
    ext2fs_file_flush(fstate->file);
    if (ext2fs_file_close(fstate->file)) {
        r->_errno = EIO; return -1;
    }
    return 0;
}

/* ================================================================== */
/*  read_r                                                             */
/* ================================================================== */

static ssize_t _EXT2_read_r(struct _reent *r, void *fd,
                              char *ptr, size_t len)
{
    EXT2_FILE_STATE *fstate      = (EXT2_FILE_STATE *)fd;
    unsigned int     bytes_read  = 0;

    if (ext2fs_file_llseek(fstate->file, (__u64)fstate->offset,
                           EXT2_SEEK_SET, NULL)) {
        r->_errno = EIO; return -1;
    }
    if (ext2fs_file_read(fstate->file, ptr, (unsigned int)len,
                         &bytes_read)) {
        r->_errno = EIO; return -1;
    }
    fstate->offset += bytes_read;
    return (ssize_t)bytes_read;
}

/* ================================================================== */
/*  write_r                                                            */
/* ================================================================== */

static ssize_t _EXT2_write_r(struct _reent *r, void *fd,
                               const char *ptr, size_t len)
{
    EXT2_FILE_STATE *fstate        = (EXT2_FILE_STATE *)fd;
    unsigned int     bytes_written = 0;

    if ((fstate->flags & O_ACCMODE) == O_RDONLY) {
        r->_errno = EBADF; return -1;
    }
    if (ext2fs_file_llseek(fstate->file, (__u64)fstate->offset,
                           EXT2_SEEK_SET, NULL)) {
        r->_errno = EIO; return -1;
    }
    if (ext2fs_file_write(fstate->file, ptr, (unsigned int)len,
                          &bytes_written)) {
        r->_errno = EIO; return -1;
    }
    fstate->offset += bytes_written;
    return (ssize_t)bytes_written;
}

/* ================================================================== */
/*  seek_r                                                             */
/* ================================================================== */

static off_t _EXT2_seek_r(struct _reent *r, void *fd,
                            off_t pos, int whence)
{
    EXT2_FILE_STATE *fstate = (EXT2_FILE_STATE *)fd;
    uint64_t         new_pos;

    switch (whence) {
    case SEEK_SET:
        new_pos = (uint64_t)pos;
        break;
    case SEEK_CUR:
        new_pos = fstate->offset + (uint64_t)pos;
        break;
    case SEEK_END:
        new_pos = (uint64_t)ext2fs_file_get_size(fstate->file)
                  + (uint64_t)pos;
        break;
    default:
        r->_errno = EINVAL; return (off_t)-1;
    }
    fstate->offset = new_pos;
    return (off_t)new_pos;
}

/* ================================================================== */
/*  fstat_r                                                            */
/* ================================================================== */

static int _EXT2_fstat_r(struct _reent *r, void *fd, struct stat *st)
{
    EXT2_FILE_STATE *fstate = (EXT2_FILE_STATE *)fd;
    struct ext2_inode inode;

    if (ext2fs_read_inode(fstate->mount->fs, fstate->ino, &inode)) {
        r->_errno = EIO; return -1;
    }
    inode_to_stat(fstate->mount->fs, fstate->ino, &inode, st);
    return 0;
}

/* ================================================================== */
/*  stat_r / lstat_r                                                   */
/* ================================================================== */

static int _EXT2_stat_r(struct _reent *r, const char *path, struct stat *st)
{
    devoptab_t       *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT       *mnt;
    ext2_ino_t        ino;
    struct ext2_inode inode;
    int               err;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt  = (EXT2_MOUNT *)devops->deviceData;
    path = strip_prefix(path);

    err = ext2_resolve(mnt, path, &ino);
    if (err) { r->_errno = err; return -1; }

    if (ext2fs_read_inode(mnt->fs, ino, &inode)) {
        r->_errno = EIO; return -1;
    }
    inode_to_stat(mnt->fs, ino, &inode, st);
    return 0;
}

/* ================================================================== */
/*  mkdir_r                                                            */
/* ================================================================== */

static int _EXT2_mkdir_r(struct _reent *r, const char *path, int mode)
{
    devoptab_t  *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT  *mnt;
    ext2_ino_t   parent_ino;
    char         parent[512], name[EXT2_NAME_LEN + 1];
    errcode_t    err;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt  = (EXT2_MOUNT *)devops->deviceData;
    path = strip_prefix(path);

    split_path(path, parent, name);
    if (name[0] == '\0') { r->_errno = EINVAL; return -1; }

    if (ext2_resolve(mnt, parent, &parent_ino)) {
        r->_errno = ENOENT; return -1;
    }
    err = ext2fs_mkdir(mnt->fs, parent_ino, 0, name);
    if (err == EXT2_ET_DIR_EXISTS) { r->_errno = EEXIST; return -1; }
    if (err)                        { r->_errno = EIO;    return -1; }
    return 0;
}

/* ================================================================== */
/*  unlink_r  (also used as rmdir for empty directories)              */
/* ================================================================== */

static int _EXT2_unlink_r(struct _reent *r, const char *path)
{
    devoptab_t       *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT       *mnt;
    ext2_ino_t        ino, parent_ino;
    struct ext2_inode inode;
    char              parent[512], name[EXT2_NAME_LEN + 1];
    int               err;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt  = (EXT2_MOUNT *)devops->deviceData;
    path = strip_prefix(path);

    err = ext2_resolve(mnt, path, &ino);
    if (err) { r->_errno = err; return -1; }

    if (ext2fs_read_inode(mnt->fs, ino, &inode)) {
        r->_errno = EIO; return -1;
    }
    if (S_ISDIR(inode.i_mode)) {
        r->_errno = EISDIR; return -1;
    }

    split_path(path, parent, name);
    if (ext2_resolve(mnt, parent, &parent_ino)) {
        r->_errno = ENOENT; return -1;
    }

    if (ext2fs_unlink(mnt->fs, parent_ino, name, ino, 0)) {
        r->_errno = EIO; return -1;
    }

    inode.i_links_count--;
    if (inode.i_links_count == 0) {
        inode.i_dtime = (uint32_t)time(NULL);
        ext2fs_write_inode(mnt->fs, ino, &inode);
        /* Free the inode's data blocks */
        ext2fs_punch(mnt->fs, ino, &inode, NULL, 0, ~0ULL);
        ext2fs_inode_alloc_stats2(mnt->fs, ino, -1, 0);
    } else {
        ext2fs_write_inode(mnt->fs, ino, &inode);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* ext2fs_dir_is_empty                                                 */
/*                                                                     */
/* Returns non-zero if the directory inode 'ino' contains only the    */
/* mandatory "." and ".." entries, zero if it has real children.      */
/*                                                                     */
/* e2fsprogs has no built-in equivalent; we implement it by iterating */
/* the directory and stopping as soon as we find an entry whose name  */
/* is neither "." nor "..".                                            */
/* ------------------------------------------------------------------ */

struct _is_empty_ctx { int empty; };

static int _is_empty_cb(ext2_ino_t         dir   __attribute__((unused)),
                         int                entry __attribute__((unused)),
                         struct ext2_dir_entry *de,
                         int offset                __attribute__((unused)),
                         int blocksize             __attribute__((unused)),
                         char *buf                 __attribute__((unused)),
                         void *priv_data)
{
    struct _is_empty_ctx *ctx = (struct _is_empty_ctx *)priv_data;
    int nlen = ext2fs_dirent_name_len(de);

    if (nlen == 1 && de->name[0] == '.')
        return 0; /* skip "." */
    if (nlen == 2 && de->name[0] == '.' && de->name[1] == '.')
        return 0; /* skip ".." */

    /* Found a real entry — directory is not empty */
    ctx->empty = 0;
    return DIRENT_ABORT;
}

static int ext2fs_dir_is_empty(ext2_filsys fs, ext2_ino_t ino)
{
    struct _is_empty_ctx ctx = { .empty = 1 };
    ext2fs_dir_iterate2(fs, ino, 0, NULL, _is_empty_cb, &ctx);
    return ctx.empty;
}

/* ================================================================== */
/*  rmdir_r                                                            */
/* ================================================================== */

static int _EXT2_rmdir_r(struct _reent *r, const char *path)
{
    devoptab_t       *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT       *mnt;
    ext2_ino_t        ino, parent_ino;
    struct ext2_inode inode;
    char              parent[512], name[EXT2_NAME_LEN + 1];
    int               err;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt  = (EXT2_MOUNT *)devops->deviceData;
    path = strip_prefix(path);

    err = ext2_resolve(mnt, path, &ino);
    if (err) { r->_errno = err; return -1; }

    if (ext2fs_read_inode(mnt->fs, ino, &inode)) {
        r->_errno = EIO; return -1;
    }
    if (!S_ISDIR(inode.i_mode)) {
        r->_errno = ENOTDIR; return -1;
    }
    if (!ext2fs_dir_is_empty(mnt->fs, ino)) {
        r->_errno = ENOTEMPTY; return -1;
    }

    split_path(path, parent, name);
    if (ext2_resolve(mnt, parent, &parent_ino)) {
        r->_errno = ENOENT; return -1;
    }

    /* Remove directory entry from parent */
    ext2fs_unlink(mnt->fs, parent_ino, name, ino, 0);

    /* Update parent's link count: each subdirectory adds one hardlink to
     * the parent via its ".." entry.  Guard against underflow. */
    struct ext2_inode parent_inode;
    if (ext2fs_read_inode(mnt->fs, parent_ino, &parent_inode) == 0) {
        if (parent_inode.i_links_count > 0)
            parent_inode.i_links_count--;
        ext2fs_write_inode(mnt->fs, parent_ino, &parent_inode);
    }

    /* Free all data blocks used by this directory before releasing the
     * inode.  Skipping this leaks blocks: they stay marked allocated in
     * the block bitmap but are unreachable from the directory tree.    */
    ext2fs_punch(mnt->fs, ino, &inode, NULL, 0, ~0ULL);

    inode.i_dtime       = (uint32_t)time(NULL);
    inode.i_links_count = 0;
    inode.i_size        = 0;
    ext2fs_write_inode(mnt->fs, ino, &inode);
    ext2fs_inode_alloc_stats2(mnt->fs, ino, -1, 1);
    return 0;
}

/* ================================================================== */
/*  rename_r                                                           */
/* ================================================================== */

static int _EXT2_rename_r(struct _reent *r,
                            const char *oldpath, const char *newpath)
{
    devoptab_t       *devops = (devoptab_t *)GetDeviceOpTab(oldpath);
    EXT2_MOUNT       *mnt;
    ext2_ino_t        old_ino, old_parent_ino, new_parent_ino;
    struct ext2_inode inode;
    char old_parent[512], old_name[EXT2_NAME_LEN + 1];
    char new_parent[512], new_name[EXT2_NAME_LEN + 1];
    int  err, is_dir;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt     = (EXT2_MOUNT *)devops->deviceData;
    oldpath = strip_prefix(oldpath);
    newpath = strip_prefix(newpath);

    err = ext2_resolve(mnt, oldpath, &old_ino);
    if (err) { r->_errno = err; return -1; }

    if (ext2fs_read_inode(mnt->fs, old_ino, &inode)) {
        r->_errno = EIO; return -1;
    }
    is_dir = S_ISDIR(inode.i_mode);

    split_path(oldpath, old_parent, old_name);
    split_path(newpath, new_parent, new_name);

    if (ext2_resolve(mnt, old_parent, &old_parent_ino) ||
        ext2_resolve(mnt, new_parent, &new_parent_ino)) {
        r->_errno = ENOENT; return -1;
    }

    /* Remove the destination if it already exists.
     * For a directory destination we also need to decrement new_parent's
     * link count (the destination's ".." was pointing to new_parent).   */
    ext2_ino_t existing_ino;
    if (ext2_resolve(mnt, newpath, &existing_ino) == 0) {
        struct ext2_inode existing_inode;
        int existing_is_dir = 0;
        if (ext2fs_read_inode(mnt->fs, existing_ino, &existing_inode) == 0)
            existing_is_dir = S_ISDIR(existing_inode.i_mode);
        ext2fs_unlink(mnt->fs, new_parent_ino, new_name, existing_ino, 0);
        if (existing_is_dir) {
            struct ext2_inode npi;
            if (ext2fs_read_inode(mnt->fs, new_parent_ino, &npi) == 0) {
                if (npi.i_links_count > 0) npi.i_links_count--;
                ext2fs_write_inode(mnt->fs, new_parent_ino, &npi);
            }
        }
    }

    /* Link at new location */
    err = ext2fs_link(mnt->fs, new_parent_ino, new_name, old_ino,
                      is_dir ? EXT2_FT_DIR : EXT2_FT_REG_FILE);
    if (err) { r->_errno = EIO; return -1; }

    /* Unlink from old location */
    ext2fs_unlink(mnt->fs, old_parent_ino, old_name, old_ino, 0);

    /*
     * When a directory is moved between two different parents we must:
     *  1. Decrement old_parent's link count (loses one ".." backlink).
     *  2. Increment new_parent's link count (gains one ".." backlink).
     *  3. Update the ".." entry inside the moved directory itself so it
     *     points at new_parent rather than old_parent.
     * If the parent hasn't changed, none of this is needed.
     */
    if (is_dir && old_parent_ino != new_parent_ino) {
        struct ext2_inode opi, npi;

        if (ext2fs_read_inode(mnt->fs, old_parent_ino, &opi) == 0) {
            if (opi.i_links_count > 0) opi.i_links_count--;
            ext2fs_write_inode(mnt->fs, old_parent_ino, &opi);
        }
        if (ext2fs_read_inode(mnt->fs, new_parent_ino, &npi) == 0) {
            npi.i_links_count++;
            ext2fs_write_inode(mnt->fs, new_parent_ino, &npi);
        }

        /* Rewrite the ".." entry inside the moved directory */
        ext2fs_unlink(mnt->fs, old_ino, "..", old_parent_ino, 0);
        ext2fs_link(mnt->fs, old_ino, "..", new_parent_ino, EXT2_FT_DIR);
    }
    return 0;
}

/* ================================================================== */
/*  chdir_r                                                            */
/* ================================================================== */

static int _EXT2_chdir_r(struct _reent *r, const char *path)
{
    devoptab_t       *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT       *mnt;
    ext2_ino_t        ino;
    struct ext2_inode inode;
    int               err;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt  = (EXT2_MOUNT *)devops->deviceData;
    path = strip_prefix(path);

    err = ext2_resolve(mnt, path, &ino);
    if (err) { r->_errno = err; return -1; }

    if (ext2fs_read_inode(mnt->fs, ino, &inode)) {
        r->_errno = EIO; return -1;
    }
    if (!S_ISDIR(inode.i_mode)) { r->_errno = ENOTDIR; return -1; }

    mnt->cwd_ino = ino;
    return 0;
}

/* ================================================================== */
/*  fsync_r                                                            */
/* ================================================================== */

static int _EXT2_fsync_r(struct _reent *r, void *fd)
{
    EXT2_FILE_STATE *fstate = (EXT2_FILE_STATE *)fd;
    if (ext2fs_file_flush(fstate->file)) { r->_errno = EIO; return -1; }
    ext2fs_flush(fstate->mount->fs);
    return 0;
}

/* ================================================================== */
/*  ftruncate_r                                                        */
/* ================================================================== */

static int _EXT2_ftruncate_r(struct _reent *r, void *fd, off_t len)
{
    EXT2_FILE_STATE *fstate = (EXT2_FILE_STATE *)fd;
    if (ext2fs_file_set_size2(fstate->file, (ext2_off64_t)len)) {
        r->_errno = EIO; return -1;
    }
    return 0;
}

/* ================================================================== */
/*  statvfs_r                                                          */
/* ================================================================== */

static int _EXT2_statvfs_r(struct _reent *r, const char *path,
                             struct statvfs *buf)
{
    devoptab_t  *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT  *mnt;
    ext2_filsys  fs;

    if (!devops) { r->_errno = ENODEV; return -1; }
    mnt = (EXT2_MOUNT *)devops->deviceData;
    fs  = mnt->fs;

    memset(buf, 0, sizeof(*buf));
    buf->f_bsize   = (unsigned long)fs->blocksize;
    buf->f_frsize  = (unsigned long)fs->blocksize;
    buf->f_blocks  = (fsblkcnt_t)fs->super->s_blocks_count;
    buf->f_bfree   = (fsblkcnt_t)ext2fs_free_blocks_count(fs->super);
    buf->f_bavail  = (fsblkcnt_t)(buf->f_bfree > fs->super->s_r_blocks_count
                                  ? buf->f_bfree - fs->super->s_r_blocks_count
                                  : 0);
    buf->f_files   = (fsfilcnt_t)fs->super->s_inodes_count;
    buf->f_ffree   = (fsfilcnt_t)fs->super->s_free_inodes_count;
    buf->f_favail  = buf->f_ffree;
    buf->f_namemax = EXT2_NAME_LEN;
    return 0;
}

/* ================================================================== */
/*  Directory iteration                                                */
/* ================================================================== */

/*
 * Callback used with ext2fs_dir_iterate2().
 * Appends each entry to a singly-linked list stored in priv_data.
 * *priv_data points to the "next" pointer of the last node so we can
 * append in O(1) without scanning.
 */
static int _ext2_dir_cb(ext2_ino_t         dir   __attribute__((unused)),
                         int                entry __attribute__((unused)),
                         struct ext2_dir_entry *de,
                         int offset                __attribute__((unused)),
                         int blocksize             __attribute__((unused)),
                         char *buf                 __attribute__((unused)),
                         void *priv_data)
{
    ext2_dirent_node ***tail_pp = (ext2_dirent_node ***)priv_data;
    ext2_dirent_node  *node     = malloc(sizeof(ext2_dirent_node));
    if (!node) return DIRENT_ABORT;

    memset(node, 0, sizeof(*node));
    node->entry.d_ino  = (ino_t)de->inode;

    /* Use accessor functions: ext2_dir_entry stores name_len and file_type
     * packed into what was once a single __u16 name_len field.  Direct
     * field access via ext2_dir_entry_2 is deprecated. */
    size_t nlen = (size_t)ext2fs_dirent_name_len(de);
    if (nlen >= sizeof(node->entry.d_name))
        nlen = sizeof(node->entry.d_name) - 1;
    memcpy(node->entry.d_name, de->name, nlen);
    node->entry.d_name[nlen] = '\0';

    switch (ext2fs_dirent_file_type(de)) {
    case EXT2_FT_REG_FILE: node->entry.d_type = DT_REG;     break;
    case EXT2_FT_DIR:      node->entry.d_type = DT_DIR;     break;
    case EXT2_FT_SYMLINK:  node->entry.d_type = DT_LNK;     break;
    default:               node->entry.d_type = DT_UNKNOWN; break;
    }
    node->next = NULL;

    **tail_pp = node;          /* link into list */
    *tail_pp  = &node->next;  /* advance tail pointer */
    return 0;
}

static void _free_dirent_list(ext2_dirent_node *head)
{
    while (head) {
        ext2_dirent_node *next = head->next;
        free(head);
        head = next;
    }
}

static DIR_ITER *_EXT2_diropen_r(struct _reent *r, DIR_ITER *dirState,
                                   const char *path)
{
    EXT2_DIR_STATE *state  = (EXT2_DIR_STATE *)dirState->dirStruct;
    devoptab_t     *devops = (devoptab_t *)GetDeviceOpTab(path);
    EXT2_MOUNT     *mnt;
    ext2_ino_t      ino;
    int             err;

    if (!devops) { r->_errno = ENODEV; return NULL; }
    mnt  = (EXT2_MOUNT *)devops->deviceData;
    path = strip_prefix(path);

    err = ext2_resolve(mnt, path, &ino);
    if (err) { r->_errno = err; return NULL; }

    memset(state, 0, sizeof(*state));
    state->mount   = mnt;
    state->dir_ino = ino;

    /* Load all directory entries into a linked list */
    ext2_dirent_node  *head = NULL;
    ext2_dirent_node **tail = &head;
    ext2fs_dir_iterate2(mnt->fs, ino, 0, NULL, _ext2_dir_cb, &tail);

    state->head = head;
    state->curr = head;
    return dirState;
}

static int _EXT2_dirreset_r(struct _reent *r, DIR_ITER *dirState)
{
    EXT2_DIR_STATE *state = (EXT2_DIR_STATE *)dirState->dirStruct;
    _free_dirent_list(state->head);
    state->head = NULL;
    state->curr = NULL;

    ext2_dirent_node  *head = NULL;
    ext2_dirent_node **tail = &head;
    ext2fs_dir_iterate2(state->mount->fs, state->dir_ino,
                        0, NULL, _ext2_dir_cb, &tail);
    state->head = head;
    state->curr = head;
    return 0;
}

static int _EXT2_dirnext_r(struct _reent *r, DIR_ITER *dirState,
                             char *filename, struct stat *filestat)
{
    EXT2_DIR_STATE *state = (EXT2_DIR_STATE *)dirState->dirStruct;

    if (!state->curr) { r->_errno = ENOENT; return -1; }

    strncpy(filename, state->curr->entry.d_name, NAME_MAX);
    filename[NAME_MAX] = '\0';

    if (filestat) {
        struct ext2_inode inode;
        if (ext2fs_read_inode(state->mount->fs,
                               (ext2_ino_t)state->curr->entry.d_ino,
                               &inode) == 0) {
            inode_to_stat(state->mount->fs,
                          (ext2_ino_t)state->curr->entry.d_ino,
                          &inode, filestat);
        }
    }
    state->curr = state->curr->next;
    return 0;
}

static int _EXT2_dirclose_r(struct _reent *r, DIR_ITER *dirState)
{
    EXT2_DIR_STATE *state = (EXT2_DIR_STATE *)dirState->dirStruct;
    _free_dirent_list(state->head);
    state->head = NULL;
    state->curr = NULL;
    return 0;
}

/* ================================================================== */
/*  devoptab table                                                     */
/* ================================================================== */

static const devoptab_t dotab_ext2 = {
    .name         = NULL,               /* filled at mount time */
    .structSize   = sizeof(EXT2_FILE_STATE),
    .open_r       = _EXT2_open_r,
    .close_r      = _EXT2_close_r,
    .write_r      = _EXT2_write_r,
    .read_r       = _EXT2_read_r,
    .seek_r       = _EXT2_seek_r,
    .fstat_r      = _EXT2_fstat_r,
    .stat_r       = _EXT2_stat_r,
    .link_r       = NULL,
    .unlink_r     = _EXT2_unlink_r,
    .chdir_r      = _EXT2_chdir_r,
    .rename_r     = _EXT2_rename_r,
    .mkdir_r      = _EXT2_mkdir_r,
    .dirStateSize = sizeof(EXT2_DIR_STATE),
    .diropen_r    = _EXT2_diropen_r,
    .dirreset_r   = _EXT2_dirreset_r,
    .dirnext_r    = _EXT2_dirnext_r,
    .dirclose_r   = _EXT2_dirclose_r,
    .statvfs_r    = _EXT2_statvfs_r,
    .ftruncate_r  = _EXT2_ftruncate_r,
    .fsync_r      = _EXT2_fsync_r,
    .deviceData   = NULL,
    .chmod_r      = NULL,
    .fchmod_r     = NULL,
    .rmdir_r      = _EXT2_rmdir_r,
    .lstat_r      = _EXT2_stat_r,
    .utimes_r     = NULL,
    .symlink_r    = NULL,
    .readlink_r   = NULL,
};

/* ================================================================== */
/*  Public API: EXT2_Mount / EXT2_Unmount                             */
/* ================================================================== */

bool EXT2_Mount(const char *name, const DISC_INTERFACE *disc,
                sec_t start_sector)
{
    char        devname[12];
    char        io_name[64];
    devoptab_t *devops = NULL;
    EXT2_MOUNT *mnt    = NULL;
    ext2_filsys fs;
    errcode_t   err;

    if (!name || strlen(name) > 8 || !disc)
        return false;

    if (!disc->startup((DISC_INTERFACE *)disc))
        return false;
    if (!disc->isInserted((DISC_INTERFACE *)disc))
        return false;

    snprintf(devname, sizeof(devname), "%s:", name);
    if (FindDevice(devname) >= 0)
        return false;   /* already mounted */

    mnt = calloc(1, sizeof(EXT2_MOUNT));
    if (!mnt) return false;

    mnt->disc         = disc;
    mnt->start_sector = start_sector;
    mnt->cwd_ino      = EXT2_ROOT_INO;
    strcpy(mnt->cwd_path, "/");

    /*
     * Encode the DISC_INTERFACE pointer and start sector into the
     * device name string.  disc_io_manager::open() will parse this.
     */
    snprintf(io_name, sizeof(io_name), "disc:%p:%llu",
             (void *)disc, (unsigned long long)start_sector);

    err = ext2fs_open2(io_name, NULL,
                       EXT2_FLAG_RW | EXT2_FLAG_EXCLUSIVE,
                       0, 0,
                       disc_io_manager, &fs);
    if (err) { free(mnt); return false; }

    /* Read bitmaps into memory now so alloc/free operations work */
    if (ext2fs_read_inode_bitmap(fs) ||
        ext2fs_read_block_bitmap(fs)) {
        ext2fs_close(fs); free(mnt); return false;
    }

    mnt->fs = fs;

    /* Allocate devoptab_t with name string appended after the struct */
    devops = malloc(sizeof(dotab_ext2) + strlen(name) + 1);
    if (!devops) { ext2fs_close(fs); free(mnt); return false; }

    memcpy(devops, &dotab_ext2, sizeof(dotab_ext2));
    char *namecopy = (char *)(devops + 1);
    strcpy(namecopy, name);
    devops->name       = namecopy;
    devops->deviceData = mnt;

    if (AddDevice(devops) < 0) {
        ext2fs_close(fs); free(mnt); free(devops); return false;
    }
    return true;
}

bool EXT2_Unmount(const char *name)
{
    char        devname[12];
    devoptab_t *devops;
    EXT2_MOUNT *mnt;

    if (!name) return false;
    snprintf(devname, sizeof(devname), "%s:", name);

    devops = (devoptab_t *)GetDeviceOpTab(devname);
    if (!devops || devops->open_r != dotab_ext2.open_r)
        return false;

    mnt = (EXT2_MOUNT *)devops->deviceData;

    if (RemoveDevice(devname) == -1) return false;

    ext2fs_flush(mnt->fs);
    ext2fs_close(mnt->fs);
    mnt->disc->shutdown((DISC_INTERFACE *)mnt->disc);
    free(mnt);
    free(devops);
    return true;
}
