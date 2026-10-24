// The slice of the NDK's NdkMediaFormat.h that media_android.c uses (#91), for the host test
// with the fake NDK (tests/fake_ndk/fake_ndk.c). Same names and signatures as the NDK's.
#ifndef FAKE_NDK_MEDIA_FORMAT_H
#define FAKE_NDK_MEDIA_FORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef enum {
    AMEDIA_OK = 0,
    AMEDIA_ERROR_UNKNOWN = -10000,
    AMEDIA_ERROR_UNSUPPORTED = -10003,
} media_status_t;

typedef struct AMediaFormat AMediaFormat;

AMediaFormat *AMediaFormat_new(void);
media_status_t AMediaFormat_delete(AMediaFormat *format);
bool AMediaFormat_getInt32(AMediaFormat *format, const char *name, int32_t *out);
bool AMediaFormat_getBuffer(AMediaFormat *format, const char *name, void **data, size_t *size);
void AMediaFormat_setInt32(AMediaFormat *format, const char *name, int32_t value);
void AMediaFormat_setString(AMediaFormat *format, const char *name, const char *value);
void AMediaFormat_setBuffer(AMediaFormat *format, const char *name, const void *data, size_t size);

#endif
