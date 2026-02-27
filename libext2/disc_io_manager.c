/*
 * disc_io_manager.c
 *
 * libext2fs io_manager backed by libogc2's DISC_INTERFACE.
 * Replaces unix_io.c for the bare-metal GameCube/Wii environment.
 *
 * The io_manager interface is defined in ext2fs/ext2_io.h.
 * The open() function receives a special encoded name string:
 *   "disc:<ptr>:<sector>"
 * where <ptr> is the DISC_INTERFACE pointer and <sector> is the
 * partition start sector. This is constructed in EXT2_Mount() before
 * calling ext2fs_open2().
 */

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>

#include <ogc/disc_io.h>

#include "config.h"
#include "ext2fs/ext2_io.h"
#include "ext2fs/ext2fs.h"

#define EXT2_ET_MAGIC_DISC_IO_CHANNEL  0x1a2b3c4d

struct disc_private_data {
    int                     magic;
    const DISC_INTERFACE   *disc;
    sec_t                   start_sector;
    int                     blksize;
};

/* Forward declaration */
static struct struct_io_manager struct_disc_manager;
io_manager disc_io_manager = &struct_disc_manager;

/* ------------------------------------------------------------------ */

static errcode_t disc_open(const char *name, int flags, io_channel *channel)
{
    io_channel               io   = NULL;
    struct disc_private_data *data = NULL;
    errcode_t                retval;
    const DISC_INTERFACE    *disc = NULL;
    unsigned long long       start_sector = 0;

    /*
     * Name is encoded by EXT2_Mount() as "disc:<ptr>:<sector>"
     * so that no global state is needed.
     */
    if (sscanf(name, "disc:%p:%llu", (void **)&disc, &start_sector) != 2)
        return EXT2_ET_BAD_DEVICE_NAME;

    retval = ext2fs_get_mem(sizeof(struct struct_io_channel), &io);
    if (retval) goto cleanup;
    memset(io, 0, sizeof(struct struct_io_channel));

    retval = ext2fs_get_mem(sizeof(struct disc_private_data), &data);
    if (retval) goto cleanup;
    memset(data, 0, sizeof(struct disc_private_data));

    io->magic      = EXT2_ET_MAGIC_IO_CHANNEL;
    io->manager    = disc_io_manager;
    io->block_size = 1024;   /* libext2fs default; updated via set_blksize */
    io->refcount   = 1;
    io->flags      = 0;

    retval = ext2fs_get_mem(strlen(name) + 1, &io->name);
    if (retval) goto cleanup;
    strcpy(io->name, name);

    data->magic        = EXT2_ET_MAGIC_DISC_IO_CHANNEL;
    data->disc         = disc;
    data->start_sector = (sec_t)start_sector;
    data->blksize      = 1024;

    io->private_data = data;
    *channel = io;
    return 0;

cleanup:
    if (data) ext2fs_free_mem(&data);
    if (io) {
        if (io->name) ext2fs_free_mem(&io->name);
        ext2fs_free_mem(&io);
    }
    return retval;
}

/* ------------------------------------------------------------------ */

static errcode_t disc_close(io_channel channel)
{
    if (channel->magic != EXT2_ET_MAGIC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    if (--channel->refcount > 0)
        return 0;

    if (channel->private_data)
        ext2fs_free_mem(&channel->private_data);
    if (channel->name)
        ext2fs_free_mem(&channel->name);

    ext2fs_free_mem(&channel);
    return 0;
}

/* ------------------------------------------------------------------ */

static errcode_t disc_set_blksize(io_channel channel, int blksize)
{
    struct disc_private_data *data;

    if (channel->magic != EXT2_ET_MAGIC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    data = (struct disc_private_data *)channel->private_data;
    channel->block_size = blksize;
    data->blksize       = blksize;
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * Core read: translate an ext2 block number (and optional count) to
 * a sector range, then call DISC_INTERFACE::readSectors.
 *
 * count > 0  → read 'count' full blocks (most common path)
 * count < 0  → read abs(count) bytes  (libext2fs partial-block reads,
 *              e.g. for the superblock at byte offset 1024)
 */
static errcode_t disc_read_blk64(io_channel channel,
                                  unsigned long long block,
                                  int count, void *buf)
{
    struct disc_private_data *data;
    const DISC_INTERFACE     *disc;
    int                       bytes_per_sector;
    sec_t                     sector, num_sectors;

    if (channel->magic != EXT2_ET_MAGIC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    data = (struct disc_private_data *)channel->private_data;
    if (data->magic != EXT2_ET_MAGIC_DISC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    disc             = data->disc;
    bytes_per_sector = (int)disc->bytesPerSector;

    if (count < 0) {
        /* Partial read: -count is byte count */
        int   byte_count  = -count;
        sec_t byte_offset = (sec_t)(block * (unsigned long long)channel->block_size);
        sector     = data->start_sector + byte_offset / bytes_per_sector;
        num_sectors = ((sec_t)byte_count + bytes_per_sector - 1) / bytes_per_sector;

        if (byte_count < (int)(num_sectors * bytes_per_sector)) {
            /* Need a sector-sized bounce buffer */
            char *tmp = malloc((size_t)(num_sectors * bytes_per_sector));
            if (!tmp) return EXT2_ET_NO_MEMORY;
            if (!disc->readSectors((DISC_INTERFACE *)disc,
                                   sector, num_sectors, tmp)) {
                free(tmp);
                return EXT2_ET_IO_CHANNEL_BADSECTOR;
            }
            memcpy(buf, tmp, (size_t)byte_count);
            free(tmp);
        } else {
            if (!disc->readSectors((DISC_INTERFACE *)disc,
                                   sector, num_sectors, buf))
                return EXT2_ET_IO_CHANNEL_BADSECTOR;
        }
        return 0;
    }

    /* Normal full-block read */
    num_sectors = (sec_t)((unsigned long long)count * channel->block_size)
                  / bytes_per_sector;
    sector      = data->start_sector
                  + (sec_t)((block * (unsigned long long)channel->block_size)
                             / bytes_per_sector);

    if (!disc->readSectors((DISC_INTERFACE *)disc, sector, num_sectors, buf))
        return EXT2_ET_IO_CHANNEL_BADSECTOR;

    return 0;
}

/* ------------------------------------------------------------------ */

static errcode_t disc_write_blk64(io_channel channel,
                                   unsigned long long block,
                                   int count, const void *buf)
{
    struct disc_private_data *data;
    const DISC_INTERFACE     *disc;
    int                       bytes_per_sector;
    sec_t                     sector, num_sectors;

    if (channel->magic != EXT2_ET_MAGIC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    data = (struct disc_private_data *)channel->private_data;
    if (data->magic != EXT2_ET_MAGIC_DISC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    disc             = data->disc;
    bytes_per_sector = (int)disc->bytesPerSector;

    if (count < 0) {
        int   byte_count  = -count;
        sec_t byte_offset = (sec_t)(block * (unsigned long long)channel->block_size);
        sector     = data->start_sector + byte_offset / bytes_per_sector;
        num_sectors = ((sec_t)byte_count + bytes_per_sector - 1) / bytes_per_sector;

        if (byte_count < (int)(num_sectors * bytes_per_sector)) {
            /* Read-modify-write for partial-sector update */
            char *tmp = malloc((size_t)(num_sectors * bytes_per_sector));
            if (!tmp) return EXT2_ET_NO_MEMORY;
            if (!disc->readSectors((DISC_INTERFACE *)disc,
                                   sector, num_sectors, tmp)) {
                free(tmp); return EXT2_ET_IO_CHANNEL_BADSECTOR;
            }
            memcpy(tmp, buf, (size_t)byte_count);
            if (!disc->writeSectors((DISC_INTERFACE *)disc,
                                    sector, num_sectors, tmp)) {
                free(tmp); return EXT2_ET_IO_CHANNEL_BADSECTOR;
            }
            free(tmp);
        } else {
            if (!disc->writeSectors((DISC_INTERFACE *)disc,
                                    sector, num_sectors, buf))
                return EXT2_ET_IO_CHANNEL_BADSECTOR;
        }
        return 0;
    }

    num_sectors = (sec_t)((unsigned long long)count * channel->block_size)
                  / bytes_per_sector;
    sector      = data->start_sector
                  + (sec_t)((block * (unsigned long long)channel->block_size)
                             / bytes_per_sector);

    if (!disc->writeSectors((DISC_INTERFACE *)disc, sector, num_sectors, buf))
        return EXT2_ET_IO_CHANNEL_BADSECTOR;

    return 0;
}

/* ------------------------------------------------------------------ */

/* Legacy 32-bit wrappers required by the io_manager vtable */
static errcode_t disc_read_blk(io_channel channel, unsigned long block,
                                int count, void *buf)
{
    return disc_read_blk64(channel, (unsigned long long)block, count, buf);
}

static errcode_t disc_write_blk(io_channel channel, unsigned long block,
                                 int count, const void *buf)
{
    return disc_write_blk64(channel, (unsigned long long)block, count, buf);
}

static errcode_t disc_flush(io_channel channel)
{
    (void)channel;
    /* DISC_INTERFACE writes are synchronous; nothing to flush */
    return 0;
}

/*
 * write_byte is called by libext2fs for byte-granularity superblock
 * updates (e.g. writing the superblock at absolute byte offset 1024).
 *
 * IMPORTANT: we must NOT convert to a block number here because that
 * loses the intra-block byte offset.  Instead, compute the target
 * sector and offset-within-sector directly from the raw byte offset,
 * then do a full read-modify-write of the affected sectors.
 */
static errcode_t disc_write_byte(io_channel channel, unsigned long offset,
                                  int count, const void *buf)
{
    struct disc_private_data *data;
    const DISC_INTERFACE     *disc;
    int                       bps;          /* bytes per sector */
    int                       sector_off;   /* offset within first sector */
    sec_t                     sector, num_sectors;
    char                     *tmp;

    if (channel->magic != EXT2_ET_MAGIC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;
    data = (struct disc_private_data *)channel->private_data;
    if (data->magic != EXT2_ET_MAGIC_DISC_IO_CHANNEL)
        return EXT2_ET_BAD_MAGIC;

    disc       = data->disc;
    bps        = (int)disc->bytesPerSector;
    sector     = data->start_sector + (sec_t)(offset / (unsigned long)bps);
    sector_off = (int)(offset % (unsigned long)bps);
    num_sectors = (sec_t)((sector_off + count + bps - 1) / bps);

    tmp = malloc((size_t)(num_sectors * bps));
    if (!tmp) return EXT2_ET_NO_MEMORY;

    /* Read-modify-write: preserve bytes outside the [offset, offset+count) range */
    if (!disc->readSectors((DISC_INTERFACE *)disc, sector, num_sectors, tmp)) {
        free(tmp); return EXT2_ET_IO_CHANNEL_BADSECTOR;
    }
    memcpy(tmp + sector_off, buf, (size_t)count);
    if (!disc->writeSectors((DISC_INTERFACE *)disc, sector, num_sectors, tmp)) {
        free(tmp); return EXT2_ET_IO_CHANNEL_BADSECTOR;
    }
    free(tmp);
    return 0;
}

/* ------------------------------------------------------------------ */

static struct struct_io_manager struct_disc_manager = {
    .magic       = EXT2_ET_MAGIC_IO_MANAGER,
    .name        = "libogc2 DISC_INTERFACE I/O Manager",
    .open        = disc_open,
    .close       = disc_close,
    .set_blksize = disc_set_blksize,
    .read_blk    = disc_read_blk,
    .write_blk   = disc_write_blk,
    .flush       = disc_flush,
    .write_byte  = disc_write_byte,
    .read_blk64  = disc_read_blk64,
    .write_blk64 = disc_write_blk64,
};
