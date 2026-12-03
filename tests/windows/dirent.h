#ifndef SX_TEST_DIRENT_H
#define SX_TEST_DIRENT_H
#include "compat.h"
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
struct dirent { char d_name[MAX_PATH]; };
typedef struct { HANDLE h; WIN32_FIND_DATAA data; int first; struct dirent entry; } DIR;
static DIR *opendir(const char *path)
{
    char glob[2048];
    snprintf(glob, sizeof glob, "%s/*", path);
    DIR *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->h = FindFirstFileA(glob, &d->data); d->first = 1;
    if (d->h == INVALID_HANDLE_VALUE) { free(d); return NULL; }
    return d;
}
static struct dirent *readdir(DIR *d)
{
    if (!d->first && !FindNextFileA(d->h, &d->data)) return NULL;
    d->first = 0;
    snprintf(d->entry.d_name, sizeof d->entry.d_name, "%s", d->data.cFileName);
    return &d->entry;
}
static int closedir(DIR *d) { FindClose(d->h); free(d); return 0; }
#endif
