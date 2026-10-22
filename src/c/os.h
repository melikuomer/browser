// The handful of OS calls the core makes that POSIX and Windows spell differently (#68, the
// Win32 skin). Everything else the core needs from the OS is in the C library both sides have
// (stdio, open/read/write/close through the CRT, opendir/readdir via mingw's dirent, pthreads
// via winpthreads, clock_gettime).
//
// POSIX gets static inline wrappers, so no link set changes; Windows gets real functions in
// os_windows.c, so <windows.h> -- whose macros (TRANSPARENT, OPAQUE, DELETE, near, far...)
// collide with names in layout and the DOM -- is included by that one file and nowhere else.
#ifndef BROWSER_OS_H
#define BROWSER_OS_H

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32

#include <io.h>

// Nothing is exec'd on Windows, so no close-on-exec; and binary mode, or the CRT turns every
// "\n" written into "\r\n" and reads stop at a 0x1A byte.
#define OS_OPEN_FLAGS O_BINARY

int os_make_directory(const char *path);
// Flushes a written file to the disk (fsync).
int os_sync(int descriptor);
// rename(from, to) where "to" may exist: POSIX rename replaces it, Windows' refuses.
int os_replace_file(const char *from, const char *to);
void os_local_time(time_t seconds, struct tm *local);
// Cryptographically random bytes (crypto.getRandomValues, randomUUID).
void os_random_bytes(void *bytes, size_t length);
// A file's modification time, ms since 1970 (the page store dates its files by fetch time).
// Windows keeps whole seconds here.
int os_set_modified(const char *path, int64_t milliseconds);
// The modification time set to now (the script cache's least-recently-used order).
int os_touch(const char *path);

#else

#include <stdlib.h>
#include <sys/time.h>
#include <unistd.h>

#define OS_OPEN_FLAGS O_CLOEXEC

static inline int os_make_directory(const char *path)
{
    return mkdir(path, 0700);
}

static inline int os_sync(int descriptor)
{
    return fsync(descriptor);
}

static inline int os_replace_file(const char *from, const char *to)
{
    return rename(from, to);
}

static inline void os_local_time(time_t seconds, struct tm *local)
{
    localtime_r(&seconds, local);
}

static inline void os_random_bytes(void *bytes, size_t length)
{
    arc4random_buf(bytes, length);
}

static inline int os_set_modified(const char *path, int64_t milliseconds)
{
    struct timeval times[2];
    times[0].tv_sec = (time_t)(milliseconds / 1000);
    times[0].tv_usec = (suseconds_t)(milliseconds % 1000) * 1000;
    times[1] = times[0];
    return utimes(path, times);
}

static inline int os_touch(const char *path)
{
    return utimensat(AT_FDCWD, path, NULL, 0);
}

#endif

// memmem, which Windows' C library lacks: there a plain loop (the callers, selector.c's
// class-list and [attr*=] matches, search attribute values of tens of characters); elsewhere
// the C library's.
#ifdef _WIN32
static inline const char *os_find_bytes(const char *haystack, size_t haystack_length, const char *needle, size_t needle_length)
{
    if (needle_length == 0)
        return haystack;
    while (haystack_length >= needle_length) {
        if (haystack[0] == needle[0] && memcmp(haystack, needle, needle_length) == 0)
            return haystack;
        haystack++;
        haystack_length--;
    }
    return NULL;
}
#else
static inline const char *os_find_bytes(const char *haystack, size_t haystack_length, const char *needle, size_t needle_length)
{
    return memmem(haystack, haystack_length, needle, needle_length);
}
#endif

#endif
