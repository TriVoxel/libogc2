/* libext2/config.h — devkitPPC (PowerPC big-endian, newlib) */
#ifndef EXT2_CONFIG_H
#define EXT2_CONFIG_H

/* Big-endian: GameCube/Wii PowerPC */
#define WORDS_BIGENDIAN 1

/* newlib provides these */
#define HAVE_ERRNO_H 1
#define HAVE_STRING_H 1
#define HAVE_STDLIB_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_STDIO_H 1
#define HAVE_GETOPT_H 1
#define HAVE_UNISTD_H 1
#define HAVE_FCNTL_H 1

/* No Linux-specific headers */
#undef HAVE_LINUX_TYPES_H
#undef HAVE_LINUX_EXT2_FS_H
#undef HAVE_SYS_IOCTL_H
#undef HAVE_SYS_MOUNT_H
#undef HAVE_SYS_RESOURCE_H

/* No threading — single-threaded environment */
#undef HAVE_PTHREAD_H
#undef HAVE_PTHREAD

/* No 64-bit file offset support needed at POSIX level */
#undef HAVE_LSEEK64

/* Use 32-bit time (newlib limitation) */
#undef HAVE_STRUCT_STAT_ST_ATIM
#undef HAVE_STRUCT_STAT_ST_ATIMESPEC

/* newlib does provide these */
#define HAVE_MEMCPY 1
#define HAVE_MEMMOVE 1
#define HAVE_MEMSET 1
#define HAVE_STRCHR 1
#define HAVE_STRDUP 1

/* Needed by ext2fs internals */
#define ENABLE_HTREE 1

/* devkitPPC uses GCC */
#define HAVE___ATTRIBUTE__ 1

/* glibc's __GNUC_PREREQ is not provided by devkitPPC's newlib headers,
 * but mmp.c and other e2fsprogs files use it for diagnostic pragmas. */
#ifndef __GNUC_PREREQ
# if defined(__GNUC__) && defined(__GNUC_MINOR__)
#  define __GNUC_PREREQ(maj, min) \
     ((__GNUC__ << 16) + __GNUC_MINOR__ >= ((maj) << 16) + (min))
# else
#  define __GNUC_PREREQ(maj, min) 0
# endif
#endif

/* _INLINE_ is defined by ext2fs/bitops.h (which is always included via
 * ext2fs.h).  Do not define it here; a redundant definition causes a
 * -Wmacro-redefined warning that GCC 15 cannot suppress with a flag. */

/* Suppress Unix-specific I/O in libext2fs */
#define NO_UNIX_IO 1

#endif /* EXT2_CONFIG_H */
