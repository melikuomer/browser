// The phone's media platform (#91); media_android.h has the contract, the threads and the
// lifetimes, NOTES.md "#91" the decisions. Built for Android only (scripts/build.sh).
#include <aaudio/AAudio.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>

#include "media_android.h"

// Functions above the library's API level (minSdk 26), looked up with dlsym and NULL on a
// phone below their level. Prototypes as in NdkMediaCodecStore.h and NdkMediaCodecInfo.h
// (API 36); AMediaCodecInfo stays opaque here.
typedef media_status_t (*FindNextDecoder)(const AMediaFormat *format, const void **info);
typedef const char *(*InfoName)(const void *info);
typedef int32_t (*InfoFeatureRequired)(const void *info, const char *feature);

#define COLOR_FORMAT_FLEXIBLE 0x7F420888  // MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible
#define VIDEO_INPUT_MINIMUM (1u << 20)
#define VIDEO_INPUT_MAXIMUM (16u << 20)  // media.h's largest frame
#define AUDIO_INPUT_BYTES (64u << 10)
#define TIMESTAMP_REACH_NS 200000000     // an AAudio timestamp is extrapolated at most this far

static JNIEnv *environment(AndroidMedia *media)
{
    JNIEnv *env = NULL;
    if (!media->vm || (*media->vm)->GetEnv(media->vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK)
        return NULL;
    return env;
}

static int clear_exception(JNIEnv *env)
{
    if (!(*env)->ExceptionCheck(env))
        return 0;
    (*env)->ExceptionClear(env);
    return 1;
}

static int64_t monotonic_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

static void set_error(AndroidMedia *media, const char *text)
{
    snprintf(media->last_error, sizeof media->last_error, "%s", text);
}

// ---- setup -----------------------------------------------------------------------------------------

void android_media_init(AndroidMedia *media, JNIEnv *env, JavaVM *vm, jobject skin)
{
    memset(media, 0, sizeof *media);
    media->vm = vm;
    media->skin = skin;
    jclass type = (*env)->GetObjectClass(env, skin);
    media->video_surface = (*env)->GetMethodID(env, type, "videoSurface", "(I)Ljava/lang/Object;");
    clear_exception(env);
    media->video_shown = (*env)->GetMethodID(env, type, "videoShown", "(III)Z");
    clear_exception(env);
    media->video_gone = (*env)->GetMethodID(env, type, "videoGone", "(I)V");
    clear_exception(env);
    media->video_pixels = (*env)->GetMethodID(env, type, "videoPixels", "(ILjava/nio/ByteBuffer;II)V");
    clear_exception(env);
    (*env)->DeleteLocalRef(env, type);
    char sdk[PROP_VALUE_MAX];
    sdk[0] = 0;
    __system_property_get("ro.build.version.sdk", sdk);
    media->api_level = atoi(sdk);
    // Android 16's codec store answers "which decoder takes this format" from C. The library is
    // already loaded (this .so links it), so dlopen only finds it.
    void *library = dlopen("libmediandk.so", RTLD_NOW);
    if (library) {
        media->store_find_decoder = dlsym(library, "AMediaCodecStore_findNextDecoderForFormat");
        media->info_name = dlsym(library, "AMediaCodecInfo_getCanonicalName");
        media->info_feature_required = dlsym(library, "AMediaCodecInfo_isFeatureRequired");
    }
    if (media->store_find_decoder && media->info_name)
        return;
    media->store_find_decoder = NULL;
    // Below 36 the same question goes to MediaCodecList.findDecoderForFormat over JNI: the
    // framework's own answer, profile and level included, with no Java of ours in between.
    jclass list_class = (*env)->FindClass(env, "android/media/MediaCodecList");
    jclass format_class = list_class ? (*env)->FindClass(env, "android/media/MediaFormat") : NULL;
    if (!list_class || !format_class) {
        clear_exception(env);
        return;
    }
    jmethodID list_new = (*env)->GetMethodID(env, list_class, "<init>", "(I)V");
    media->list_find_decoder = (*env)->GetMethodID(env, list_class, "findDecoderForFormat", "(Landroid/media/MediaFormat;)Ljava/lang/String;");
    media->format_new = (*env)->GetMethodID(env, format_class, "<init>", "()V");
    media->format_set_string = (*env)->GetMethodID(env, format_class, "setString", "(Ljava/lang/String;Ljava/lang/String;)V");
    media->format_set_integer = (*env)->GetMethodID(env, format_class, "setInteger", "(Ljava/lang/String;I)V");
    if (clear_exception(env) || !list_new || !media->list_find_decoder || !media->format_new || !media->format_set_string ||
        !media->format_set_integer) {
        (*env)->DeleteLocalRef(env, list_class);
        (*env)->DeleteLocalRef(env, format_class);
        return;
    }
    jobject list = (*env)->NewObject(env, list_class, list_new, (jint)0);  // REGULAR_CODECS
    if (!clear_exception(env) && list) {
        media->codec_list = (*env)->NewGlobalRef(env, list);
        media->format_class = (*env)->NewGlobalRef(env, format_class);
    }
    if (list)
        (*env)->DeleteLocalRef(env, list);
    (*env)->DeleteLocalRef(env, list_class);
    (*env)->DeleteLocalRef(env, format_class);
}

// The name of a decoder that takes this format, "" when none does. width and height 0: any size.
static void find_decoder(AndroidMedia *media, const MediacodecType *type, uint32_t width, uint32_t height, char *name, size_t capacity)
{
    name[0] = 0;
    if (media->store_find_decoder) {
        AMediaFormat *format = AMediaFormat_new();
        AMediaFormat_setString(format, "mime", type->mime);
        if (type->profile >= 0)
            AMediaFormat_setInt32(format, "profile", type->profile);
        if (type->level >= 0)
            AMediaFormat_setInt32(format, "level", type->level);
        if (width > 0 && height > 0) {
            AMediaFormat_setInt32(format, "width", (int32_t)width);
            AMediaFormat_setInt32(format, "height", (int32_t)height);
        }
        const void *info = NULL;
        // Secure-only decoders need a protected surface and encrypted input: never ours.
        for (int step = 0; step < 64; step++) {
            if (((FindNextDecoder)media->store_find_decoder)(format, &info) != AMEDIA_OK || !info)
                break;
            if (media->info_feature_required && ((InfoFeatureRequired)media->info_feature_required)(info, "secure-playback") == 1)
                continue;
            const char *found = ((InfoName)media->info_name)(info);
            if (found && found[0]) {
                snprintf(name, capacity, "%s", found);
                break;
            }
        }
        AMediaFormat_delete(format);
        return;
    }
    JNIEnv *env = environment(media);
    if (!env || !media->codec_list)
        return;
    jobject format = (*env)->NewObject(env, media->format_class, media->format_new);
    jstring mime_key = (*env)->NewStringUTF(env, "mime");
    jstring mime = (*env)->NewStringUTF(env, type->mime);
    if (clear_exception(env) || !format || !mime_key || !mime) {
        // The core thread stays inside one native call for long: local references go back now.
        if (format)
            (*env)->DeleteLocalRef(env, format);
        if (mime_key)
            (*env)->DeleteLocalRef(env, mime_key);
        if (mime)
            (*env)->DeleteLocalRef(env, mime);
        return;
    }
    (*env)->CallVoidMethod(env, format, media->format_set_string, mime_key, mime);
    const char *keys[4] = {"profile", "level", "width", "height"};
    int32_t values[4] = {type->profile, type->level, width > 0 && height > 0 ? (int32_t)width : -1, width > 0 && height > 0 ? (int32_t)height : -1};
    for (int index = 0; index < 4; index++) {
        if (values[index] < 0)
            continue;
        jstring key = (*env)->NewStringUTF(env, keys[index]);
        if (key) {
            (*env)->CallVoidMethod(env, format, media->format_set_integer, key, (jint)values[index]);
            (*env)->DeleteLocalRef(env, key);
        }
    }
    jstring found = (*env)->CallObjectMethod(env, media->codec_list, media->list_find_decoder, format);
    if (clear_exception(env))
        found = NULL;
    if (found) {
        const char *chars = (*env)->GetStringUTFChars(env, found, NULL);
        if (chars) {
            snprintf(name, capacity, "%s", chars);
            (*env)->ReleaseStringUTFChars(env, found, chars);
        }
        (*env)->DeleteLocalRef(env, found);
    }
    (*env)->DeleteLocalRef(env, format);
    (*env)->DeleteLocalRef(env, mime_key);
    (*env)->DeleteLocalRef(env, mime);
}

int android_media_supports(AndroidMedia *media, const char *codec)
{
    MediacodecType type;
    if (mediacodec_type(codec, &type) < 0)
        return 0;
    char name[96];
    find_decoder(media, &type, 0, 0, name, sizeof name);
    return name[0] != 0;
}

// ---- surfaces -----------------------------------------------------------------------------------

static AndroidSurface *surface_of(AndroidMedia *media, uint32_t id)
{
    if (id == 0)
        return NULL;
    for (uint32_t index = 0; index < ANDROID_MEDIA_SURFACES; index++)
        if (media->surfaces[index].id == id)
            return &media->surfaces[index];
    return NULL;
}

static void skin_video_gone(AndroidMedia *media, uint32_t id)
{
    JNIEnv *env = environment(media);
    if (!env || !media->video_gone)
        return;
    (*env)->CallVoidMethod(env, media->skin, media->video_gone, (jint)id);
    clear_exception(env);
}

// The window a decoder for surface `id` renders into: the slot's, or a new one over the
// Surface the skin makes now. NULL when the skin gives none (then video comes out as bytes).
static AndroidSurface *surface_for(AndroidMedia *media, uint32_t id, char *why, size_t capacity)
{
    AndroidSurface *slot = surface_of(media, id);
    if (slot) {
        slot->gone = 0;
        return slot;
    }
    for (uint32_t index = 0; index < ANDROID_MEDIA_SURFACES && !slot; index++)
        if (media->surfaces[index].id == 0)
            slot = &media->surfaces[index];
    JNIEnv *env = environment(media);
    if (!slot || !env || !media->video_surface) {
        snprintf(why, capacity, "bytes: %s", !slot ? "every surface slot is in use" : "no JNI to the skin");
        return NULL;
    }
    jobject surface = (*env)->CallObjectMethod(env, media->skin, media->video_surface, (jint)id);
    if (clear_exception(env))
        surface = NULL;
    if (!surface) {
        snprintf(why, capacity, "bytes: the skin gave no surface");
        return NULL;
    }
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    (*env)->DeleteLocalRef(env, surface);
    if (!window) {
        snprintf(why, capacity, "bytes: the skin's Surface has no native window");
        skin_video_gone(media, id);
        return NULL;
    }
    memset(slot, 0, sizeof *slot);
    slot->id = id;
    slot->window = window;
    media->surfaces_made++;
    return slot;
}

// A slot no decoder renders into goes once the core said the surface is gone, or right away
// when nothing was ever rendered into it (the core then never says so: it showed nothing).
static void surface_release_if_done(AndroidMedia *media, AndroidSurface *slot)
{
    if (slot->decoders > 0 || (!slot->gone && slot->pictures > 0))
        return;
    uint32_t id = slot->id;
    ANativeWindow_release(slot->window);
    memset(slot, 0, sizeof *slot);
    media->surfaces_released++;
    skin_video_gone(media, id);
}

// ---- decoders ----------------------------------------------------------------------------------------

static AndroidDecoder *decoder_of(AndroidMedia *media, uint64_t handle)
{
    if (handle == 0 || handle > ANDROID_MEDIA_DECODERS || !media->decoders[handle - 1].codec)
        return NULL;
    return &media->decoders[handle - 1];
}

// What the output format says about the pictures or the PCM coming out.
static void read_output_format(AndroidDecoder *decoder)
{
    AMediaFormat *format = AMediaCodec_getOutputFormat(decoder->codec);
    if (!format)
        return;
    if (decoder->kind == MEDIACODEC_KIND_VIDEO) {
        int32_t width = 0;
        int32_t height = 0;
        AMediaFormat_getInt32(format, "width", &width);
        AMediaFormat_getInt32(format, "height", &height);
        int32_t left = 0;
        int32_t top = 0;
        int32_t right = width - 1;
        int32_t bottom = height - 1;
        int cropped = AMediaFormat_getInt32(format, "crop-left", &left) && AMediaFormat_getInt32(format, "crop-top", &top) &&
                      AMediaFormat_getInt32(format, "crop-right", &right) && AMediaFormat_getInt32(format, "crop-bottom", &bottom);
        if (!cropped || left < 0 || top < 0 || right < left || bottom < top) {
            left = 0;
            top = 0;
            right = width - 1;
            bottom = height - 1;
        }
        if (width > 0 && height > 0) {
            decoder->crop_left = (uint32_t)left;
            decoder->crop_top = (uint32_t)top;
            decoder->width = (uint32_t)(right - left + 1);
            decoder->height = (uint32_t)(bottom - top + 1);
        }
        int32_t standard = 0;
        int32_t range = 0;
        AMediaFormat_getInt32(format, "color-standard", &standard);
        AMediaFormat_getInt32(format, "color-range", &range);
        // MediaFormat.COLOR_STANDARD_BT709 1, BT601_PAL 2, BT601_NTSC 4, BT2020 6; with none
        // given, HD is BT.709 and SD BT.601, as players assume.
        if (standard == 1)
            decoder->matrix = MEDIACODEC_MATRIX_BT709;
        else if (standard == 2 || standard == 4)
            decoder->matrix = MEDIACODEC_MATRIX_BT601;
        else if (standard == 6)
            decoder->matrix = MEDIACODEC_MATRIX_BT2020;
        else
            decoder->matrix = decoder->height >= 720 ? MEDIACODEC_MATRIX_BT709 : MEDIACODEC_MATRIX_BT601;
        decoder->full_range = range == 1;
        if (!decoder->surface) {
            void *image = NULL;
            size_t image_length = 0;
            int32_t stride = 0;
            int32_t slice_height = 0;
            int32_t color_format = 0;
            AMediaFormat_getInt32(format, "stride", &stride);
            AMediaFormat_getInt32(format, "slice-height", &slice_height);
            AMediaFormat_getInt32(format, "color-format", &color_format);
            decoder->color_format = color_format;
            decoder->have_picture = 0;
            if (AMediaFormat_getBuffer(format, "image-data", &image, &image_length) &&
                mediacodec_picture_from_image(image, image_length, &decoder->picture) == 0)
                decoder->have_picture = 1;
            else if (width > 0 && height > 0 &&
                     mediacodec_picture_from_color_format(color_format, (uint32_t)width, (uint32_t)height, stride > 0 ? (uint32_t)stride : 0,
                                                          slice_height > 0 ? (uint32_t)slice_height : 0, &decoder->picture) == 0)
                decoder->have_picture = 1;
        }
    } else {
        int32_t rate = 0;
        int32_t channels = 0;
        int32_t encoding = MEDIACODEC_PCM_16BIT;
        if (AMediaFormat_getInt32(format, "sample-rate", &rate) && rate > 0)
            decoder->sample_rate = (uint32_t)rate;
        if (AMediaFormat_getInt32(format, "channel-count", &channels) && channels > 0)
            decoder->channels = (uint32_t)channels;
        AMediaFormat_getInt32(format, "pcm-encoding", &encoding);
        decoder->pcm_encoding = encoding;
    }
    AMediaFormat_delete(format);
}

uint64_t android_media_decoder_open(AndroidMedia *media, const PlatformMediaConfig *config)
{
    AndroidDecoder *decoder = NULL;
    for (uint32_t index = 0; index < ANDROID_MEDIA_DECODERS && !decoder; index++)
        if (!media->decoders[index].codec)
            decoder = &media->decoders[index];
    if (!decoder) {
        set_error(media, "every decoder slot is in use");
        return 0;
    }
    char text[256];
    MediacodecType type;
    if (mediacodec_type(config->codec, &type) < 0) {
        snprintf(text, sizeof text, "MediaCodec has no type for %s", config->codec);
        set_error(media, text);
        return 0;
    }
    size_t storage_bytes = MEDIACODEC_SETUP_STORAGE(config->extra_length);
    uint8_t *storage = malloc(storage_bytes);
    MediacodecSetup setup;
    if (!storage || mediacodec_setup(config->codec, config->extra, config->extra_length, config->codec_delay_us, storage, storage_bytes, &setup) < 0) {
        free(storage);
        snprintf(text, sizeof text, "%s: the codec configuration record is malformed", config->codec);
        set_error(media, text);
        return 0;
    }
    int video = type.kind == MEDIACODEC_KIND_VIDEO;
    // MediaCodec wants a size for video; the container's, else a guess the stream corrects.
    uint32_t width = config->width > 0 ? config->width : 640;
    uint32_t height = config->height > 0 ? config->height : 360;
    char name[96];
    find_decoder(media, &type, video ? width : 0, video ? height : 0, name, sizeof name);
    AMediaCodec *codec = name[0] ? AMediaCodec_createCodecByName(name) : NULL;
    if (!codec) {
        // No decoder claims this exact format (or the store could not say): let the platform
        // pick by type, and let configure decide.
        codec = AMediaCodec_createDecoderByType(type.mime);
        snprintf(name, sizeof name, "(first decoder for %s)", type.mime);
    }
    if (!codec) {
        free(storage);
        snprintf(text, sizeof text, "no decoder for %s (%s)", config->codec, type.mime);
        set_error(media, text);
        return 0;
    }
    AMediaFormat *format = AMediaFormat_new();
    AMediaFormat_setString(format, "mime", type.mime);
    if (video) {
        AMediaFormat_setInt32(format, "width", (int32_t)width);
        AMediaFormat_setInt32(format, "height", (int32_t)height);
        uint64_t input = (uint64_t)width * height;
        input = input < VIDEO_INPUT_MINIMUM ? VIDEO_INPUT_MINIMUM : input > VIDEO_INPUT_MAXIMUM ? VIDEO_INPUT_MAXIMUM : input;
        AMediaFormat_setInt32(format, "max-input-size", (int32_t)input);
        AMediaFormat_setInt32(format, "priority", 0);  // realtime: playback, not a transcode
    } else {
        AMediaFormat_setInt32(format, "sample-rate", (int32_t)(config->sample_rate > 0 ? config->sample_rate : 48000));
        AMediaFormat_setInt32(format, "channel-count", (int32_t)(config->channels > 0 ? config->channels : 2));
        AMediaFormat_setInt32(format, "max-input-size", (int32_t)AUDIO_INPUT_BYTES);
        AMediaFormat_setInt32(format, "is-adts", 0);
        // Stereo out (multichannel AAC is mixed down by the decoder; others here, in output).
        AMediaFormat_setInt32(format, "max-output-channel_count", 2);
        AMediaFormat_setInt32(format, "aac-max-output-channel_count", 2);
    }
    for (uint32_t index = 0; index < setup.csd_count; index++) {
        char key[16];
        snprintf(key, sizeof key, "csd-%u", index);
        AMediaFormat_setBuffer(format, key, setup.csd[index], setup.csd_length[index]);
    }
    free(storage);
    memset(decoder, 0, sizeof *decoder);
    AndroidSurface *surface = NULL;
    snprintf(decoder->mode, sizeof decoder->mode, "%s", video ? "bytes" : "PCM");
    if (video && config->surface)
        surface = surface_for(media, config->surface, decoder->mode, sizeof decoder->mode);
    media_status_t status = AMEDIA_ERROR_UNKNOWN;
    if (surface) {
        status = AMediaCodec_configure(codec, format, surface->window, NULL, 0);
        if (status == AMEDIA_OK) {
            snprintf(decoder->mode, sizeof decoder->mode, "surface %u", config->surface);
        } else {
            // Start over without the window: a codec that failed configure is not trusted again.
            snprintf(decoder->mode, sizeof decoder->mode, "bytes: configure on the surface failed (%d)", (int)status);
            AMediaCodec_delete(codec);
            codec = name[0] == '(' ? AMediaCodec_createDecoderByType(type.mime) : AMediaCodec_createCodecByName(name);
            surface_release_if_done(media, surface);
            surface = NULL;
        }
    }
    if (codec && !surface) {
        if (video)
            AMediaFormat_setInt32(format, "color-format", COLOR_FORMAT_FLEXIBLE);
        status = AMediaCodec_configure(codec, format, NULL, NULL, 0);
    }
    AMediaFormat_delete(format);
    if (codec && status == AMEDIA_OK)
        status = AMediaCodec_start(codec);
    if (!codec || status != AMEDIA_OK) {
        if (codec)
            AMediaCodec_delete(codec);
        if (surface)
            surface_release_if_done(media, surface);
        snprintf(text, sizeof text, "%s: %s would not start (%d)", config->codec, name, (int)status);
        set_error(media, text);
        memset(decoder, 0, sizeof *decoder);
        return 0;
    }
    decoder->codec = codec;
    decoder->kind = type.kind;
    decoder->surface = surface ? config->surface : 0;
    decoder->nal_length_size = setup.nal_length_size;
    snprintf(decoder->name, sizeof decoder->name, "%s", name);
    decoder->sample_rate = config->sample_rate > 0 ? config->sample_rate : 48000;
    decoder->channels = config->channels > 0 ? config->channels : 2;
    decoder->pcm_encoding = MEDIACODEC_PCM_16BIT;
    decoder->width = config->width;
    decoder->height = config->height;
    if (surface)
        surface->decoders++;
    media->decoders_opened++;
    return (uint64_t)(decoder - media->decoders) + 1;
}

// End of stream as an empty input buffer; 0 when one was free to carry it.
static int queue_end(AndroidDecoder *decoder)
{
    ssize_t index = AMediaCodec_dequeueInputBuffer(decoder->codec, 0);
    if (index < 0)
        return -1;
    AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
    decoder->end_queued = 1;
    decoder->end_pending = 0;
    return 0;
}

int android_media_decoder_feed(AndroidMedia *media, uint64_t handle, const PlatformMediaSample *sample)
{
    AndroidDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return -1;
    if (!sample) {
        // The core does not retry the end (it counts it fed), so a full queue keeps it pending
        // for the next output call.
        if (!decoder->end_queued && queue_end(decoder) < 0)
            decoder->end_pending = 1;
        return 0;
    }
    ssize_t index = AMediaCodec_dequeueInputBuffer(decoder->codec, 0);
    if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
        return 1;
    if (index < 0) {
        char text[256];
        snprintf(text, sizeof text, "%s: dequeueInputBuffer failed (%zd)", decoder->name, index);
        set_error(media, text);
        return -1;
    }
    size_t capacity = 0;
    uint8_t *buffer = AMediaCodec_getInputBuffer(decoder->codec, (size_t)index, &capacity);
    long length;
    if (!buffer)
        length = -1;
    else if (decoder->nal_length_size)
        length = mediacodec_annexb(sample->bytes, sample->length, decoder->nal_length_size, buffer, capacity);
    else if (sample->length <= capacity)
        length = (long)sample->length;
    else
        length = -1;
    if (length < 0) {
        // Hand the buffer back empty so the codec does not lose it, then report the sample.
        AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, 0, (uint64_t)sample->pts_us, 0);
        char text[256];
        snprintf(text, sizeof text, "%s: a sample of %zu bytes is malformed or larger than the %zu-byte input buffer", decoder->name, sample->length,
                 capacity);
        set_error(media, text);
        return -1;
    }
    if (!decoder->nal_length_size)
        memcpy(buffer, sample->bytes, (size_t)length);
    // The time goes in as the signed microseconds it is (an edit list can make it negative).
    AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, (size_t)length, (uint64_t)sample->pts_us, 0);
    decoder->samples++;
    return 0;
}

// slot (8 bits) | serial (24 bits) | buffer index + 1 (32 bits). A buffer index is reused by the
// codec as soon as it is handed back; the serial is not (for 16 M outputs).
static uint64_t surface_handle(AndroidMedia *media, AndroidDecoder *decoder, int32_t buffer, uint32_t serial)
{
    uint64_t slot = (uint64_t)(decoder - media->decoders) + 1;
    return slot | (uint64_t)(serial & 0xFFFFFF) << 8 | (uint64_t)(uint32_t)(buffer + 1) << 32;
}

int android_media_decoder_output(AndroidMedia *media, uint64_t handle, PlatformMediaOutput *output)
{
    AndroidDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return -1;
    if (decoder->end_pending)
        queue_end(decoder);
    if (decoder->end_out)
        return 2;
    char text[256];
    for (int attempt = 0; attempt < 8; attempt++) {
        AMediaCodecBufferInfo info;
        ssize_t index = AMediaCodec_dequeueOutputBuffer(decoder->codec, &info, 0);
        if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
            return 0;
        if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            read_output_format(decoder);
            continue;
        }
        if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
            continue;
        if (index < 0) {
            snprintf(text, sizeof text, "%s: dequeueOutputBuffer failed (%zd)", decoder->name, index);
            set_error(media, text);
            return -1;
        }
        int end = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        if ((info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) || (end && info.size <= 0)) {
            AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)index, false);
            if (end) {
                decoder->end_out = 1;
                return 2;
            }
            continue;
        }
        memset(output, 0, sizeof *output);
        output->pts_us = info.presentationTimeUs;
        if (decoder->kind == MEDIACODEC_KIND_VIDEO && decoder->surface) {
            if (decoder->width == 0)
                read_output_format(decoder);
            // Never more than the core can be holding (platform.h): the oldest goes unrendered.
            if (decoder->held_count == PLATFORM_MEDIA_HELD_FRAMES) {
                AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)decoder->held[0], false);
                memmove(decoder->held, decoder->held + 1, (PLATFORM_MEDIA_HELD_FRAMES - 1) * sizeof decoder->held[0]);
                memmove(decoder->held_serial, decoder->held_serial + 1, (PLATFORM_MEDIA_HELD_FRAMES - 1) * sizeof decoder->held_serial[0]);
                decoder->held_count--;
                media->pictures_dropped++;
                media->pictures_over_limit++;
            }
            uint32_t serial = ++decoder->serial & 0xFFFFFF;
            decoder->held[decoder->held_count] = (int32_t)index;
            decoder->held_serial[decoder->held_count] = serial;
            decoder->held_count++;
            output->surface = surface_handle(media, decoder, (int32_t)index, serial);
            output->width = decoder->width;
            output->height = decoder->height;
            decoder->end_out = end;
            decoder->outputs++;
            return 1;
        }
        size_t size = 0;
        uint8_t *bytes = AMediaCodec_getOutputBuffer(decoder->codec, (size_t)index, &size);
        if (!bytes || info.offset < 0 || info.size < 0 || (size_t)info.offset + (size_t)info.size > size) {
            AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)index, false);
            snprintf(text, sizeof text, "%s: an output buffer outside its memory", decoder->name);
            set_error(media, text);
            return -1;
        }
        const uint8_t *data = bytes + info.offset;
        size_t data_length = (size_t)info.size;
        if (decoder->kind == MEDIACODEC_KIND_VIDEO) {
            if (!decoder->have_picture)
                read_output_format(decoder);
            size_t needed = (size_t)decoder->width * decoder->height * 4;
            if (needed > decoder->bgra_capacity) {
                uint8_t *grown = realloc(decoder->bgra, needed);
                if (grown) {
                    decoder->bgra = grown;
                    decoder->bgra_capacity = needed;
                }
            }
            int converted = decoder->have_picture && needed > 0 && needed <= decoder->bgra_capacity
                                ? mediacodec_picture_to_bgra(data, data_length, &decoder->picture, decoder->crop_left, decoder->crop_top,
                                                             decoder->width, decoder->height, decoder->matrix, decoder->full_range,
                                                             decoder->bgra, decoder->width * 4)
                                : -1;
            AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)index, false);
            if (converted < 0) {
                snprintf(text, sizeof text, "%s: pictures in color format 0x%x are not readable here", decoder->name, (unsigned)decoder->color_format);
                set_error(media, text);
                return -1;
            }
            output->bgra = decoder->bgra;
            output->width = decoder->width;
            output->height = decoder->height;
            output->stride = decoder->width * 4;
        } else {
            size_t floats = data_length / 2 + 2;  // 16-bit is the densest encoding read here; float out is 4 bytes
            if (decoder->pcm_encoding == MEDIACODEC_PCM_8BIT)
                floats = data_length + 2;
            if (floats > decoder->pcm_capacity) {
                float *grown = realloc(decoder->pcm, floats * sizeof *grown);
                if (grown) {
                    decoder->pcm = grown;
                    decoder->pcm_capacity = floats;
                }
            }
            uint32_t channels = 0;
            long frames = decoder->pcm ? mediacodec_pcm_to_float(data, data_length, decoder->pcm_encoding, decoder->channels, decoder->pcm,
                                                                 decoder->pcm_capacity / 2, &channels)
                                       : -1;
            AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)index, false);
            if (frames < 0) {
                snprintf(text, sizeof text, "%s: PCM encoding %d with %u channels is not readable here", decoder->name, (int)decoder->pcm_encoding,
                         decoder->channels);
                set_error(media, text);
                return -1;
            }
            output->pcm = decoder->pcm;
            output->frames = (uint32_t)frames;
            output->channels = channels;
            output->sample_rate = decoder->sample_rate;
        }
        decoder->end_out = end;
        decoder->outputs++;
        return 1;
    }
    return 0;
}

void android_media_decoder_flush(AndroidMedia *media, uint64_t handle)
{
    AndroidDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return;
    // A flush returns every buffer to the codec: held pictures die with it, unrendered.
    AMediaCodec_flush(decoder->codec);
    media->pictures_dropped += decoder->held_count;
    media->pictures_flushed += decoder->held_count;
    decoder->held_count = 0;
    decoder->end_queued = 0;
    decoder->end_pending = 0;
    decoder->end_out = 0;
}

void android_media_decoder_close(AndroidMedia *media, uint64_t handle)
{
    AndroidDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return;
    AMediaCodec_stop(decoder->codec);
    AMediaCodec_delete(decoder->codec);
    media->pictures_dropped += decoder->held_count;
    media->pictures_flushed += decoder->held_count;
    AndroidSurface *surface = surface_of(media, decoder->surface);
    free(decoder->bgra);
    free(decoder->pcm);
    memset(decoder, 0, sizeof *decoder);
    media->decoders_closed++;
    if (surface) {
        surface->decoders--;
        surface_release_if_done(media, surface);
    }
}

// ---- video out ------------------------------------------------------------------------------------

void android_media_video_frame(AndroidMedia *media, uint32_t surface_id, const uint8_t *bgra, uint32_t width, uint32_t height,
                               uint32_t stride, uint64_t handle)
{
    JNIEnv *env = environment(media);
    if (!bgra && handle == 0) {
        AndroidSurface *slot = surface_of(media, surface_id);
        if (slot) {
            slot->gone = 1;
            surface_release_if_done(media, slot);
        } else {
            skin_video_gone(media, surface_id);  // bytes mode: the skin drops its pixels
        }
        return;
    }
    if (handle) {
        uint64_t slot_number = handle & 0xFF;
        uint32_t serial = (uint32_t)(handle >> 8) & 0xFFFFFF;
        int32_t buffer = (int32_t)(uint32_t)(handle >> 32) - 1;
        AndroidDecoder *decoder = decoder_of(media, slot_number);
        if (!decoder || decoder->surface != surface_id)
            return;  // from a decoder closed since: nothing to show
        uint32_t position = 0;
        while (position < decoder->held_count && (decoder->held[position] != buffer || decoder->held_serial[position] != serial))
            position++;
        if (position == decoder->held_count)
            return;  // let go already (a flush, or a newer picture shown first)
        // Older pictures were passed over by the clock: let go of them unrendered.
        for (uint32_t index = 0; index < position; index++)
            AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)decoder->held[index], false);
        media->pictures_dropped += position;
        media->pictures_passed_over += position;
        AndroidSurface *slot = surface_of(media, surface_id);
        jboolean viewed = JNI_FALSE;
        if (env && media->video_shown) {
            viewed = (*env)->CallBooleanMethod(env, media->skin, media->video_shown, (jint)surface_id, (jint)width, (jint)height);
            if (clear_exception(env))
                viewed = JNI_FALSE;
        }
        // With no view on the texture (another tab, the app in the background) one picture
        // waits there for the view to come back; rendering more would only queue them up.
        int render = viewed || (slot && !slot->waiting);
        AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)buffer, render);
        if (render && slot) {
            slot->pictures++;
            slot->waiting = !viewed;
            media->pictures_rendered++;
        } else {
            media->pictures_dropped++;
            media->pictures_no_view++;
        }
        memmove(decoder->held, decoder->held + position + 1, (decoder->held_count - position - 1) * sizeof decoder->held[0]);
        memmove(decoder->held_serial, decoder->held_serial + position + 1, (decoder->held_count - position - 1) * sizeof decoder->held_serial[0]);
        decoder->held_count -= position + 1;
        return;
    }
    // The fallback: pixels to the skin, RGBA as Android's ARGB_8888 bitmaps hold them.
    if (!env || !media->video_pixels || width == 0 || height == 0)
        return;
    size_t needed = (size_t)width * height * 4;
    if (needed > media->rgba_capacity) {
        uint8_t *grown = realloc(media->rgba, needed);
        if (!grown)
            return;
        media->rgba = grown;
        media->rgba_capacity = needed;
    }
    for (uint32_t row = 0; row < height; row++) {
        const uint8_t *from = bgra + (size_t)row * stride;
        uint8_t *to = media->rgba + (size_t)row * width * 4;
        for (uint32_t column = 0; column < width; column++) {
            to[column * 4 + 0] = from[column * 4 + 2];
            to[column * 4 + 1] = from[column * 4 + 1];
            to[column * 4 + 2] = from[column * 4 + 0];
            to[column * 4 + 3] = 255;
        }
    }
    jobject pixels = (*env)->NewDirectByteBuffer(env, media->rgba, (jlong)needed);
    if (!pixels) {
        clear_exception(env);
        return;
    }
    (*env)->CallVoidMethod(env, media->skin, media->video_pixels, (jint)surface_id, pixels, (jint)width, (jint)height);
    clear_exception(env);
    (*env)->DeleteLocalRef(env, pixels);
}

// ---- the audio sink ---------------------------------------------------------------------------------
//
// AAudio pulls (a data callback on its own thread) from a ring the core thread fills (#99). The
// core thread also runs page script, layout and media ticks: with AAudio's own buffer as the only
// store (blocking writes, half a second asked for, maybe less given), any core run longer than that
// buffer starved the device, and with the audio clock the picture stopped with the sound (the owner:
// "video and audio lag at the same time"; Linux: core runs up to 904 ms on YouTube). The ring holds
// SINK_RING_SECONDS; the core tops it up whenever it runs. The callback only copies, counts and
// applies the volume: no locks, no allocation, no JNI.
//
// Clock, in the core's numbering (frames it wrote): heard = written - in the ring - in the device,
// where "in the device" is the ring frames handed to AAudio and not presented yet: from the
// presented position (an AAudio timestamp carried to now, else frames read) to just past the last
// ring frame handed over (silence a short callback filled in comes after it). Silence between two
// stretches of ring frames reads as held until it is presented: the position waits there, never
// going back.

#define SINK_RING_SECONDS 4

static AndroidSink *sink_of(AndroidMedia *media, uint64_t handle)
{
    if (handle == 0 || handle > ANDROID_MEDIA_SINKS || !media->sinks[handle - 1].ring)
        return NULL;
    return &media->sinks[handle - 1];
}

// AAudio's own thread: only the flag. The core thread reopens on its next call.
static void sink_error(AAudioStream *stream, void *user, aaudio_result_t error)
{
    (void)stream;
    AndroidSink *sink = user;
    if (error == AAUDIO_ERROR_DISCONNECTED)
        atomic_store(&sink->disconnected, 1);
}

// AAudio's callback thread. Single consumer of the ring: ring_read is its own; ring_written and
// ring_flush_to are the core's, read with acquire so the frames before them are there.
static aaudio_data_callback_result_t sink_data(AAudioStream *stream, void *user, void *audio, int32_t frames)
{
    (void)stream;
    AndroidSink *sink = user;
    float *out = audio;
    uint32_t channels = sink->channels;
    int64_t read = atomic_load_explicit(&sink->ring_read, memory_order_relaxed);
    int64_t flush_to = atomic_load_explicit(&sink->ring_flush_to, memory_order_acquire);
    if (flush_to > read)
        read = flush_to;
    int64_t written = atomic_load_explicit(&sink->ring_written, memory_order_acquire);
    int64_t available = written - read;
    int64_t take = frames < available ? frames : available;
    if (take < 0)
        take = 0;
    float gain;
    uint32_t bits = atomic_load_explicit(&sink->gain_bits, memory_order_relaxed);
    memcpy(&gain, &bits, sizeof gain);
    int64_t done = 0;
    while (done < take) {
        uint32_t at = (uint32_t)((read + done) % sink->ring_frames);
        int64_t run = sink->ring_frames - at;
        if (run > take - done)
            run = take - done;
        const float *from = sink->ring + (size_t)at * channels;
        float *to = out + (size_t)done * channels;
        size_t count = (size_t)run * channels;
        for (size_t index = 0; index < count; index++)
            to[index] = from[index] * gain;
        done += run;
    }
    if (take < frames) {
        memset(out + (size_t)take * channels, 0, (size_t)(frames - take) * channels * sizeof *out);
        // A run of short callbacks is one underrun (the end of the media is one too).
        if (!sink->ran_short)
            atomic_fetch_add_explicit(&sink->underruns, 1, memory_order_relaxed);
        sink->ran_short = 1;
    } else {
        sink->ran_short = 0;
    }
    int64_t given = atomic_load_explicit(&sink->given, memory_order_relaxed);
    if (take > 0)
        atomic_store_explicit(&sink->ours_end, given + take, memory_order_relaxed);
    atomic_store_explicit(&sink->ring_read, read + take, memory_order_release);
    atomic_store_explicit(&sink->given, given + frames, memory_order_release);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static AAudioStream *open_stream(AndroidSink *sink, char *why, size_t capacity)
{
    AAudioStreamBuilder *builder = NULL;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result != AAUDIO_OK) {
        snprintf(why, capacity, "AAudio builder: %s", AAudio_convertResultToText(result));
        return NULL;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, (int32_t)sink->sample_rate);
    AAudioStreamBuilder_setChannelCount(builder, (int32_t)sink->channels);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    // The normal mixer path: steady periods and regular timestamps, which the clock reads. The
    // device's own buffer is AAudio's choice: the ring is what rides out a busy core thread.
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setDataCallback(builder, sink_data, sink);
    AAudioStreamBuilder_setErrorCallback(builder, sink_error, sink);
    AAudioStream *stream = NULL;
    result = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK || !stream) {
        snprintf(why, capacity, "AAudio open %u Hz %u ch: %s", sink->sample_rate, sink->channels, AAudio_convertResultToText(result));
        return NULL;
    }
    if (AAudioStream_getSampleRate(stream) != (int32_t)sink->sample_rate || AAudioStream_getChannelCount(stream) != (int32_t)sink->channels) {
        snprintf(why, capacity, "AAudio gave %d Hz %d ch for %u Hz %u ch", AAudioStream_getSampleRate(stream), AAudioStream_getChannelCount(stream),
                 sink->sample_rate, sink->channels);
        AAudioStream_close(stream);
        return NULL;
    }
    return stream;
}

// Stops the callbacks before the stream goes: close must not race a callback still copying.
static void close_stream(AAudioStream *stream)
{
    aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
    AAudioStream_requestStop(stream);
    AAudioStream_waitForStateChange(stream, AAUDIO_STREAM_STATE_STOPPING, &next, 100000000);
    AAudioStream_close(stream);
}

// The ring's frames after a flush are dropped: the callback skips to flush_to on its next turn,
// and until then the core counts them as gone.
static void ring_flush(AndroidSink *sink)
{
    sink->flush_to = sink->ring_written_own;
    atomic_store_explicit(&sink->ring_flush_to, sink->flush_to, memory_order_release);
}

static int64_t ring_read_now(AndroidSink *sink)
{
    int64_t read = atomic_load_explicit(&sink->ring_read, memory_order_acquire);
    return read > sink->flush_to ? read : sink->flush_to;
}

// A new stream for the same sink: the device went away (frames the old one held are lost, and
// count as heard: the core numbered them written, and the clock moves past them, skipping that
// bit of sound), or a flush before the first start, which AAudio does not allow (flushing: the
// ring and the device's frames are dropped, as a flush drops them).
static void sink_reopen(AndroidMedia *media, AndroidSink *sink, int flushing)
{
    char why[120];
    if (sink->stream)
        close_stream((AAudioStream *)sink->stream);
    atomic_store(&sink->disconnected, 0);
    sink->stream = (struct AAudioStreamStruct *)open_stream(sink, why, sizeof why);
    // No callback runs now: what was handed over is all presented or gone.
    sink->given_base = atomic_load(&sink->given);
    sink->given_floor = sink->given_base;
    if (flushing) {
        ring_flush(sink);
        sink->written = sink->reported;
    }
    if (!sink->stream) {
        set_error(media, why);
        sink->started = 0;
        return;
    }
    if (sink->started && !sink->paused) {
        AAudioStream_requestStart((AAudioStream *)sink->stream);
        sink->resumed_ns = monotonic_ns();
    } else {
        sink->started = 0;
    }
}

uint64_t android_media_audio_open(AndroidMedia *media, uint32_t sample_rate, uint32_t channels)
{
    if (sample_rate == 0 || sample_rate > 384000 || channels == 0 || channels > 2)
        return 0;
    AndroidSink *sink = NULL;
    for (uint32_t index = 0; index < ANDROID_MEDIA_SINKS && !sink; index++)
        if (!media->sinks[index].ring)
            sink = &media->sinks[index];
    if (!sink) {
        set_error(media, "every audio sink slot is in use");
        return 0;
    }
    memset(sink, 0, sizeof *sink);
    sink->sample_rate = sample_rate;
    sink->channels = channels;
    sink->paused = 1;
    sink->ring_frames = sample_rate * SINK_RING_SECONDS;
    sink->ring = malloc((size_t)sink->ring_frames * channels * sizeof *sink->ring);
    if (!sink->ring) {
        set_error(media, "no memory for the audio ring");
        return 0;
    }
    float unity = 1.0f;
    uint32_t bits;
    memcpy(&bits, &unity, sizeof bits);
    atomic_store(&sink->gain_bits, bits);
    char why[120];
    AAudioStream *stream = open_stream(sink, why, sizeof why);
    if (!stream) {
        set_error(media, why);
        free(sink->ring);
        sink->ring = NULL;
        return 0;
    }
    sink->stream = (struct AAudioStreamStruct *)stream;
    media->sinks_opened++;
    return (uint64_t)(sink - media->sinks) + 1;
}

// Core thread, the ring's single producer: as much as fits, never over frames not yet read.
uint32_t android_media_audio_write(AndroidMedia *media, uint64_t handle, const float *pcm, uint32_t frames)
{
    AndroidSink *sink = sink_of(media, handle);
    if (!sink)
        return 0;
    if (atomic_load(&sink->disconnected))
        sink_reopen(media, sink, 0);
    if (frames == 0)
        return 0;
    int64_t written = sink->ring_written_own;
    int64_t room = (int64_t)sink->ring_frames - (written - ring_read_now(sink));
    uint32_t take = room <= 0 ? 0 : frames < room ? frames : (uint32_t)room;
    uint32_t channels = sink->channels;
    uint32_t done = 0;
    while (done < take) {
        uint32_t at = (uint32_t)((written + done) % sink->ring_frames);
        uint32_t run = sink->ring_frames - at;
        if (run > take - done)
            run = take - done;
        memcpy(sink->ring + (size_t)at * channels, pcm + (size_t)done * channels, (size_t)run * channels * sizeof *pcm);
        done += run;
    }
    sink->ring_written_own = written + take;
    atomic_store_explicit(&sink->ring_written, sink->ring_written_own, memory_order_release);
    sink->written += take;
    return take;
}

int64_t android_media_audio_position(AndroidMedia *media, uint64_t handle)
{
    AndroidSink *sink = sink_of(media, handle);
    if (!sink)
        return -1;
    if (atomic_load(&sink->disconnected))
        sink_reopen(media, sink, 0);
    if (!sink->stream || !sink->started || sink->paused)
        return sink->reported;
    AAudioStream *stream = (AAudioStream *)sink->stream;
    int64_t given = atomic_load_explicit(&sink->given, memory_order_acquire);
    int64_t in_ring = sink->ring_written_own - ring_read_now(sink);
    int64_t presented = -1;
    int64_t frame_position = 0;
    int64_t time_ns = 0;
    if (AAudioStream_getTimestamp(stream, CLOCK_MONOTONIC, &frame_position, &time_ns) == AAUDIO_OK && time_ns >= sink->resumed_ns) {
        int64_t ahead = monotonic_ns() - time_ns;
        if (ahead < 0)
            ahead = 0;
        if (ahead > TIMESTAMP_REACH_NS)
            ahead = TIMESTAMP_REACH_NS;
        presented = frame_position + ahead * (int64_t)sink->sample_rate / 1000000000;
    }
    if (presented < 0)
        presented = AAudioStream_getFramesRead(stream);
    presented += sink->given_base;  // this stream counts from its own start
    if (presented > given)
        presented = given;
    if (presented < sink->given_floor)
        presented = sink->given_floor;
    int64_t in_device = atomic_load_explicit(&sink->ours_end, memory_order_relaxed) - presented;
    if (in_device < 0)
        in_device = 0;
    int64_t position = sink->written - in_ring - in_device;
    if (position < sink->reported)
        position = sink->reported;
    if (position > sink->written)
        position = sink->written;
    sink->reported = position;
    return position;
}

void android_media_audio_pause(AndroidMedia *media, uint64_t handle, int paused)
{
    AndroidSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    if (atomic_load(&sink->disconnected))
        sink_reopen(media, sink, 0);
    if (!sink->stream)
        return;
    if (paused) {
        if (sink->started && !sink->paused) {
            android_media_audio_position(media, handle);  // the position stays where it was heard
            AAudioStream_requestPause((AAudioStream *)sink->stream);
        }
        sink->paused = 1;
        return;
    }
    if (sink->started && !sink->paused)
        return;
    AAudioStream_requestStart((AAudioStream *)sink->stream);
    sink->started = 1;
    sink->paused = 0;
    sink->resumed_ns = monotonic_ns();
}

void android_media_audio_flush(AndroidMedia *media, uint64_t handle)
{
    AndroidSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    if (!sink->stream || !sink->started) {
        // AAudio flushes only a paused stream, and one never started is not paused: a new
        // stream drops what was handed over just as well.
        sink_reopen(media, sink, 1);
        return;
    }
    AAudioStream *stream = (AAudioStream *)sink->stream;
    int playing = !sink->paused;
    aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
    if (playing) {
        android_media_audio_position(media, handle);
        AAudioStream_requestPause(stream);
        AAudioStream_waitForStateChange(stream, AAUDIO_STREAM_STATE_PAUSING, &next, 100000000);
    }
    AAudioStream_requestFlush(stream);
    AAudioStream_waitForStateChange(stream, AAUDIO_STREAM_STATE_FLUSHING, &next, 100000000);
    ring_flush(sink);
    sink->given_floor = atomic_load(&sink->given);
    sink->written = sink->reported;
    if (playing) {
        AAudioStream_requestStart(stream);
        sink->resumed_ns = monotonic_ns();
    } else {
        sink->paused = 1;
    }
}

// The callback applies it, so a mute is heard after AAudio's own buffer, not after the ring.
void android_media_audio_volume(AndroidMedia *media, uint64_t handle, float gain)
{
    AndroidSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    uint32_t bits;
    memcpy(&bits, &gain, sizeof bits);
    atomic_store_explicit(&sink->gain_bits, bits, memory_order_relaxed);
}

void android_media_audio_close(AndroidMedia *media, uint64_t handle)
{
    AndroidSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    if (sink->stream)
        close_stream((AAudioStream *)sink->stream);
    free(sink->ring);
    memset(sink, 0, sizeof *sink);
    media->sinks_closed++;
}

// ---- about:media and the end ----------------------------------------------------------------------

void android_media_status(AndroidMedia *media, char *text, size_t capacity)
{
    if (capacity == 0)
        return;
    size_t at = 0;
    text[0] = 0;
    uint32_t decoders = 0;
    for (uint32_t index = 0; index < ANDROID_MEDIA_DECODERS; index++)
        decoders += media->decoders[index].codec ? 1 : 0;
    uint32_t sinks = 0;
    for (uint32_t index = 0; index < ANDROID_MEDIA_SINKS; index++)
        sinks += media->sinks[index].ring ? 1 : 0;
    uint32_t surfaces = 0;
    for (uint32_t index = 0; index < ANDROID_MEDIA_SURFACES; index++)
        surfaces += media->surfaces[index].id ? 1 : 0;
    int written = snprintf(text, capacity, "MediaCodec on API %d (decoders chosen by %s); decoders %u open (%llu opened, %llu closed)",
                           media->api_level, media->store_find_decoder ? "the codec store" : media->codec_list ? "MediaCodecList" : "type only",
                           decoders, (unsigned long long)media->decoders_opened, (unsigned long long)media->decoders_closed);
    at = written > 0 ? (size_t)written : 0;
    for (uint32_t index = 0; index < ANDROID_MEDIA_DECODERS && at < capacity; index++) {
        const AndroidDecoder *decoder = &media->decoders[index];
        if (!decoder->codec)
            continue;
        written = snprintf(text + at, capacity - at, "%s %s (%s; %llu in, %llu out)", at > 0 ? ";" : "", decoder->name, decoder->mode,
                           (unsigned long long)decoder->samples, (unsigned long long)decoder->outputs);
        at += written > 0 ? (size_t)written : 0;
    }
    if (at < capacity) {
        written = snprintf(text + at, capacity - at, "; AAudio sinks %u open (%llu opened, %llu closed)", sinks,
                           (unsigned long long)media->sinks_opened, (unsigned long long)media->sinks_closed);
        at += written > 0 ? (size_t)written : 0;
    }
    // Each open sink (#99): how much the ring holds now (what a busy core thread can be away for),
    // the times the callback found it short (underruns: silence played), AAudio's own buffer and
    // underruns.
    for (uint32_t index = 0; index < ANDROID_MEDIA_SINKS && at < capacity; index++) {
        AndroidSink *sink = &media->sinks[index];
        if (!sink->ring)
            continue;
        AAudioStream *stream = (AAudioStream *)sink->stream;
        int64_t in_ring = sink->ring_written_own - ring_read_now(sink);
        int32_t buffer = stream ? AAudioStream_getBufferSizeInFrames(stream) : 0;
        int32_t xruns = stream ? AAudioStream_getXRunCount(stream) : 0;
        uint32_t rate = sink->sample_rate;
        written = snprintf(text + at, capacity - at, " [%u Hz %u ch, %s; ring %lld of %u ms, ran short %u times; AAudio buffer %d ms, xruns %d]",
                           rate, sink->channels, !stream ? "no stream" : !sink->started ? "not started" : sink->paused ? "paused" : "playing",
                           (long long)(in_ring * 1000 / rate), SINK_RING_SECONDS * 1000, atomic_load(&sink->underruns),
                           (int)((int64_t)buffer * 1000 / rate), xruns);
        at += written > 0 ? (size_t)written : 0;
    }
    if (at < capacity) {
        written = snprintf(text + at, capacity - at,
                           "; surfaces %u held (%llu made, %llu released); pictures rendered %llu, let go unrendered %llu (no view %llu, "
                           "passed over %llu, over the hold limit %llu, flushed %llu)",
                           surfaces, (unsigned long long)media->surfaces_made, (unsigned long long)media->surfaces_released,
                           (unsigned long long)media->pictures_rendered, (unsigned long long)media->pictures_dropped,
                           (unsigned long long)media->pictures_no_view, (unsigned long long)media->pictures_passed_over,
                           (unsigned long long)media->pictures_over_limit, (unsigned long long)media->pictures_flushed);
        at += written > 0 ? (size_t)written : 0;
    }
    if (at < capacity && media->last_error[0])
        snprintf(text + at, capacity - at, "; last error: %s", media->last_error);
}

void android_media_free(AndroidMedia *media)
{
    for (uint32_t index = 0; index < ANDROID_MEDIA_DECODERS; index++)
        if (media->decoders[index].codec)
            android_media_decoder_close(media, index + 1);
    for (uint32_t index = 0; index < ANDROID_MEDIA_SINKS; index++)
        if (media->sinks[index].ring)
            android_media_audio_close(media, index + 1);
    for (uint32_t index = 0; index < ANDROID_MEDIA_SURFACES; index++) {
        AndroidSurface *slot = &media->surfaces[index];
        if (!slot->id)
            continue;
        slot->gone = 1;
        surface_release_if_done(media, slot);
    }
    JNIEnv *env = environment(media);
    if (env) {
        if (media->codec_list)
            (*env)->DeleteGlobalRef(env, media->codec_list);
        if (media->format_class)
            (*env)->DeleteGlobalRef(env, media->format_class);
    }
    free(media->rgba);
    memset(media, 0, sizeof *media);
}
