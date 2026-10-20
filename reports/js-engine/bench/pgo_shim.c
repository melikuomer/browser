// Two bionic symbols the NDK's x86_64-android profile runtime references, for linking it into a
// glibc host binary (pgo.sh). __sF is bionic's stdio array: the runtime only writes to it for
// warnings, which this use never produces; a real write would crash, not corrupt a profile.
#include <errno.h>
int *__errno(void) { return &errno; }
char __sF[3 * 152];
