// The fake NDK (#91); fake_ndk.h says what it is for and what it checks.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <aaudio/AAudio.h>
#include <android/native_window_jni.h>
#include <media/NdkMediaCodec.h>
#include <sys/system_properties.h>

#include "fake_ndk.h"

FakeCodec *fake_codecs[64];
int fake_codec_count;
int64_t fake_now_ns = 1000000000;
int fake_store;
int fake_skin_surfaces;
int fake_viewed;
int fake_window_references;
int fake_video_gone[32];
int fake_video_gone_count;
int fake_video_shown_count;
int fake_pixels_calls;
uint8_t fake_pixels_first[4];
int fake_timestamps = 1;
static int streams_open;

// ---- AMediaFormat ------------------------------------------------------------------------------

typedef struct FormatEntry {
    char key[48];
    int32_t value;
    char text[48];
    uint8_t *bytes;
    size_t length;
} FormatEntry;

struct AMediaFormat {
    FormatEntry entries[40];
    int count;
};

static FormatEntry *entry(AMediaFormat *format, const char *name, int make)
{
    for (int index = 0; index < format->count; index++)
        if (strcmp(format->entries[index].key, name) == 0)
            return &format->entries[index];
    if (!make || format->count == 40)
        return NULL;
    FormatEntry *made = &format->entries[format->count++];
    memset(made, 0, sizeof *made);
    snprintf(made->key, sizeof made->key, "%s", name);
    return made;
}

AMediaFormat *AMediaFormat_new(void)
{
    return calloc(1, sizeof(AMediaFormat));
}

media_status_t AMediaFormat_delete(AMediaFormat *format)
{
    for (int index = 0; index < format->count; index++)
        free(format->entries[index].bytes);
    free(format);
    return AMEDIA_OK;
}

bool AMediaFormat_getInt32(AMediaFormat *format, const char *name, int32_t *out)
{
    FormatEntry *found = entry(format, name, 0);
    if (!found || found->bytes || found->text[0])
        return false;
    *out = found->value;
    return true;
}

bool AMediaFormat_getBuffer(AMediaFormat *format, const char *name, void **data, size_t *size)
{
    FormatEntry *found = entry(format, name, 0);
    if (!found || !found->bytes)
        return false;
    *data = found->bytes;
    *size = found->length;
    return true;
}

void AMediaFormat_setInt32(AMediaFormat *format, const char *name, int32_t value)
{
    FormatEntry *made = entry(format, name, 1);
    if (made)
        made->value = value;
}

void AMediaFormat_setString(AMediaFormat *format, const char *name, const char *value)
{
    FormatEntry *made = entry(format, name, 1);
    if (made)
        snprintf(made->text, sizeof made->text, "%s", value);
}

void AMediaFormat_setBuffer(AMediaFormat *format, const char *name, const void *data, size_t size)
{
    FormatEntry *made = entry(format, name, 1);
    if (!made)
        return;
    free(made->bytes);
    made->bytes = malloc(size ? size : 1);
    memcpy(made->bytes, data, size);
    made->length = size;
}

// ---- AMediaCodec ---------------------------------------------------------------------------------

#define INPUT_BYTES (64 << 10)

struct AMediaCodec {
    FakeCodec visible;
    int audio;
    uint8_t *inputs;
    uint8_t *outputs;
    size_t output_bytes;
};

static AMediaCodec *codec_make(const char *name)
{
    AMediaCodec *codec = calloc(1, sizeof *codec);
    snprintf(codec->visible.name, sizeof codec->visible.name, "%s", name);
    codec->inputs = malloc((size_t)FAKE_INPUTS * INPUT_BYTES);
    if (fake_codec_count < 64)
        fake_codecs[fake_codec_count++] = &codec->visible;
    return codec;
}

AMediaCodec *AMediaCodec_createCodecByName(const char *name)
{
    return codec_make(name);
}

AMediaCodec *AMediaCodec_createDecoderByType(const char *mime_type)
{
    char name[64];
    snprintf(name, sizeof name, "fake.by-type.%s", mime_type);
    return codec_make(name);
}

// The FakeCodec record stays readable after delete (the test reads it); the memory goes.
media_status_t AMediaCodec_delete(AMediaCodec *codec)
{
    codec->visible.deleted = 1;
    free(codec->inputs);
    free(codec->outputs);
    codec->inputs = NULL;
    codec->outputs = NULL;
    return AMEDIA_OK;
}

media_status_t AMediaCodec_configure(AMediaCodec *codec, const AMediaFormat *format, ANativeWindow *surface, AMediaCrypto *crypto, uint32_t flags)
{
    (void)crypto;
    (void)flags;
    AMediaFormat *readable = (AMediaFormat *)format;
    FormatEntry *mime = entry(readable, "mime", 0);
    if (!mime)
        return AMEDIA_ERROR_UNKNOWN;
    FakeCodec *visible = &codec->visible;
    snprintf(visible->mime, sizeof visible->mime, "%.31s", mime->text);
    codec->audio = strncmp(mime->text, "audio/", 6) == 0;
    AMediaFormat_getInt32(readable, "width", &visible->width);
    AMediaFormat_getInt32(readable, "height", &visible->height);
    visible->csd_count = 0;
    for (int index = 0; index < 3; index++) {
        char key[16];
        snprintf(key, sizeof key, "csd-%d", index);
        if (entry(readable, key, 0))
            visible->csd_count++;
    }
    visible->window = surface;
    visible->configured = 1;
    visible->reorder = codec->audio ? 0 : 2;
    codec->output_bytes = codec->audio ? 4096 : (size_t)visible->width * visible->height * 3 / 2;
    if (codec->output_bytes < 64)
        codec->output_bytes = 64;
    codec->outputs = calloc(FAKE_OUTPUTS, codec->output_bytes);
    return AMEDIA_OK;
}

media_status_t AMediaCodec_start(AMediaCodec *codec)
{
    codec->visible.started = codec->visible.configured;
    return codec->visible.started ? AMEDIA_OK : AMEDIA_ERROR_UNKNOWN;
}

media_status_t AMediaCodec_stop(AMediaCodec *codec)
{
    codec->visible.started = 0;
    return AMEDIA_OK;
}

media_status_t AMediaCodec_flush(AMediaCodec *codec)
{
    FakeCodec *visible = &codec->visible;
    visible->pending_count = 0;
    visible->end_in = 0;
    visible->end_out = 0;
    memset(visible->output_held, 0, sizeof visible->output_held);
    memset(visible->input_used, 0, sizeof visible->input_used);
    visible->flushes++;
    return AMEDIA_OK;
}

uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *codec, size_t index, size_t *out_size)
{
    if (index >= FAKE_INPUTS || !codec->visible.input_used[index])
        return NULL;
    *out_size = INPUT_BYTES;
    return codec->inputs + index * INPUT_BYTES;
}

uint8_t *AMediaCodec_getOutputBuffer(AMediaCodec *codec, size_t index, size_t *out_size)
{
    if (index >= FAKE_OUTPUTS || !codec->visible.output_held[index])
        return NULL;
    uint8_t *bytes = codec->outputs + index * codec->output_bytes;
    if (!codec->audio && codec->visible.width > 0) {
        // A grey I420 picture: Y 126 (limited range), neutral chroma.
        size_t luma = (size_t)codec->visible.width * codec->visible.height;
        memset(bytes, 126, luma);
        memset(bytes + luma, 128, codec->output_bytes - luma);
    }
    *out_size = codec->output_bytes;
    return bytes;
}

ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *codec, int64_t timeout_us)
{
    (void)timeout_us;
    if (!codec->visible.started)
        return AMEDIA_ERROR_UNKNOWN;
    if (codec->visible.inputs_blocked)
        return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    for (int index = 0; index < FAKE_INPUTS; index++) {
        if (!codec->visible.input_used[index]) {
            codec->visible.input_used[index] = 1;
            return index;
        }
    }
    return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
}

media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *codec, size_t index, off_t offset, size_t size, uint64_t time, uint32_t flags)
{
    (void)offset;
    FakeCodec *visible = &codec->visible;
    if (index >= FAKE_INPUTS || !visible->input_used[index])
        return AMEDIA_ERROR_UNKNOWN;
    visible->input_used[index] = 0;  // decoded at once: the buffer is free again
    if (visible->inputs == 0 && size > 0)
        memcpy(visible->first_input, codec->inputs + index * INPUT_BYTES, size < 16 ? size : 16);
    visible->inputs++;
    if (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
        visible->end_in = 1;
    else if (size > 0 && visible->pending_count < FAKE_PENDING)
        visible->pending[visible->pending_count++] = (int64_t)time;
    return AMEDIA_OK;
}

ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *codec, AMediaCodecBufferInfo *info, int64_t timeout_us)
{
    (void)timeout_us;
    FakeCodec *visible = &codec->visible;
    if (!visible->format_told) {
        visible->format_told = 1;
        return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED;
    }
    int ready = visible->pending_count > 0 && (visible->pending_count > visible->reorder || visible->end_in);
    int end_ready = visible->end_in && !visible->end_out && visible->pending_count == 0;
    if (!ready && !end_ready)
        return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    int slot = -1;
    for (int index = 0; index < FAKE_OUTPUTS && slot < 0; index++)
        if (!visible->output_held[index])
            slot = index;
    if (slot < 0) {
        visible->stalls++;
        return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    }
    visible->output_held[slot] = 1;
    memset(info, 0, sizeof *info);
    if (!ready) {
        visible->end_out = 1;
        info->flags = AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
        visible->output_pts[slot] = -1;
        return slot;
    }
    int earliest = 0;
    for (int index = 1; index < visible->pending_count; index++)
        if (visible->pending[index] < visible->pending[earliest])
            earliest = index;
    int64_t pts = visible->pending[earliest];
    visible->pending[earliest] = visible->pending[--visible->pending_count];
    visible->output_pts[slot] = pts;
    info->size = (int32_t)codec->output_bytes;
    info->presentationTimeUs = pts;
    return slot;
}

AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *codec)
{
    AMediaFormat *format = AMediaFormat_new();
    if (codec->audio) {
        AMediaFormat_setInt32(format, "sample-rate", 48000);
        AMediaFormat_setInt32(format, "channel-count", 2);
        AMediaFormat_setInt32(format, "pcm-encoding", 2);
        return format;
    }
    AMediaFormat_setInt32(format, "width", codec->visible.width);
    AMediaFormat_setInt32(format, "height", codec->visible.height);
    AMediaFormat_setInt32(format, "crop-left", 0);
    AMediaFormat_setInt32(format, "crop-top", 0);
    AMediaFormat_setInt32(format, "crop-right", codec->visible.width - 1);
    AMediaFormat_setInt32(format, "crop-bottom", codec->visible.height - 1);
    AMediaFormat_setInt32(format, "color-format", 19);
    AMediaFormat_setInt32(format, "stride", codec->visible.width);
    AMediaFormat_setInt32(format, "slice-height", codec->visible.height);
    return format;
}

media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *codec, size_t index, bool render)
{
    FakeCodec *visible = &codec->visible;
    if (index >= FAKE_OUTPUTS || !visible->output_held[index]) {
        visible->bad_releases++;
        return AMEDIA_ERROR_UNKNOWN;
    }
    visible->output_held[index] = 0;
    if (render && visible->window && visible->rendered_count < 256)
        visible->rendered[visible->rendered_count++] = visible->output_pts[index];
    else
        visible->released_unrendered++;
    return AMEDIA_OK;
}

// ---- the API 36 codec store, reached through dlsym --------------------------------------------------

typedef struct FakeStoreDecoder {
    const char *name;
    const char *mime;
    int32_t profiles;          // bit set of CodecProfileLevel constants; -1 any
    int32_t maximum_level;     // -1 any
    int secure;
} FakeStoreDecoder;

static const FakeStoreDecoder store[] = {
    {"c2.fake.avc.secure", "video/avc", 0xF, 0x80000, 1},
    {"c2.fake.avc", "video/avc", 0x1 | 0x2 | 0x8, 0x2000, 0},
    {"c2.fake.vp9", "video/x-vnd.on2.vp9", 0x1 | 0x4, 0x200, 0},
    {"c2.fake.opus", "audio/opus", -1, -1, 0},
    {"c2.fake.aac", "audio/mp4a-latm", -1, -1, 0},
};

static media_status_t store_find(const AMediaFormat *format, const void **info)
{
    AMediaFormat *readable = (AMediaFormat *)format;
    FormatEntry *mime = entry(readable, "mime", 0);
    int32_t profile = -1;
    int32_t level = -1;
    AMediaFormat_getInt32(readable, "profile", &profile);
    AMediaFormat_getInt32(readable, "level", &level);
    size_t start = *info ? (size_t)((const FakeStoreDecoder *)*info - store) + 1 : 0;
    for (size_t index = start; mime && index < sizeof store / sizeof store[0]; index++) {
        const FakeStoreDecoder *decoder = &store[index];
        if (strcmp(decoder->mime, mime->text) != 0)
            continue;
        if (profile >= 0 && decoder->profiles >= 0 && !(decoder->profiles & profile))
            continue;
        if (level >= 0 && decoder->maximum_level >= 0 && level > decoder->maximum_level)
            continue;
        *info = decoder;
        return AMEDIA_OK;
    }
    *info = NULL;
    return AMEDIA_ERROR_UNSUPPORTED;
}

static const char *store_name(const void *info)
{
    return ((const FakeStoreDecoder *)info)->name;
}

static int32_t store_feature_required(const void *info, const char *feature)
{
    return strcmp(feature, "secure-playback") == 0 ? ((const FakeStoreDecoder *)info)->secure : 0;
}

void *fake_dlopen(const char *file, int mode)
{
    (void)mode;
    return strcmp(file, "libmediandk.so") == 0 ? (void *)store : NULL;
}

void *fake_dlsym(void *handle, const char *symbol)
{
    if (!handle || !fake_store)
        return NULL;
    if (strcmp(symbol, "AMediaCodecStore_findNextDecoderForFormat") == 0)
        return (void *)store_find;
    if (strcmp(symbol, "AMediaCodecInfo_getCanonicalName") == 0)
        return (void *)store_name;
    if (strcmp(symbol, "AMediaCodecInfo_isFeatureRequired") == 0)
        return (void *)store_feature_required;
    return NULL;
}

int fake_clock_gettime(clockid_t clock, struct timespec *time)
{
    (void)clock;
    time->tv_sec = (time_t)(fake_now_ns / 1000000000);
    time->tv_nsec = (long)(fake_now_ns % 1000000000);
    return 0;
}

int __system_property_get(const char *name, char *value)
{
    (void)name;
    strcpy(value, "36");
    return 2;
}

// ---- AAudio -------------------------------------------------------------------------------------

struct AAudioStreamBuilderStruct {
    int32_t rate;
    int32_t channels;
    int32_t capacity;
    AAudioStream_errorCallback callback;
    void *user;
    AAudioStream_dataCallback data;
    void *data_user;
};

struct AAudioStreamStruct {
    int32_t rate;
    int32_t channels;
    int32_t capacity;
    int32_t buffer_size;
    int32_t xruns;
    aaudio_stream_state_t state;
    int64_t written;
    int64_t read;
    int64_t stamp_frame;
    int64_t stamp_time;
    int stamped;
    AAudioStream_errorCallback callback;
    void *user;
    // Callback mode: the device pulls in bursts and keeps `ahead` frames pulled past what it
    // has presented (its own buffer), as AAudio's mixer path does. written counts pulled frames.
    AAudioStream_dataCallback data;
    void *data_user;
    int32_t ahead;
    int64_t silent;                    // pulled frames that came back all zero, in whole bursts
};

aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **builder)
{
    *builder = calloc(1, sizeof **builder);
    return AAUDIO_OK;
}

const char *AAudio_convertResultToText(aaudio_result_t result)
{
    return result == AAUDIO_OK ? "AAUDIO_OK" : "AAUDIO_ERROR";
}

void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *builder, aaudio_direction_t direction)
{
    (void)builder;
    (void)direction;
}

void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *builder, int32_t sample_rate)
{
    builder->rate = sample_rate;
}

void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *builder, int32_t channels)
{
    builder->channels = channels;
}

void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *builder, aaudio_format_t format)
{
    (void)builder;
    (void)format;
}

void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *builder, aaudio_sharing_mode_t mode)
{
    (void)builder;
    (void)mode;
}

void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *builder, aaudio_performance_mode_t mode)
{
    (void)builder;
    (void)mode;
}

void AAudioStreamBuilder_setBufferCapacityInFrames(AAudioStreamBuilder *builder, int32_t frames)
{
    builder->capacity = frames;
}

void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *builder, AAudioStream_errorCallback callback, void *user_data)
{
    builder->callback = callback;
    builder->user = user_data;
}

void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *builder, AAudioStream_dataCallback callback, void *user_data)
{
    builder->data = callback;
    builder->data_user = user_data;
}

aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *builder, AAudioStream **stream)
{
    AAudioStream *made = calloc(1, sizeof *made);
    made->rate = builder->rate;
    made->channels = builder->channels;
    made->capacity = builder->capacity > 0 ? builder->capacity : 4800;
    made->state = AAUDIO_STREAM_STATE_OPEN;
    made->callback = builder->callback;
    made->user = builder->user;
    made->data = builder->data;
    made->data_user = builder->data_user;
    made->ahead = FAKE_AUDIO_BURST * 2;
    *stream = made;
    streams_open++;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *builder)
{
    free(builder);
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_close(AAudioStream *stream)
{
    free(stream);
    streams_open--;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_requestStart(AAudioStream *stream)
{
    stream->state = AAUDIO_STREAM_STATE_STARTED;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_requestPause(AAudioStream *stream)
{
    if (stream->state != AAUDIO_STREAM_STATE_STARTED)
        return AAUDIO_ERROR_INVALID_STATE;
    stream->state = AAUDIO_STREAM_STATE_PAUSED;
    return AAUDIO_OK;
}

// As AAudio documents: only a paused stream flushes, and the counters may move up; its legacy
// path moves frames read up to frames written, which is what this does.
aaudio_result_t AAudioStream_requestStop(AAudioStream *stream)
{
    stream->state = AAUDIO_STREAM_STATE_STOPPED;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_requestFlush(AAudioStream *stream)
{
    if (stream->state != AAUDIO_STREAM_STATE_PAUSED)
        return AAUDIO_ERROR_INVALID_STATE;
    stream->read = stream->written;
    stream->state = AAUDIO_STREAM_STATE_FLUSHED;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *stream, aaudio_stream_state_t input, aaudio_stream_state_t *next, int64_t timeout_ns)
{
    (void)input;
    (void)timeout_ns;
    *next = stream->state;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_write(AAudioStream *stream, const void *buffer, int32_t frames, int64_t timeout_ns)
{
    (void)buffer;
    (void)timeout_ns;
    if (stream->data)
        return AAUDIO_ERROR_INVALID_STATE;  // AAudio: no writes to a stream with a data callback
    int64_t room = stream->capacity - (stream->written - stream->read);
    int64_t taken = frames < room ? frames : room;
    if (taken < 0)
        taken = 0;
    stream->written += taken;
    return (aaudio_result_t)taken;
}

int32_t AAudioStream_getSampleRate(AAudioStream *stream)
{
    return stream->rate;
}

int32_t AAudioStream_getChannelCount(AAudioStream *stream)
{
    return stream->channels;
}

int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *stream)
{
    return stream->capacity;
}

aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *stream, int32_t frames)
{
    stream->buffer_size = frames < stream->capacity ? frames : stream->capacity;
    return stream->buffer_size;
}

int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *stream)
{
    return stream->buffer_size;
}

int32_t AAudioStream_getXRunCount(AAudioStream *stream)
{
    return stream->xruns;
}

int64_t AAudioStream_getFramesWritten(AAudioStream *stream)
{
    return stream->written;
}

int64_t AAudioStream_getFramesRead(AAudioStream *stream)
{
    return stream->read;
}

aaudio_result_t AAudioStream_getTimestamp(AAudioStream *stream, int32_t clock, int64_t *frame_position, int64_t *time_ns)
{
    (void)clock;
    if (!fake_timestamps || !stream->stamped || stream->state != AAUDIO_STREAM_STATE_STARTED)
        return AAUDIO_ERROR_INVALID_STATE;
    *frame_position = stream->stamp_frame;
    *time_ns = stream->stamp_time;
    return AAUDIO_OK;
}

void fake_audio_play(void *opaque, int64_t frames)
{
    AAudioStream *stream = opaque;
    if (stream->state != AAUDIO_STREAM_STATE_STARTED)
        return;
    if (stream->data) {
        // Pull bursts until the device holds `ahead` past what it presents after this.
        static float burst[FAKE_AUDIO_BURST * 8];
        while (stream->written < stream->read + frames + stream->ahead) {
            stream->data(stream, stream->data_user, burst, FAKE_AUDIO_BURST);
            int silent = 1;
            for (int index = 0; index < FAKE_AUDIO_BURST * stream->channels && silent; index++)
                silent = burst[index] == 0.0f;
            stream->silent += silent ? FAKE_AUDIO_BURST : 0;
            stream->written += FAKE_AUDIO_BURST;
        }
    }
    int64_t held = stream->written - stream->read;
    if (frames > held)
        stream->xruns++;  // the device wanted more than was there: an underrun, as AAudio counts them
    stream->read += frames < held ? frames : held;
    stream->stamp_frame = stream->read;
    stream->stamp_time = fake_now_ns;
    stream->stamped = 1;
}

void fake_audio_disconnect(void *opaque)
{
    AAudioStream *stream = opaque;
    stream->callback(stream, stream->user, AAUDIO_ERROR_DISCONNECTED);
}

int fake_audio_streams_open(void)
{
    return streams_open;
}

int64_t fake_audio_silent(void *opaque)
{
    return ((AAudioStream *)opaque)->silent;
}

void fake_audio_set_ahead(void *opaque, int32_t frames)
{
    ((AAudioStream *)opaque)->ahead = frames;
}

// ---- ANativeWindow over the skin's Surface ------------------------------------------------------------

struct ANativeWindow {
    int references;
};

ANativeWindow *ANativeWindow_fromSurface(JNIEnv *env, jobject surface)
{
    (void)env;
    if (!surface)
        return NULL;
    ANativeWindow *window = calloc(1, sizeof *window);
    window->references = 1;
    fake_window_references++;
    return window;
}

void ANativeWindow_release(ANativeWindow *window)
{
    fake_window_references--;
    if (--window->references == 0)
        free(window);
}

// ---- JNI: the skin's video methods ----------------------------------------------------------------------

static int method_tokens[4];
static int class_token;
static int surface_tokens[64];
static int skin_token;
static uint8_t *direct_address;

static jclass JNICALL fake_GetObjectClass(JNIEnv *env, jobject object)
{
    (void)env;
    (void)object;
    return (jclass)&class_token;
}

static jmethodID JNICALL fake_GetMethodID(JNIEnv *env, jclass type, const char *name, const char *signature)
{
    (void)env;
    (void)type;
    if (strcmp(name, "videoSurface") == 0 && strcmp(signature, "(I)Ljava/lang/Object;") == 0)
        return (jmethodID)&method_tokens[0];
    if (strcmp(name, "videoShown") == 0 && strcmp(signature, "(III)Z") == 0)
        return (jmethodID)&method_tokens[1];
    if (strcmp(name, "videoGone") == 0 && strcmp(signature, "(I)V") == 0)
        return (jmethodID)&method_tokens[2];
    if (strcmp(name, "videoPixels") == 0 && strcmp(signature, "(ILjava/nio/ByteBuffer;II)V") == 0)
        return (jmethodID)&method_tokens[3];
    return NULL;
}

static jboolean JNICALL fake_ExceptionCheck(JNIEnv *env)
{
    (void)env;
    return JNI_FALSE;
}

static void JNICALL fake_ExceptionClear(JNIEnv *env)
{
    (void)env;
}

static void JNICALL fake_DeleteLocalRef(JNIEnv *env, jobject object)
{
    (void)env;
    (void)object;
}

static jclass JNICALL fake_FindClass(JNIEnv *env, const char *name)
{
    (void)env;
    (void)name;
    return NULL;  // no framework classes on the host: below API 36 the answer is "type only"
}

static jobject JNICALL fake_CallObjectMethod(JNIEnv *env, jobject object, jmethodID method, ...)
{
    (void)env;
    (void)object;
    if (method != (jmethodID)&method_tokens[0])
        return NULL;
    va_list arguments;
    va_start(arguments, method);
    int surface = va_arg(arguments, int);
    va_end(arguments);
    return fake_skin_surfaces ? (jobject)&surface_tokens[surface & 63] : NULL;
}

static jboolean JNICALL fake_CallBooleanMethod(JNIEnv *env, jobject object, jmethodID method, ...)
{
    (void)env;
    (void)object;
    if (method != (jmethodID)&method_tokens[1])
        return JNI_FALSE;
    fake_video_shown_count++;
    return fake_viewed ? JNI_TRUE : JNI_FALSE;
}

static void JNICALL fake_CallVoidMethod(JNIEnv *env, jobject object, jmethodID method, ...)
{
    (void)env;
    (void)object;
    va_list arguments;
    va_start(arguments, method);
    if (method == (jmethodID)&method_tokens[2]) {
        int surface = va_arg(arguments, int);
        if (fake_video_gone_count < 32)
            fake_video_gone[fake_video_gone_count++] = surface;
    } else if (method == (jmethodID)&method_tokens[3]) {
        (void)va_arg(arguments, int);
        jobject buffer = va_arg(arguments, jobject);
        fake_pixels_calls++;
        if ((uint8_t *)buffer == direct_address && direct_address)
            memcpy(fake_pixels_first, direct_address, 4);
    }
    va_end(arguments);
}

static jobject JNICALL fake_NewDirectByteBuffer(JNIEnv *env, void *address, jlong capacity)
{
    (void)env;
    (void)capacity;
    direct_address = address;
    return (jobject)address;
}

static struct JNINativeInterface_ jni_table;
static JNIEnv jni_env;
static struct JNIInvokeInterface_ vm_table;
static JavaVM vm_value;

static jint JNICALL fake_GetEnv(JavaVM *vm, void **environment, jint version)
{
    (void)vm;
    (void)version;
    *environment = &jni_env;
    return JNI_OK;
}

JavaVM *fake_vm;
JNIEnv *fake_env;
jobject fake_skin;

void fake_ndk_reset(void)
{
    // Codec records outlive AMediaCodec_delete (the test reads them after a close); they go here.
    // visible is the first member, so its address is the codec's.
    for (int index = 0; index < fake_codec_count; index++) {
        free(fake_codecs[index]);
        fake_codecs[index] = NULL;
    }
    fake_codec_count = 0;
    fake_now_ns = 1000000000;
    fake_store = 1;
    fake_skin_surfaces = 1;
    fake_viewed = 1;
    fake_window_references = 0;
    fake_video_gone_count = 0;
    fake_video_shown_count = 0;
    fake_pixels_calls = 0;
    fake_timestamps = 1;
    memset(&jni_table, 0, sizeof jni_table);
    jni_table.GetObjectClass = fake_GetObjectClass;
    jni_table.GetMethodID = fake_GetMethodID;
    jni_table.ExceptionCheck = fake_ExceptionCheck;
    jni_table.ExceptionClear = fake_ExceptionClear;
    jni_table.DeleteLocalRef = fake_DeleteLocalRef;
    jni_table.FindClass = fake_FindClass;
    jni_table.CallObjectMethod = fake_CallObjectMethod;
    jni_table.CallBooleanMethod = fake_CallBooleanMethod;
    jni_table.CallVoidMethod = fake_CallVoidMethod;
    jni_table.NewDirectByteBuffer = fake_NewDirectByteBuffer;
    jni_env = &jni_table;
    memset(&vm_table, 0, sizeof vm_table);
    vm_table.GetEnv = fake_GetEnv;
    vm_value = &vm_table;
    fake_vm = &vm_value;
    fake_env = &jni_env;
    fake_skin = (jobject)&skin_token;
}
