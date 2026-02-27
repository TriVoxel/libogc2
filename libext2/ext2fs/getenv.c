/*
 * getenv.c --- implement a safe getenv for use by the ext2fs library
 *
 * Stripped-down version for devkitPPC/newlib: there is no setuid concept
 * on GameCube/Wii, so we simply delegate to getenv() with no security
 * checks.  The original POSIX-only checks (getuid/geteuid/getgid/getegid,
 * prctl) are omitted because newlib does not provide them.
 */

#include "config.h"
#include <stdlib.h>
#include "ext2fs.h"

char *ext2fs_safe_getenv(const char *arg)
{
	return getenv(arg);
}
