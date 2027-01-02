#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *map_path(const char *path, char *buf, size_t sz)
{
    const char *target = getenv("FALCON_WAYBEAM_CFG");
    if (!path || !target || !*target) {
        return path;
    }
    if (strcmp(path, "/etc/waybeam.json") == 0) {
        return target;
    }
    if (strcmp(path, "/etc/waybeam.json.tmp") == 0) {
        snprintf(buf, sz, "%s.tmp", target);
        return buf;
    }
    return path;
}

int open(const char *pathname, int flags, ...)
{
    static int (*real_open)(const char *, int, ...) = NULL;
    if (!real_open) {
        real_open = dlsym(RTLD_NEXT, "open");
    }
    char buf[512];
    const char *p = map_path(pathname, buf, sizeof(buf));
    if (flags & 0100 /* O_CREAT */) {
        va_list ap;
        va_start(ap, flags);
        int mode = va_arg(ap, int);
        va_end(ap);
        return real_open(p, flags, mode);
    }
    return real_open(p, flags);
}

int open64(const char *pathname, int flags, ...)
{
    static int (*real_open64)(const char *, int, ...) = NULL;
    if (!real_open64) {
        real_open64 = dlsym(RTLD_NEXT, "open64");
    }
    char buf[512];
    const char *p = map_path(pathname, buf, sizeof(buf));
    if (flags & 0100) {
        va_list ap;
        va_start(ap, flags);
        int mode = va_arg(ap, int);
        va_end(ap);
        return real_open64(p, flags, mode);
    }
    return real_open64(p, flags);
}

FILE *fopen(const char *pathname, const char *mode)
{
    static FILE *(*real_fopen)(const char *, const char *) = NULL;
    if (!real_fopen) {
        real_fopen = dlsym(RTLD_NEXT, "fopen");
    }
    char buf[512];
    return real_fopen(map_path(pathname, buf, sizeof(buf)), mode);
}

FILE *fopen64(const char *pathname, const char *mode)
{
    static FILE *(*real_fopen64)(const char *, const char *) = NULL;
    if (!real_fopen64) {
        real_fopen64 = dlsym(RTLD_NEXT, "fopen64");
    }
    char buf[512];
    return real_fopen64(map_path(pathname, buf, sizeof(buf)), mode);
}

int rename(const char *oldpath, const char *newpath)
{
    static int (*real_rename)(const char *, const char *) = NULL;
    if (!real_rename) {
        real_rename = dlsym(RTLD_NEXT, "rename");
    }
    char b1[512], b2[512];
    return real_rename(map_path(oldpath, b1, sizeof(b1)),
                       map_path(newpath, b2, sizeof(b2)));
}
