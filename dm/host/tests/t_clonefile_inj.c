// [5.5f.5 / review 07] Android's clonefile (dm/android/compat/clonefile.c) with an injectable readdir for t_fs_f345.c: when armed, the copy's
// directory read fails with EIO after a given number of real entries (a NULL from readdir with errno set, as a FUSE / storage error gives).
#include <dirent.h>
#include <errno.h>
static struct dirent *inj_readdir(DIR *d);
#define readdir inj_readdir
#include "../../android/compat/clonefile.c"
#undef readdir
int g_inj_readdir_after = -1;   // -1 = off; N = the call after N real (non-dot) entries returns NULL with EIO, once
int g_inj_readdir_fired;
static int g_inj_seen;
static struct dirent *inj_readdir(DIR *d) {
    if (g_inj_readdir_after >= 0 && g_inj_seen >= g_inj_readdir_after) { g_inj_readdir_after = -1; g_inj_seen = 0; g_inj_readdir_fired++; errno = EIO; return NULL; }
    struct dirent *e = readdir(d);
    if (e && g_inj_readdir_after >= 0 && strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) g_inj_seen++;
    return e;
}
