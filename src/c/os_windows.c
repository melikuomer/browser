// os.h for Windows (#68). The only core file that includes <windows.h>: its macros collide with
// names elsewhere in the core.
#ifdef _WIN32

#include "os.h"

#include <direct.h>
#include <io.h>
#include <sys/utime.h>
#include <windows.h>
#include <bcrypt.h>

int os_make_directory(const char *path)
{
    return _mkdir(path);
}

int os_sync(int descriptor)
{
    return _commit(descriptor);
}

int os_replace_file(const char *from, const char *to)
{
    // MOVEFILE_WRITE_THROUGH: return only once the rename is on the disk, which is what the
    // POSIX side's fsync of the directory buys (file_io.c).
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}

void os_local_time(time_t seconds, struct tm *local)
{
    localtime_s(local, &seconds);
}

void os_random_bytes(void *bytes, size_t length)
{
    BCryptGenRandom(NULL, bytes, (ULONG)length, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

// The bottom of the reservation, guard pages included: callers keep half the distance free.
uintptr_t os_thread_stack_low(void)
{
    ULONG_PTR low = 0;
    ULONG_PTR high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    return (uintptr_t)low;
}

int os_set_modified(const char *path, int64_t milliseconds)
{
    struct _utimbuf times;
    times.actime = (time_t)(milliseconds / 1000);
    times.modtime = times.actime;
    return _utime(path, &times);
}

int os_touch(const char *path)
{
    return _utime(path, NULL);
}

#endif
