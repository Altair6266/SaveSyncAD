/* Test-only Win32 adapters for running the portable file/sync core with MSVC. */
#ifndef SX_TEST_WINDOWS_COMPAT_H
#define SX_TEST_WINDOWS_COMPAT_H
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define mkdir(p, mode) _mkdir(p)
#define lstat stat
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#define unlink _unlink
#define rmdir _rmdir
#define strdup _strdup
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#endif
