// The slice of the NDK's NdkMediaCodec.h that media_android.c uses (#91); see NdkMediaFormat.h.
#ifndef FAKE_NDK_MEDIA_CODEC_H
#define FAKE_NDK_MEDIA_CODEC_H

#include <android/native_window.h>
#include <media/NdkMediaFormat.h>

typedef struct AMediaCodec AMediaCodec;
typedef struct AMediaCrypto AMediaCrypto;

typedef struct AMediaCodecBufferInfo {
    int32_t offset;
    int32_t size;
    int64_t presentationTimeUs;
    uint32_t flags;
} AMediaCodecBufferInfo;

enum {
    AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG = 2,
    AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM = 4,
    AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED = -3,
    AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED = -2,
    AMEDIACODEC_INFO_TRY_AGAIN_LATER = -1,
};

AMediaCodec *AMediaCodec_createCodecByName(const char *name);
AMediaCodec *AMediaCodec_createDecoderByType(const char *mime_type);
media_status_t AMediaCodec_delete(AMediaCodec *codec);
media_status_t AMediaCodec_configure(AMediaCodec *codec, const AMediaFormat *format, ANativeWindow *surface, AMediaCrypto *crypto, uint32_t flags);
media_status_t AMediaCodec_start(AMediaCodec *codec);
media_status_t AMediaCodec_stop(AMediaCodec *codec);
media_status_t AMediaCodec_flush(AMediaCodec *codec);
uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *codec, size_t index, size_t *out_size);
uint8_t *AMediaCodec_getOutputBuffer(AMediaCodec *codec, size_t index, size_t *out_size);
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *codec, int64_t timeout_us);
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *codec, size_t index, off_t offset, size_t size, uint64_t time, uint32_t flags);
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *codec, AMediaCodecBufferInfo *info, int64_t timeout_us);
AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *codec);
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *codec, size_t index, bool render);

#endif
