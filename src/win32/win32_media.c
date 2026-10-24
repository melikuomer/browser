// Windows' media platform (#101); win32_media.h has the contract, the threads and the lifetimes,
// NOTES.md "#101" the decisions. Built into the exe (scripts/build-windows.sh) and, against the
// fakes in tests/fake_win32, into tests/test_media_windows.
//
// initguid.h first, in this file only: the MF and WASAPI headers below then define the GUIDs
// they declare (selectany, so a copy elsewhere does not clash), and nothing links mfuuid.
#include <initguid.h>

#include "win32_media.h"

// COM in C: the interfaces' lpVtbl macros (IMFTransform_ProcessInput...).
#define COBJMACROS
#include <audioclient.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mmdeviceapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENUMERATE_FLAGS (MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER)
#define ACTIVATE_MAXIMUM 8          // MFTs tried for one input type
#define DEVICE_BUFFER_100NS 1000000 // 100 ms asked of WASAPI
#define EXTRAPOLATE_MAXIMUM_100NS 2000000  // a published clock reading is carried forward at most 200 ms
#define AUDIO_OUTPUT_MINIMUM (64u << 10)   // bytes, when an audio MFT does not say

// ---- the codecs ------------------------------------------------------------------------------------

// The user data layouts tried for codecs MF does not document (NOTES.md "#101").
enum {
    PROBE_NONE = 0,
    PROBE_OPUS = 1,   // layouts: 0 the OpusHead, 1 the OpusHead without its magic, 2 nothing
    PROBE_FLAC = 2,   // layouts: 0 "fLaC" and its blocks, 1 the STREAMINFO body, 2 nothing
    PROBE_MP3 = 3,    // layouts: 0 nothing, 1 the MPEGLAYER3WAVEFORMAT tail
};

typedef struct CodecEntry {
    const char *mime;            // mediacodec_type's
    const GUID *subtype;
    int kind;                    // 1 video, 2 audio
    const char *label;
    int probe;
    int layouts;
} CodecEntry;

static const CodecEntry codecs[WINDOWS_MEDIA_CODECS] = {
    {"video/avc", &MFVideoFormat_H264, 1, "H.264", PROBE_NONE, 1},
    {"video/hevc", &MFVideoFormat_HEVC, 1, "HEVC", PROBE_NONE, 1},
    {"video/x-vnd.on2.vp9", &MFVideoFormat_VP90, 1, "VP9", PROBE_NONE, 1},
    {"video/x-vnd.on2.vp8", &MFVideoFormat_VP80, 1, "VP8", PROBE_NONE, 1},
    {"video/av01", &MFVideoFormat_AV1, 1, "AV1", PROBE_NONE, 1},
    {"audio/mp4a-latm", &MFAudioFormat_AAC, 2, "AAC", PROBE_NONE, 1},
    {"audio/mpeg", &MFAudioFormat_MP3, 2, "MP3", PROBE_MP3, 2},
    {"audio/opus", &MFAudioFormat_Opus, 2, "Opus", PROBE_OPUS, 3},
    {"audio/flac", &MFAudioFormat_FLAC, 2, "FLAC", PROBE_FLAC, 3},
};

static int codec_index(const char *mime)
{
    for (int index = 0; index < WINDOWS_MEDIA_CODECS; index++)
        if (strcmp(codecs[index].mime, mime) == 0)
            return index;
    return -1;
}

// What Windows' decoders document, on top of mediacodec_type's own refusals (profile and level
// constants are MediaCodecInfo's, as mediacodec_type gives them). H.264: Baseline, Main and
// High up to level 5.1 (the H.264 decoder page). HEVC: Main and Main 10. VP9: profiles 0 and 2
// (4:2:0). AV1: Main. AAC: LC, HE-AAC v1 and v2 (the AAC decoder page: no Main, SSR or LTP).
static int windows_allows(int index, const MediacodecType *type)
{
    const char *mime = codecs[index].mime;
    if (strcmp(mime, "video/avc") == 0)
        return (type->profile == 0x1 || type->profile == 0x2 || type->profile == 0x8) && type->level > 0 && type->level <= (1 << 15);
    if (strcmp(mime, "video/hevc") == 0)
        return type->profile == 0x1 || type->profile == 0x2;
    if (strcmp(mime, "video/x-vnd.on2.vp9") == 0)
        return type->profile == -1 || type->profile == 0x1 || type->profile == 0x4;
    if (strcmp(mime, "video/av01") == 0)
        return type->profile == 0x1 || type->profile == 0x2;
    if (strcmp(mime, "audio/mp4a-latm") == 0)
        return type->profile == 2 || type->profile == 5 || type->profile == 29;
    return 1;
}

// ---- small helpers ------------------------------------------------------------------------------------

static void set_error(WindowsMedia *media, const char *text)
{
    snprintf(media->last_error, sizeof media->last_error, "%s", text);
}

// UTF-16 from an MFT's attribute to UTF-8 for about:media (unpaired surrogates become '?').
static void wide_to_text(const WCHAR *wide, char *text, size_t capacity)
{
    size_t at = 0;
    for (size_t index = 0; wide && wide[index] && at + 4 < capacity; index++) {
        uint32_t code = wide[index];
        if (code >= 0xD800 && code <= 0xDBFF && wide[index + 1] >= 0xDC00 && wide[index + 1] <= 0xDFFF) {
            code = 0x10000 + ((code - 0xD800) << 10) + (wide[index + 1] - 0xDC00);
            index++;
        } else if (code >= 0xD800 && code <= 0xDFFF) {
            code = '?';
        }
        if (code < 0x80) {
            text[at++] = (char)code;
        } else if (code < 0x800) {
            text[at++] = (char)(0xC0 | code >> 6);
            text[at++] = (char)(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            text[at++] = (char)(0xE0 | code >> 12);
            text[at++] = (char)(0x80 | (code >> 6 & 0x3F));
            text[at++] = (char)(0x80 | (code & 0x3F));
        } else {
            text[at++] = (char)(0xF0 | code >> 18);
            text[at++] = (char)(0x80 | (code >> 12 & 0x3F));
            text[at++] = (char)(0x80 | (code >> 6 & 0x3F));
            text[at++] = (char)(0x80 | (code & 0x3F));
        }
    }
    if (capacity > 0)
        text[at] = 0;
}

// COM on the calling thread, once: multithreaded, as MF and WASAPI objects are agile there.
// Never uninitialised: the thread keeps it until it ends (the core thread: the process).
static _Thread_local int com_ready;

static void com_on_this_thread(WindowsMedia *media)
{
    if (com_ready)
        return;
    // S_FALSE (already) and RPC_E_CHANGED_MODE (someone made it single-threaded) both leave COM
    // usable from here; MF's objects are free-threaded either way.
    media->api.com_initialize();
    com_ready = 1;
}

// mfplat loaded and started, once per process. 0 when Media Foundation is usable.
static int media_ready(WindowsMedia *media)
{
    com_on_this_thread(media);
    if (media->loaded)
        return media->loaded > 0 ? 0 : -1;
    media->loaded = -1;
    if (media->api.load(&media->api, media->load_error, sizeof media->load_error) != 0)
        return -1;
    HRESULT result = media->api.startup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(result)) {
        snprintf(media->load_error, sizeof media->load_error, "MFStartup failed (0x%08lx)", (unsigned long)(uint32_t)result);
        media->api.unload(&media->api);
        return -1;
    }
    media->loaded = 1;
    return 0;
}

// ---- input media types ------------------------------------------------------------------------------

// rate and channels from an AudioSpecificConfig: the core AAC values, before SBR and PS, as
// the AAC decoder wants them in the input type. 0 when the record says too little.
static int asc_rate_channels(const uint8_t *asc, size_t length, uint32_t *rate, uint32_t *channels)
{
    static const uint32_t rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    if (!asc || length < 2)
        return -1;
    uint32_t bits = (uint32_t)asc[0] << 24 | (uint32_t)asc[1] << 16 | (length > 2 ? (uint32_t)asc[2] << 8 : 0) | (length > 3 ? asc[3] : 0);
    uint32_t used = 5;
    uint32_t object = bits >> 27;
    if (object == 31)
        used += 6;  // escape: the object type continues
    if (used + 4 > 32)
        return -1;
    uint32_t frequency_index = bits << used >> 28;
    used += 4;
    if (frequency_index == 15 || frequency_index >= 13)
        return -1;  // an explicit 24-bit rate: leave it to the container's numbers
    if (used + 4 > 32)
        return -1;
    uint32_t configuration = bits << used >> 28;
    if (configuration == 0 || configuration > 7)
        return -1;
    *rate = rates[frequency_index];
    *channels = configuration == 7 ? 8 : configuration;
    return 0;
}

// MF_MT_USER_DATA for the codecs whose layout the probe picks. Returns the bytes written into
// storage (which holds extra_length + 64), 0 for none.
static size_t user_data(int probe, int layout, const uint8_t *extra, size_t extra_length, uint8_t *storage)
{
    if (probe == PROBE_OPUS) {
        if (!extra || extra_length < 19)
            return 0;
        if (layout == 0) {
            memcpy(storage, extra, extra_length);
            return extra_length;
        }
        if (layout == 1) {
            memcpy(storage, extra + 8, extra_length - 8);
            return extra_length - 8;
        }
        return 0;
    }
    if (probe == PROBE_FLAC) {
        if (!extra || extra_length < 8 + 34)
            return 0;
        if (layout == 0) {
            memcpy(storage, extra, extra_length);
            return extra_length;
        }
        if (layout == 1 && (extra[4] & 0x7F) == 0 && extra[7] == 34) {
            memcpy(storage, extra + 8, 34);  // "fLaC", then STREAMINFO's block header, then its 34 bytes
            return 34;
        }
        return 0;
    }
    if (probe == PROBE_MP3 && layout == 1) {
        // MPEGLAYER3WAVEFORMAT after its WAVEFORMATEX: wID MPEG, fdwFlags padding off,
        // nBlockSize, nFramesPerBlock 1, nCodecDelay (the classic encoder delay).
        static const uint8_t tail[12] = {1, 0, 2, 0, 0, 0, 0, 0, 1, 0, 0x71, 0x05};
        memcpy(storage, tail, sizeof tail);
        return sizeof tail;
    }
    return 0;
}

// The input type for one track. NULL (and why) when the configuration is malformed.
static IMFMediaType *input_type(WindowsMedia *media, int index, int layout, const PlatformMediaConfig *config, const MediacodecSetup *setup,
                                char *why, size_t capacity)
{
    IMFMediaType *type = NULL;
    if (FAILED(media->api.create_media_type(&type)) || !type) {
        snprintf(why, capacity, "MFCreateMediaType failed");
        return NULL;
    }
    const CodecEntry *codec = &codecs[index];
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, codec->kind == 1 ? &MFMediaType_Video : &MFMediaType_Audio);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, codec->subtype);
    if (codec->kind == 1) {
        if (config->width > 0 && config->height > 0)
            IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)config->width << 32 | config->height);
        // H.264's page recommends "mixed": its interlacing can change within the stream.
        IMFMediaType_SetUINT32(type, &MF_MT_INTERLACE_MODE,
                               codec->subtype == &MFVideoFormat_H264 ? MFVideoInterlace_MixedInterlaceOrProgressive : MFVideoInterlace_Progressive);
        return type;
    }
    uint32_t rate = config->sample_rate > 0 ? config->sample_rate : 48000;
    uint32_t channels = config->channels > 0 ? config->channels : 2;
    if (codec->subtype == &MFAudioFormat_AAC) {
        if (setup->csd_count < 1) {
            snprintf(why, capacity, "AAC without an AudioSpecificConfig");
            IMFMediaType_Release(type);
            return NULL;
        }
        asc_rate_channels(setup->csd[0], setup->csd_length[0], &rate, &channels);
        // The AAC decoder page: HEAACWAVEINFO's fields after its WAVEFORMATEX (wPayloadType 0
        // raw, wAudioProfileLevelIndication 0xFE unknown, wStructType 0, two reserved), then
        // the AudioSpecificConfig.
        uint8_t data[12 + 64];
        size_t length = setup->csd_length[0] < 64 ? setup->csd_length[0] : 64;
        memset(data, 0, 12);
        data[2] = 0xFE;
        memcpy(data + 12, setup->csd[0], length);
        IMFMediaType_SetUINT32(type, &MF_MT_AAC_PAYLOAD_TYPE, 0);
        IMFMediaType_SetUINT32(type, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0xFE);
        IMFMediaType_SetBlob(type, &MF_MT_USER_DATA, data, (UINT32)(12 + length));
    } else if (codec->probe != PROBE_NONE) {
        uint8_t *storage = malloc(config->extra_length + 64);
        size_t length = storage ? user_data(codec->probe, layout, config->extra, config->extra_length, storage) : 0;
        if (length > 0)
            IMFMediaType_SetBlob(type, &MF_MT_USER_DATA, storage, (UINT32)length);
        free(storage);
    }
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, channels);
    return type;
}

// ---- output media types ----------------------------------------------------------------------------

static const GUID *video_outputs[5] = {&MFVideoFormat_NV12, &MFVideoFormat_I420, &MFVideoFormat_IYUV, &MFVideoFormat_YV12, &MFVideoFormat_P010};
static const char *video_output_names[5] = {"NV12", "I420", "IYUV", "YV12", "P010"};

// What the current output type says about the pictures coming out.
static void read_video_type(WindowsDecoder *decoder, IMFMediaType *type)
{
    UINT64 size = 0;
    IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
    decoder->frame_width = (uint32_t)(size >> 32);
    decoder->frame_height = (uint32_t)size;
    decoder->crop_left = 0;
    decoder->crop_top = 0;
    decoder->width = decoder->frame_width;
    decoder->height = decoder->frame_height;
    MFVideoArea area;
    UINT32 area_length = 0;
    if (SUCCEEDED(IMFMediaType_GetBlob(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof area, &area_length)) && area_length == sizeof area &&
        area.OffsetX.value >= 0 && area.OffsetY.value >= 0 && area.Area.cx > 0 && area.Area.cy > 0 &&
        (uint32_t)area.OffsetX.value + (uint32_t)area.Area.cx <= decoder->frame_width &&
        (uint32_t)area.OffsetY.value + (uint32_t)area.Area.cy <= decoder->frame_height) {
        decoder->crop_left = (uint32_t)area.OffsetX.value;
        decoder->crop_top = (uint32_t)area.OffsetY.value;
        decoder->width = (uint32_t)area.Area.cx;
        decoder->height = (uint32_t)area.Area.cy;
    }
    UINT32 stride = 0;
    decoder->default_stride = SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &stride)) ? (int32_t)stride : 0;
    UINT32 matrix = 0;
    IMFMediaType_GetUINT32(type, &MF_MT_YUV_MATRIX, &matrix);
    if (matrix == MFVideoTransferMatrix_BT709)
        decoder->matrix = MEDIACODEC_MATRIX_BT709;
    else if (matrix == MFVideoTransferMatrix_BT601)
        decoder->matrix = MEDIACODEC_MATRIX_BT601;
    else if (matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12)
        decoder->matrix = MEDIACODEC_MATRIX_BT2020;
    else
        decoder->matrix = decoder->height >= 720 ? MEDIACODEC_MATRIX_BT709 : MEDIACODEC_MATRIX_BT601;
    UINT32 range = 0;
    IMFMediaType_GetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE, &range);
    decoder->full_range = range == MFNominalRange_0_255;
}

// The output stream's buffer: the MFT's own samples, or one of ours big enough.
static int output_buffer(WindowsMedia *media, WindowsDecoder *decoder)
{
    MFT_OUTPUT_STREAM_INFO info;
    memset(&info, 0, sizeof info);
    if (FAILED(IMFTransform_GetOutputStreamInfo(decoder->transform, 0, &info)))
        return -1;
    decoder->provides_samples = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    if (decoder->provides_samples)
        return 0;
    DWORD size = info.cbSize;
    if (decoder->kind == 2 && size < AUDIO_OUTPUT_MINIMUM)
        size = AUDIO_OUTPUT_MINIMUM;
    if (decoder->output_sample && size <= decoder->output_size)
        return 0;
    if (decoder->output_sample) {
        IMFSample_Release(decoder->output_sample);
        decoder->output_sample = NULL;
    }
    IMFSample *sample = NULL;
    IMFMediaBuffer *buffer = NULL;
    if (size == 0 || FAILED(media->api.create_sample(&sample)) || FAILED(media->api.create_memory_buffer(size, &buffer)) ||
        FAILED(IMFSample_AddBuffer(sample, buffer))) {
        if (sample)
            IMFSample_Release(sample);
        if (buffer)
            IMFMediaBuffer_Release(buffer);
        return -1;
    }
    IMFMediaBuffer_Release(buffer);  // the sample holds it
    decoder->output_sample = sample;
    decoder->output_size = size;
    return 0;
}

// Picks the output type: the first of video_outputs the MFT offers; for audio float before
// 16-bit PCM and stereo before anything wider. Called at open and at every stream change.
static int choose_output(WindowsMedia *media, WindowsDecoder *decoder)
{
    IMFTransform *transform = decoder->transform;
    if (decoder->kind == 1) {
        for (int preference = 0; preference < 5; preference++) {
            for (DWORD index = 0; index < 64; index++) {
                IMFMediaType *type = NULL;
                if (FAILED(IMFTransform_GetOutputAvailableType(transform, 0, index, &type)) || !type)
                    break;
                GUID subtype;
                int match = SUCCEEDED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype)) && IsEqualGUID(&subtype, video_outputs[preference]);
                int set = match && SUCCEEDED(IMFTransform_SetOutputType(transform, 0, type, 0));
                IMFMediaType_Release(type);
                if (!set)
                    continue;
                IMFMediaType *current = NULL;
                if (FAILED(IMFTransform_GetOutputCurrentType(transform, 0, &current)) || !current)
                    return -1;
                decoder->output_subtype = subtype;
                read_video_type(decoder, current);
                IMFMediaType_Release(current);
                snprintf(decoder->output_name, sizeof decoder->output_name, "%s %ux%u", video_output_names[preference], decoder->width, decoder->height);
                return output_buffer(media, decoder);
            }
        }
        return -1;
    }
    DWORD best = 0;
    int best_score = -1;
    for (DWORD index = 0; index < 64; index++) {
        IMFMediaType *type = NULL;
        if (FAILED(IMFTransform_GetOutputAvailableType(transform, 0, index, &type)) || !type)
            break;
        GUID subtype;
        memset(&subtype, 0, sizeof subtype);
        UINT32 bits = 0;
        UINT32 channels = 0;
        IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &subtype);
        IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
        IMFMediaType_Release(type);
        int score = -1;
        if (IsEqualGUID(&subtype, &MFAudioFormat_Float) && bits == 32)
            score = 2;
        else if (IsEqualGUID(&subtype, &MFAudioFormat_PCM) && bits == 16)
            score = 0;
        if (score >= 0 && channels >= 1 && channels <= 2)
            score += 1;
        if (score > best_score) {
            best_score = score;
            best = index;
        }
    }
    IMFMediaType *type = NULL;
    if (best_score < 0 || FAILED(IMFTransform_GetOutputAvailableType(transform, 0, best, &type)) || !type)
        return -1;
    HRESULT result = IMFTransform_SetOutputType(transform, 0, type, 0);
    IMFMediaType_Release(type);
    IMFMediaType *current = NULL;
    if (FAILED(result) || FAILED(IMFTransform_GetOutputCurrentType(transform, 0, &current)) || !current)
        return -1;
    GUID subtype;
    memset(&subtype, 0, sizeof subtype);
    UINT32 rate = 0;
    UINT32 channels = 0;
    IMFMediaType_GetGUID(current, &MF_MT_SUBTYPE, &subtype);
    IMFMediaType_GetUINT32(current, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(current, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    IMFMediaType_Release(current);
    if (rate == 0 || channels == 0)
        return -1;
    decoder->pcm_float = IsEqualGUID(&subtype, &MFAudioFormat_Float);
    decoder->sample_rate = rate;
    decoder->channels = channels;
    snprintf(decoder->output_name, sizeof decoder->output_name, "%s %u Hz %u ch", decoder->pcm_float ? "float" : "s16", rate, channels);
    return output_buffer(media, decoder);
}

// ---- decoders --------------------------------------------------------------------------------------

static WindowsDecoder *decoder_of(WindowsMedia *media, uint64_t handle)
{
    if (handle == 0 || handle > WINDOWS_MEDIA_DECODERS || !media->decoders[handle - 1].transform)
        return NULL;
    return &media->decoders[handle - 1];
}

static void release_decoder(WindowsDecoder *decoder)
{
    if (decoder->output_sample)
        IMFSample_Release(decoder->output_sample);
    if (decoder->transform)
        IMFTransform_Release(decoder->transform);
    if (decoder->activate) {
        IMFActivate_ShutdownObject(decoder->activate);
        IMFActivate_Release(decoder->activate);
    }
    free(decoder->prefix);
    free(decoder->bgra);
    free(decoder->pcm);
    memset(decoder, 0, sizeof *decoder);
}

// CODECAPI_AVLowLatencyMode (codecapi.h's value; that header's C spelling of it goes through
// DEFINE_GUIDSTRUCT, so the GUID is written out here).
static const GUID low_latency_mode = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};

// The H.264 MFT in low-latency mode (Windows 8+): a picture leaves as soon as the stream's own
// reordering allows, instead of when the DPB is full (16 pictures at small sizes) plus what its
// decode threads hold. The core keeps at most 24 samples in a decoder that gives nothing back
// (media_player.c VIDEO_OUTSTANDING): an MFT that holds more never gets the input it waits for,
// and the picture stays on its first frame (the owner's m51: "25 in, 1 out"). The H.264 MFT reads
// this property as VT_UI4 (the property page's warning), so SetUINT32. Refusal is harmless.
static void ask_low_latency(IMFTransform *transform)
{
    IMFAttributes *attributes = NULL;
    if (FAILED(IMFTransform_GetAttributes(transform, &attributes)) || !attributes)
        return;
    IMFAttributes_SetUINT32(attributes, &low_latency_mode, 1);
    IMFAttributes_Release(attributes);
}

// The first MFT MFTEnumEx lists that takes this input type, into decoder.
static int activate_transform(WindowsMedia *media, WindowsDecoder *decoder, int index, IMFMediaType *input, char *why, size_t capacity)
{
    const CodecEntry *codec = &codecs[index];
    MFT_REGISTER_TYPE_INFO info;
    info.guidMajorType = codec->kind == 1 ? MFMediaType_Video : MFMediaType_Audio;
    info.guidSubtype = *codec->subtype;
    IMFActivate **activates = NULL;
    UINT32 count = 0;
    HRESULT result = media->api.enumerate(codec->kind == 1 ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER, ENUMERATE_FLAGS, &info, NULL,
                                          &activates, &count);
    if (FAILED(result) || count == 0) {
        snprintf(why, capacity, "no %s decoder MFT on this system", codec->label);
        if (activates)
            media->api.task_memory_free(activates);
        return -1;
    }
    HRESULT refused = S_OK;
    for (UINT32 at = 0; at < count; at++) {
        IMFActivate *activate = activates[at];
        if (decoder->transform || at >= ACTIVATE_MAXIMUM) {
            IMFActivate_Release(activate);
            continue;
        }
        IMFTransform *transform = NULL;
        result = IMFActivate_ActivateObject(activate, &IID_IMFTransform, (void **)&transform);
        if (SUCCEEDED(result) && transform && codec->subtype == &MFVideoFormat_H264)
            ask_low_latency(transform);
        if (SUCCEEDED(result) && transform)
            result = IMFTransform_SetInputType(transform, 0, input, 0);
        if (SUCCEEDED(result) && transform) {
            decoder->transform = transform;
            decoder->activate = activate;  // the array's reference, kept
            WCHAR *name = NULL;
            UINT32 length = 0;
            decoder->name[0] = 0;
            if (SUCCEEDED(IMFActivate_GetAllocatedString(activate, &MFT_FRIENDLY_NAME_Attribute, &name, &length)) && name) {
                wide_to_text(name, decoder->name, sizeof decoder->name);
                media->api.task_memory_free(name);
            }
            if (!decoder->name[0])
                snprintf(decoder->name, sizeof decoder->name, "%s MFT", codec->label);
            continue;
        }
        refused = result;
        if (transform)
            IMFTransform_Release(transform);
        IMFActivate_ShutdownObject(activate);
        IMFActivate_Release(activate);
    }
    media->api.task_memory_free(activates);
    if (!decoder->transform) {
        snprintf(why, capacity, "%u %s decoder MFT(s), none took the input type (0x%08lx)", (unsigned)count, codec->label, (unsigned long)(uint32_t)refused);
        return -1;
    }
    return 0;
}

// The decoder for one track, with the user data layout given (the probe tries them; real
// tracks get the one the probe kept). counted: about:media's opened count (probes are not).
static uint64_t open_decoder(WindowsMedia *media, const PlatformMediaConfig *config, int index, int layout, int counted)
{
    WindowsDecoder *decoder = NULL;
    for (uint32_t slot = 0; slot < WINDOWS_MEDIA_DECODERS && !decoder; slot++)
        if (!media->decoders[slot].transform)
            decoder = &media->decoders[slot];
    if (!decoder) {
        set_error(media, "every decoder slot is in use");
        return 0;
    }
    char text[200];
    size_t storage_bytes = MEDIACODEC_SETUP_STORAGE(config->extra_length);
    uint8_t *storage = malloc(storage_bytes);
    MediacodecSetup setup;
    if (!storage || mediacodec_setup(config->codec, config->extra, config->extra_length, config->codec_delay_us, storage, storage_bytes, &setup) < 0) {
        free(storage);
        snprintf(text, sizeof text, "%s: the codec configuration record is malformed", config->codec);
        set_error(media, text);
        return 0;
    }
    memset(decoder, 0, sizeof *decoder);
    decoder->kind = codecs[index].kind;
    decoder->codec = index;
    decoder->nal_length_size = setup.nal_length_size;
    // In front of keyframes: H.264's SPS and PPS, HEVC's parameter sets (both already Annex
    // B in the csd), AV1's configOBUs (the av1C record's bytes after its 4-byte header).
    const CodecEntry *codec = &codecs[index];
    size_t prefix_length = 0;
    if (codec->subtype == &MFVideoFormat_H264 || codec->subtype == &MFVideoFormat_HEVC) {
        for (uint32_t csd = 0; csd < setup.csd_count; csd++)
            prefix_length += setup.csd_length[csd];
    } else if (codec->subtype == &MFVideoFormat_AV1 && setup.csd_count > 0 && setup.csd_length[0] > 4) {
        prefix_length = setup.csd_length[0] - 4;
        decoder->av1 = 1;
    }
    if (prefix_length > 0) {
        decoder->prefix = malloc(prefix_length);
        if (decoder->prefix) {
            if (decoder->av1) {
                memcpy(decoder->prefix, setup.csd[0] + 4, prefix_length);
            } else {
                size_t at = 0;
                for (uint32_t csd = 0; csd < setup.csd_count; csd++) {
                    memcpy(decoder->prefix + at, setup.csd[csd], setup.csd_length[csd]);
                    at += setup.csd_length[csd];
                }
            }
            decoder->prefix_length = prefix_length;
        }
    }
    IMFMediaType *input = input_type(media, index, layout, config, &setup, text, sizeof text);
    free(storage);
    int failed = !input || activate_transform(media, decoder, index, input, text, sizeof text) < 0;
    if (input)
        IMFMediaType_Release(input);
    if (!failed && choose_output(media, decoder) < 0) {
        snprintf(text, sizeof text, "%s: %s offers no output type this platform reads", config->codec, decoder->name);
        failed = 1;
    }
    if (failed) {
        set_error(media, text);
        release_decoder(decoder);
        return 0;
    }
    IMFTransform_ProcessMessage(decoder->transform, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    IMFTransform_ProcessMessage(decoder->transform, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    if (counted)
        media->decoders_opened++;
    return (uint64_t)(decoder - media->decoders) + 1;
}

// The bytes of one compressed sample as the MFT wants them, into the buffer at `into` (NULL:
// only the length). -1 when a NAL length runs past the sample.
static long shape_sample(const WindowsDecoder *decoder, const PlatformMediaSample *sample, uint8_t *into, size_t capacity)
{
    size_t lead = 0;      // bytes of the sample that go before the prefix (an AV1 temporal delimiter)
    int with_prefix = sample->keyframe && decoder->prefix_length > 0;
    if (with_prefix && decoder->av1 && sample->length > 0) {
        int type = sample->bytes[0] >> 3 & 15;
        if (type == 1) {
            with_prefix = 0;  // the keyframe carries its own sequence header
        } else if (type == 2) {
            // A temporal delimiter goes first in a temporal unit: the header byte, the optional
            // extension byte, the leb128 size and its (empty) payload.
            size_t at = 1 + (sample->bytes[0] & 4 ? 1 : 0);
            uint64_t size = 0;
            if (sample->bytes[0] & 2) {
                for (int shift = 0; at < sample->length && shift < 56; shift += 7) {
                    uint8_t byte = sample->bytes[at++];
                    size |= (uint64_t)(byte & 0x7F) << shift;
                    if (!(byte & 0x80))
                        break;
                }
            }
            if (at > sample->length || size > sample->length - at)
                return -1;
            lead = at + (size_t)size;
        }
    }
    size_t prefix = with_prefix ? decoder->prefix_length : 0;
    long body;
    if (decoder->nal_length_size)
        body = mediacodec_annexb(sample->bytes, sample->length, decoder->nal_length_size, NULL, 0);
    else
        body = (long)sample->length;
    if (body < 0)
        return -1;
    size_t total = prefix + (size_t)body;
    if (!into)
        return (long)total;
    if (total > capacity)
        return -1;
    if (lead > 0)
        memcpy(into, sample->bytes, lead);
    if (prefix > 0)
        memcpy(into + lead, decoder->prefix, prefix);
    if (decoder->nal_length_size) {
        if (mediacodec_annexb(sample->bytes, sample->length, decoder->nal_length_size, into + prefix, capacity - prefix) < 0)
            return -1;
    } else {
        memcpy(into + lead + prefix, sample->bytes + lead, sample->length - lead);
    }
    return (long)total;
}

int win32_media_decoder_feed(WindowsMedia *media, uint64_t handle, const PlatformMediaSample *sample)
{
    WindowsDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return -1;
    if (!sample) {
        if (!decoder->draining)
            IMFTransform_ProcessMessage(decoder->transform, MFT_MESSAGE_COMMAND_DRAIN, 0);
        decoder->draining = 1;
        return 0;
    }
    char text[200];
    long length = shape_sample(decoder, sample, NULL, 0);
    IMFSample *input = NULL;
    IMFMediaBuffer *buffer = NULL;
    BYTE *bytes = NULL;
    DWORD capacity = 0;
    // A new sample and buffer each time: an MFT may keep a reference to its input.
    int made = length > 0 && SUCCEEDED(media->api.create_memory_buffer((DWORD)length, &buffer)) &&
               SUCCEEDED(IMFMediaBuffer_Lock(buffer, &bytes, &capacity, NULL));
    long shaped = made ? shape_sample(decoder, sample, bytes, capacity) : -1;
    if (made)
        IMFMediaBuffer_Unlock(buffer);
    if (shaped < 0 || FAILED(IMFMediaBuffer_SetCurrentLength(buffer, (DWORD)shaped)) || FAILED(media->api.create_sample(&input)) ||
        FAILED(IMFSample_AddBuffer(input, buffer))) {
        if (input)
            IMFSample_Release(input);
        if (buffer)
            IMFMediaBuffer_Release(buffer);
        snprintf(text, sizeof text, "%s: a sample of %zu bytes is malformed or could not be copied", decoder->name, sample->length);
        set_error(media, text);
        return -1;
    }
    IMFMediaBuffer_Release(buffer);
    IMFSample_SetSampleTime(input, (LONGLONG)sample->pts_us * 10);
    if (sample->duration_us > 0)
        IMFSample_SetSampleDuration(input, (LONGLONG)sample->duration_us * 10);
    if (sample->keyframe)
        IMFSample_SetUINT32(input, &MFSampleExtension_CleanPoint, 1);
    HRESULT result = IMFTransform_ProcessInput(decoder->transform, 0, input, 0);
    IMFSample_Release(input);
    if (result == MF_E_NOTACCEPTING)
        return 1;
    if (FAILED(result)) {
        snprintf(text, sizeof text, "%s: ProcessInput failed (0x%08lx)", decoder->name, (unsigned long)(uint32_t)result);
        set_error(media, text);
        return -1;
    }
    decoder->samples++;
    return 0;
}

// One decoded picture to BGRA in decoder->bgra. 0, or -1 when its layout is not readable.
static int convert_picture(WindowsMedia *media, WindowsDecoder *decoder, IMFSample *sample, PlatformMediaOutput *output)
{
    IMFMediaBuffer *buffer = NULL;
    if (FAILED(IMFSample_GetBufferByIndex(sample, 0, &buffer)) || !buffer)
        return -1;
    uint32_t bytes_per_sample = IsEqualGUID(&decoder->output_subtype, &MFVideoFormat_P010) ? 2 : 1;
    // A 2D buffer's own pitch (MF's "Image Stride" rule); else the type's default stride, else
    // the width.
    IMF2DBuffer *planes = NULL;
    BYTE *data = NULL;
    LONG pitch = 0;
    size_t length = 0;
    int locked_2d = 0;
    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&planes)) && planes) {
        HRESULT locked = IMF2DBuffer_Lock2D(planes, &data, &pitch);
        if (SUCCEEDED(locked) && data && pitch > 0) {
            // The decoder's own buffer, laid out by its pitch: 4:2:0 is 1.5 rows of luma per row.
            locked_2d = 1;
            length = (size_t)pitch * decoder->frame_height + (size_t)pitch * decoder->frame_height / 2;
        } else if (SUCCEEDED(locked)) {
            IMF2DBuffer_Unlock2D(planes);  // bottom-up or empty: read it through Lock instead
            data = NULL;
        }
    }
    DWORD current = 0;
    if (!locked_2d) {
        DWORD maximum = 0;
        if (FAILED(IMFMediaBuffer_Lock(buffer, &data, &maximum, &current)) || !data) {
            if (planes)
                IMF2DBuffer_Release(planes);
            IMFMediaBuffer_Release(buffer);
            return -1;
        }
        length = current;
        pitch = decoder->default_stride != 0 ? (decoder->default_stride < 0 ? -decoder->default_stride : decoder->default_stride)
                                             : (LONG)(decoder->frame_width * bytes_per_sample);
    }
    uint32_t stride = (uint32_t)pitch;
    uint32_t chroma_at = stride * decoder->frame_height;
    MediacodecPicture picture;
    memset(&picture, 0, sizeof picture);
    picture.width = decoder->frame_width;
    picture.height = decoder->frame_height;
    picture.bytes_per_sample = bytes_per_sample;
    picture.planes[0].offset = 0;
    picture.planes[0].column_step = (int32_t)bytes_per_sample;
    picture.planes[0].row_step = (int32_t)stride;
    const GUID *subtype = &decoder->output_subtype;
    if (IsEqualGUID(subtype, &MFVideoFormat_NV12) || IsEqualGUID(subtype, &MFVideoFormat_P010)) {
        picture.planes[1].offset = chroma_at;
        picture.planes[2].offset = chroma_at + bytes_per_sample;
        picture.planes[1].column_step = picture.planes[2].column_step = (int32_t)(2 * bytes_per_sample);
        picture.planes[1].row_step = picture.planes[2].row_step = (int32_t)stride;
    } else {
        // Planar 4:2:0: chroma rows are half as wide. YV12 has V before U.
        uint32_t chroma_bytes = stride / 2 * (decoder->frame_height / 2);
        int v_first = IsEqualGUID(subtype, &MFVideoFormat_YV12);
        picture.planes[1].offset = v_first ? chroma_at + chroma_bytes : chroma_at;
        picture.planes[2].offset = v_first ? chroma_at : chroma_at + chroma_bytes;
        picture.planes[1].column_step = picture.planes[2].column_step = 1;
        picture.planes[1].row_step = picture.planes[2].row_step = (int32_t)(stride / 2);
    }
    size_t needed = (size_t)decoder->width * decoder->height * 4;
    if (needed > decoder->bgra_capacity) {
        uint8_t *grown = realloc(decoder->bgra, needed);
        if (grown) {
            decoder->bgra = grown;
            decoder->bgra_capacity = needed;
        }
    }
    int converted = needed > 0 && needed <= decoder->bgra_capacity
                        ? mediacodec_picture_to_bgra(data, length, &picture, decoder->crop_left, decoder->crop_top, decoder->width, decoder->height,
                                                     decoder->matrix, decoder->full_range, decoder->bgra, decoder->width * 4)
                        : -1;
    if (locked_2d)
        IMF2DBuffer_Unlock2D(planes);
    else
        IMFMediaBuffer_Unlock(buffer);
    if (planes)
        IMF2DBuffer_Release(planes);
    IMFMediaBuffer_Release(buffer);
    if (converted < 0)
        return -1;
    media->frames_converted++;
    output->bgra = decoder->bgra;
    output->width = decoder->width;
    output->height = decoder->height;
    output->stride = decoder->width * 4;
    return 0;
}

// One decoded PCM block to interleaved float (stereo at most) in decoder->pcm.
static int convert_pcm(WindowsDecoder *decoder, IMFSample *sample, PlatformMediaOutput *output)
{
    IMFMediaBuffer *buffer = NULL;
    if (FAILED(IMFSample_ConvertToContiguousBuffer(sample, &buffer)) || !buffer)
        return -1;
    BYTE *data = NULL;
    DWORD maximum = 0;
    DWORD current = 0;
    if (FAILED(IMFMediaBuffer_Lock(buffer, &data, &maximum, &current)) || !data) {
        IMFMediaBuffer_Release(buffer);
        return -1;
    }
    size_t frame_bytes = (size_t)decoder->channels * (decoder->pcm_float ? 4 : 2);
    size_t frames = current / frame_bytes;
    size_t floats = frames * 2 + 2;
    if (floats > decoder->pcm_capacity) {
        float *grown = realloc(decoder->pcm, floats * sizeof *grown);
        if (grown) {
            decoder->pcm = grown;
            decoder->pcm_capacity = floats;
        }
    }
    uint32_t channels = 0;
    long written = decoder->pcm && floats <= decoder->pcm_capacity
                       ? mediacodec_pcm_to_float(data, current, decoder->pcm_float ? MEDIACODEC_PCM_FLOAT : MEDIACODEC_PCM_16BIT, decoder->channels,
                                                 decoder->pcm, decoder->pcm_capacity / 2, &channels)
                       : -1;
    IMFMediaBuffer_Unlock(buffer);
    IMFMediaBuffer_Release(buffer);
    if (written < 0)
        return -1;
    output->pcm = decoder->pcm;
    output->frames = (uint32_t)written;
    output->channels = channels;
    output->sample_rate = decoder->sample_rate;
    return 0;
}

int win32_media_decoder_output(WindowsMedia *media, uint64_t handle, PlatformMediaOutput *output)
{
    WindowsDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return -1;
    if (decoder->drained)
        return 2;
    char text[200];
    for (int attempt = 0; attempt < 4; attempt++) {
        MFT_OUTPUT_DATA_BUFFER buffer;
        memset(&buffer, 0, sizeof buffer);
        buffer.dwStreamID = 0;
        buffer.pSample = decoder->provides_samples ? NULL : decoder->output_sample;
        if (buffer.pSample) {
            IMFMediaBuffer *bytes = NULL;
            if (SUCCEEDED(IMFSample_GetBufferByIndex(buffer.pSample, 0, &bytes)) && bytes) {
                IMFMediaBuffer_SetCurrentLength(bytes, 0);
                IMFMediaBuffer_Release(bytes);
            }
        }
        DWORD status = 0;
        HRESULT result = IMFTransform_ProcessOutput(decoder->transform, 0, 1, &buffer, &status);
        if (buffer.pEvents)
            IMFCollection_Release(buffer.pEvents);
        if (result == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            if (!decoder->draining)
                return 0;
            decoder->drained = 1;
            return 2;
        }
        if (result == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (decoder->provides_samples && buffer.pSample)
                IMFSample_Release(buffer.pSample);
            if (choose_output(media, decoder) < 0) {
                snprintf(text, sizeof text, "%s: no readable output type after a format change", decoder->name);
                set_error(media, text);
                return -1;
            }
            continue;
        }
        if (FAILED(result) || !buffer.pSample) {
            if (decoder->provides_samples && buffer.pSample)
                IMFSample_Release(buffer.pSample);
            snprintf(text, sizeof text, "%s: ProcessOutput failed (0x%08lx)", decoder->name, (unsigned long)(uint32_t)result);
            set_error(media, text);
            return -1;
        }
        IMFSample *sample = buffer.pSample;
        memset(output, 0, sizeof *output);
        LONGLONG time = 0;
        LONGLONG duration = 0;
        IMFSample_GetSampleTime(sample, &time);
        IMFSample_GetSampleDuration(sample, &duration);
        output->pts_us = time / 10;
        output->duration_us = duration / 10;
        int converted = decoder->kind == 1 ? convert_picture(media, decoder, sample, output) : convert_pcm(decoder, sample, output);
        if (decoder->provides_samples)
            IMFSample_Release(sample);
        if (converted < 0) {
            snprintf(text, sizeof text, "%s: %s output is not readable here", decoder->name, decoder->output_name);
            set_error(media, text);
            return -1;
        }
        decoder->outputs++;
        return 1;
    }
    return 0;
}

void win32_media_decoder_flush(WindowsMedia *media, uint64_t handle)
{
    WindowsDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return;
    IMFTransform_ProcessMessage(decoder->transform, MFT_MESSAGE_COMMAND_FLUSH, 0);
    decoder->draining = 0;
    decoder->drained = 0;
}

void win32_media_decoder_close(WindowsMedia *media, uint64_t handle)
{
    WindowsDecoder *decoder = decoder_of(media, handle);
    if (!decoder)
        return;
    release_decoder(decoder);
    media->decoders_closed++;
}

// ---- support and the probe -------------------------------------------------------------------------

// Packets for the probe, made with ffmpeg 7.0.2 (libopus 16 kb/s 20 ms frames of a 440 Hz sine
// at 48 kHz stereo; flac -compression_level 0, 192-sample blocks at 8 kHz mono; libmp3lame
// 8 kb/s at 16 kHz mono, MPEG-2 Layer III): real streams, so a decoder that rejects them
// rejects the layout, not our bytes.
static const uint8_t probe_opus_head[19] = {0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64, 0x01, 0x02,
                                            0x38, 0x01, 0x80, 0xbb, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t probe_opus_packets[180] = {
    0x78, 0x81, 0xa7, 0x5d, 0x6c, 0x7e, 0x40, 0xe6, 0x00, 0x00, 0x0a, 0x3f, 0x64, 0x4c, 0xfd, 0xe7, 0xb4, 0x59, 0x33, 0x26,
    0x4f, 0x56, 0xf1, 0x5d, 0xbd, 0xc8, 0xa3, 0xee, 0x57, 0xa5, 0x65, 0xcb, 0x75, 0x63, 0xae, 0x7d, 0xbe, 0xf2, 0x7d, 0x9e,
    0x7c, 0x6c, 0x72, 0x32, 0x42, 0x0d, 0x1f, 0xbc, 0xd5, 0x37, 0x19, 0xa8, 0x97, 0xa7, 0x18, 0x30, 0xf2, 0x05, 0xbd, 0x75,
    0x7d, 0x24, 0xb4, 0xc8, 0x1e, 0x39, 0x26, 0xd5, 0xa1, 0xaa, 0x75, 0x1e, 0xd0, 0x03, 0x78, 0x9f, 0x67, 0x01, 0xe7, 0xff,
    0x83, 0x5e, 0xf2, 0xa8, 0x9d, 0x28, 0x73, 0x92, 0x4f, 0x4e, 0x55, 0xe0, 0x28, 0xc7, 0xc1, 0x1c, 0x82, 0xd4, 0xed, 0xe7,
    0x90, 0xab, 0x8e, 0x22, 0xa5, 0xc1, 0x7d, 0xcf, 0x1e, 0x2e, 0x44, 0xb0, 0x42, 0x5f, 0xc7, 0xe3, 0x94, 0x77, 0xff, 0x9d,
    0x50, 0xa6, 0xa0, 0xe6, 0x1e, 0x98, 0x78, 0x9a, 0xb2, 0x92, 0x53, 0xaa, 0x48, 0x4a, 0x04, 0x42, 0xbc, 0x18, 0x99, 0xc2,
    0x61, 0xf3, 0x7d, 0xdd, 0xcf, 0xc2, 0xf4, 0x36, 0x58, 0xe8, 0xdd, 0x11, 0xea, 0x3b, 0xc7, 0x56, 0x86, 0x66, 0x5f, 0x59,
    0x4f, 0x77, 0x31, 0xb1, 0xa6, 0x86, 0x2a, 0x72, 0xae, 0x80, 0x19, 0xc2, 0x54, 0x17, 0x92, 0x9c, 0xa5, 0x68, 0x26, 0x12};
static const uint16_t probe_opus_lengths[3] = {74, 52, 54};
static const uint8_t probe_flac_streaminfo[34] = {0x00, 0xc0, 0x00, 0xc0, 0x00, 0x00, 0xa2, 0x00, 0x00, 0xeb, 0x01, 0xf4,
                                                  0x00, 0xf0, 0x00, 0x00, 0x01, 0x40, 0x0a, 0x69, 0xe0, 0x47, 0xb4, 0x7a,
                                                  0xaa, 0x88, 0x56, 0x45, 0x97, 0x68, 0xc0, 0x73, 0xb3, 0xc5};
static const uint8_t probe_flac_frame[235] = {
    0xff, 0xf8, 0x14, 0x08, 0x00, 0x2b, 0x16, 0x00, 0x00, 0x05, 0x6b, 0x0a, 0x32, 0x09, 0xc9, 0xf6, 0xdf, 0x7c, 0x4f, 0x63,
    0x50, 0x98, 0x32, 0x0c, 0xa2, 0x91, 0xc5, 0xfd, 0x25, 0xc6, 0xc3, 0x26, 0xcc, 0x13, 0x24, 0xa7, 0x76, 0xa0, 0xe6, 0xf5,
    0x98, 0x44, 0x81, 0x80, 0x67, 0x15, 0x8f, 0x44, 0x75, 0x36, 0x4a, 0xec, 0x89, 0x2e, 0x4c, 0xf2, 0xc5, 0xee, 0x9b, 0xab,
    0xc0, 0x58, 0x10, 0x85, 0xd1, 0x9c, 0xe5, 0xb3, 0xf9, 0x4d, 0x71, 0x72, 0xa1, 0x7f, 0x96, 0xa6, 0x69, 0x72, 0x41, 0xab,
    0x70, 0xeb, 0x93, 0xcf, 0x22, 0xe8, 0xc8, 0x30, 0x08, 0xa5, 0xb6, 0x75, 0x0a, 0x55, 0xda, 0x56, 0x99, 0xa5, 0xf9, 0x1e,
    0xbf, 0xd7, 0x98, 0x46, 0x3a, 0x0a, 0x83, 0x38, 0xc2, 0x25, 0x99, 0x5c, 0x11, 0xbf, 0xee, 0x12, 0x8c, 0xc9, 0x31, 0x49,
    0xd6, 0x5b, 0xf7, 0xc3, 0x7c, 0x35, 0x8a, 0x23, 0x18, 0xcc, 0x27, 0x9b, 0x9e, 0x11, 0x5d, 0x6d, 0x32, 0x5c, 0xc7, 0x32,
    0x4a, 0x37, 0x0f, 0xec, 0x8f, 0x23, 0x10, 0x9c, 0x30, 0x8c, 0xa2, 0xa1, 0xdc, 0x84, 0x9c, 0xd5, 0x60, 0x91, 0xe5, 0xf9,
    0x9a, 0x55, 0xbc, 0xd1, 0xb4, 0xb9, 0x4b, 0xc2, 0x28, 0xba, 0x34, 0x0b, 0x27, 0xc2, 0x72, 0xb2, 0xfd, 0xd5, 0xe4, 0x19,
    0x72, 0x66, 0x96, 0xaf, 0xd5, 0x2d, 0xbd, 0xd2, 0x88, 0x80, 0x2d, 0x8c, 0xe2, 0xe8, 0x84, 0x57, 0x62, 0x56, 0xa7, 0x5e,
    0x25, 0xc9, 0x8e, 0x5f, 0x91, 0x2b, 0x5c, 0xda, 0x24, 0xb3, 0xb8, 0xae, 0x33, 0x8c, 0x02, 0x41, 0x81, 0xb1, 0x2e, 0x8b,
    0x73, 0x94, 0xe6, 0x69, 0x82, 0x4a, 0xb2, 0x77, 0xe3, 0x90, 0x0e, 0x22, 0x90, 0x27, 0x7a};
static const uint8_t probe_mp3_frames[216] = {
    0xff, 0xf3, 0x18, 0xc4, 0x00, 0x04, 0xf8, 0x02, 0xcd, 0xc1, 0x43, 0x00, 0x01, 0xfd, 0x00, 0x26, 0x89, 0x0f, 0x0f, 0x0f,
    0x0f, 0x7c, 0x0f, 0x0f, 0x0f, 0x00, 0x71, 0x9f, 0xfe, 0x3f, 0x3f, 0xff, 0x10, 0x49, 0x2f, 0x2f, 0xff, 0xf3, 0x18, 0xc4,
    0x03, 0x05, 0xb8, 0x6a, 0xc0, 0x01, 0x91, 0x30, 0x01, 0x18, 0xd7, 0x44, 0x63, 0x41, 0xb6, 0x82, 0xd0, 0x0d, 0x89, 0x21,
    0xc0, 0xaf, 0x16, 0x8c, 0x89, 0xde, 0x23, 0x78, 0x15, 0xff, 0xd2, 0x29, 0xff, 0xf3, 0x18, 0xc4, 0x03, 0x05, 0xa8, 0x5e,
    0x88, 0x01, 0xd4, 0x00, 0x00, 0x15, 0x87, 0x24, 0x07, 0x09, 0x03, 0x84, 0x08, 0x0f, 0xe8, 0xa0, 0x01, 0x00, 0x18, 0x94,
    0x2f, 0x88, 0xfb, 0x2a, 0xb2, 0xfe, 0x64, 0xe1, 0xff, 0xf3, 0x18, 0xc4, 0x03, 0x05, 0x70, 0x62, 0x70, 0x00, 0x01, 0xb8,
    0x24, 0x30, 0x12, 0xf9, 0x11, 0x85, 0x0c, 0x65, 0xca, 0x34, 0x78, 0x89, 0x72, 0xc5, 0x8b, 0xaa, 0xed, 0xc8, 0xac, 0xf6,
    0xb5, 0xba, 0x92, 0xb7, 0xff, 0xf3, 0x18, 0xc4, 0x04, 0x05, 0xf8, 0x62, 0x6c, 0x00, 0x00, 0x78, 0x20, 0x41, 0x55, 0xc1,
    0x81, 0xa3, 0x27, 0xfe, 0x0d, 0x88, 0x2c, 0x03, 0x00, 0xd5, 0x38, 0x20, 0x0c, 0xd6, 0xa2, 0xf6, 0x3b, 0xab, 0xa9, 0x38,
    0xff, 0xf3, 0x18, 0xc4, 0x03, 0x05, 0xa8, 0x5e, 0x68, 0x00, 0x02, 0x78, 0x25, 0x7e, 0x10, 0xc5, 0xc7, 0x82, 0x00, 0x6a,
    0x90, 0x9c, 0x10, 0x30, 0x3e, 0x95, 0x64, 0x02, 0x24, 0xfe, 0xa1, 0xb9, 0x52, 0xcc, 0x60, 0xa1};

// Decodes the probe stream for one codec with one layout. 1 when PCM came out.
static int probe_decodes(WindowsMedia *media, int index, int layout)
{
    const CodecEntry *codec = &codecs[index];
    uint8_t flac_header[8 + 34];
    PlatformMediaConfig config;
    memset(&config, 0, sizeof config);
    config.kind = 2;
    const uint8_t *packets = NULL;
    const uint16_t *lengths = NULL;
    uint16_t mp3_lengths[6] = {36, 36, 36, 36, 36, 36};
    uint16_t flac_lengths[1] = {sizeof probe_flac_frame};
    uint32_t count = 0;
    int64_t packet_us = 0;
    if (codec->probe == PROBE_OPUS) {
        config.codec = "opus";
        config.extra = probe_opus_head;
        config.extra_length = sizeof probe_opus_head;
        config.sample_rate = 48000;
        config.channels = 2;
        packets = probe_opus_packets;
        lengths = probe_opus_lengths;
        count = 3;
        packet_us = 20000;
    } else if (codec->probe == PROBE_FLAC) {
        memcpy(flac_header, "fLaC", 4);
        flac_header[4] = 0x80;  // the last metadata block, STREAMINFO
        flac_header[5] = 0;
        flac_header[6] = 0;
        flac_header[7] = 34;
        memcpy(flac_header + 8, probe_flac_streaminfo, 34);
        config.codec = "flac";
        config.extra = flac_header;
        config.extra_length = sizeof flac_header;
        config.sample_rate = 8000;
        config.channels = 1;
        packets = probe_flac_frame;
        lengths = flac_lengths;
        count = 1;
        packet_us = 24000;
    } else {
        config.codec = "mp3";
        config.sample_rate = 16000;
        config.channels = 1;
        packets = probe_mp3_frames;
        lengths = mp3_lengths;
        count = 6;
        packet_us = 36000;
    }
    media->probes++;
    uint64_t handle = open_decoder(media, &config, index, layout, 0);
    if (!handle)
        return 0;
    uint64_t frames = 0;
    size_t at = 0;
    int broken = 0;
    for (uint32_t packet = 0; packet < count && !broken; packet++) {
        PlatformMediaSample sample;
        memset(&sample, 0, sizeof sample);
        sample.bytes = packets + at;
        sample.length = lengths[packet];
        sample.pts_us = (int64_t)packet * packet_us;
        sample.dts_us = sample.pts_us;
        sample.duration_us = packet_us;
        sample.keyframe = 1;
        at += lengths[packet];
        for (int attempt = 0; attempt < 8; attempt++) {
            int fed = win32_media_decoder_feed(media, handle, &sample);
            if (fed < 0)
                broken = 1;
            if (fed != 1)
                break;
            PlatformMediaOutput output;
            if (win32_media_decoder_output(media, handle, &output) == 1)
                frames += output.frames;
        }
    }
    if (!broken)
        win32_media_decoder_feed(media, handle, NULL);
    for (int attempt = 0; attempt < 64 && !broken; attempt++) {
        PlatformMediaOutput output;
        int result = win32_media_decoder_output(media, handle, &output);
        if (result == 1)
            frames += output.frames;
        else
            break;
    }
    release_decoder(&media->decoders[handle - 1]);
    return frames > 0;
}

// The process's answer for one codec: an MFT exists, and (for the undocumented ones) a layout
// decodes. 1 yes, -1 no.
static int codec_answer(WindowsMedia *media, int index)
{
    WindowsCodecAnswer *answer = &media->answers[index];
    if (answer->supported)
        return answer->supported;
    answer->supported = -1;
    if (media_ready(media) < 0)
        return -1;
    const CodecEntry *codec = &codecs[index];
    MFT_REGISTER_TYPE_INFO info;
    info.guidMajorType = codec->kind == 1 ? MFMediaType_Video : MFMediaType_Audio;
    info.guidSubtype = *codec->subtype;
    IMFActivate **activates = NULL;
    UINT32 count = 0;
    HRESULT result = media->api.enumerate(codec->kind == 1 ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER, ENUMERATE_FLAGS, &info, NULL,
                                          &activates, &count);
    for (UINT32 at = 0; SUCCEEDED(result) && at < count; at++)
        IMFActivate_Release(activates[at]);
    if (activates)
        media->api.task_memory_free(activates);
    if (FAILED(result) || count == 0)
        return -1;
    if (codec->probe == PROBE_NONE) {
        answer->supported = 1;
        return 1;
    }
    for (int layout = 0; layout < codec->layouts; layout++) {
        if (probe_decodes(media, index, layout)) {
            answer->layout = layout;
            answer->supported = 1;
            return 1;
        }
    }
    char text[160];
    snprintf(text, sizeof text, "%s: the decoder MFT decoded none of the probe's %d layouts", codec->label, codec->layouts);
    set_error(media, text);
    return -1;
}

int win32_media_supports(WindowsMedia *media, const char *codec)
{
    MediacodecType type;
    if (mediacodec_type(codec, &type) < 0)
        return 0;
    int index = codec_index(type.mime);
    if (index < 0 || !windows_allows(index, &type))
        return 0;
    return codec_answer(media, index) > 0;
}

uint64_t win32_media_decoder_open(WindowsMedia *media, const PlatformMediaConfig *config)
{
    char text[200];
    MediacodecType type;
    int index = mediacodec_type(config->codec, &type) == 0 ? codec_index(type.mime) : -1;
    if (index < 0) {
        snprintf(text, sizeof text, "Media Foundation has no type for %s here", config->codec);
        set_error(media, text);
        return 0;
    }
    if (codec_answer(media, index) < 0) {
        snprintf(text, sizeof text, "no %s decoder: %s", codecs[index].label, media->loaded < 0 ? media->load_error : "none found or none decodes");
        set_error(media, text);
        return 0;
    }
    return open_decoder(media, config, index, media->answers[index].layout, 1);
}

// ---- the audio sink: the caller's side -----------------------------------------------------------------

static WindowsSink *sink_of(WindowsMedia *media, uint64_t handle)
{
    if (handle == 0 || handle > WINDOWS_MEDIA_SINKS || !media->sinks[handle - 1].ring)
        return NULL;
    return &media->sinks[handle - 1];
}

static float gain_of(const WindowsSink *sink)
{
    uint32_t bits = atomic_load_explicit(&((WindowsSink *)sink)->gain_bits, memory_order_relaxed);
    float gain;
    memcpy(&gain, &bits, sizeof gain);
    return gain;
}

static void release_device(WindowsSink *sink)
{
    if (sink->clock)
        IAudioClock_Release(sink->clock);
    if (sink->render)
        IAudioRenderClient_Release(sink->render);
    if (sink->client)
        IAudioClient_Release(sink->client);
    if (sink->device)
        IMMDevice_Release(sink->device);
    sink->clock = NULL;
    sink->render = NULL;
    sink->client = NULL;
    sink->device = NULL;
}

// The default render endpoint, shared mode, event driven, converting our float format to the
// engine's mix format. On the opening thread, or the render thread after a device loss.
static HRESULT open_device(WindowsMedia *media, WindowsSink *sink)
{
    IMMDeviceEnumerator *enumerator = NULL;
    HRESULT result = media->api.create_device_enumerator(&enumerator);
    if (SUCCEEDED(result))
        result = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &sink->device);
    if (enumerator)
        IMMDeviceEnumerator_Release(enumerator);
    if (SUCCEEDED(result))
        result = IMMDevice_Activate(sink->device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&sink->client);
    WAVEFORMATEX format;
    memset(&format, 0, sizeof format);
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = (WORD)sink->channels;
    format.nSamplesPerSec = sink->sample_rate;
    format.wBitsPerSample = 32;
    format.nBlockAlign = (WORD)(sink->channels * 4);
    format.nAvgBytesPerSec = sink->sample_rate * format.nBlockAlign;
    format.cbSize = 0;
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                  AUDCLNT_STREAMFLAGS_NOPERSIST;
    if (SUCCEEDED(result))
        result = IAudioClient_Initialize(sink->client, AUDCLNT_SHAREMODE_SHARED, flags, DEVICE_BUFFER_100NS, 0, &format, NULL);
    if (SUCCEEDED(result))
        result = IAudioClient_SetEventHandle(sink->client, sink->device_event);
    if (SUCCEEDED(result))
        result = IAudioClient_GetBufferSize(sink->client, &sink->device_frames);
    REFERENCE_TIME period = 0;
    if (SUCCEEDED(result))
        result = IAudioClient_GetDevicePeriod(sink->client, &period, NULL);
    if (SUCCEEDED(result))
        result = IAudioClient_GetService(sink->client, &IID_IAudioRenderClient, (void **)&sink->render);
    if (SUCCEEDED(result))
        result = IAudioClient_GetService(sink->client, &IID_IAudioClock, (void **)&sink->clock);
    if (SUCCEEDED(result))
        result = IAudioClock_GetFrequency(sink->clock, &sink->clock_frequency);
    if (SUCCEEDED(result) && (sink->clock_frequency == 0 || sink->device_frames == 0))
        result = E_FAIL;
    if (FAILED(result)) {
        release_device(sink);
        return result;
    }
    sink->period_frames = (UINT32)((int64_t)period * sink->sample_rate / 10000000);
    if (sink->period_frames == 0 || sink->period_frames > sink->device_frames)
        sink->period_frames = sink->device_frames / 2 > 0 ? sink->device_frames / 2 : 1;
    sink->running = 0;
    sink->given = 0;
    sink->run_count = 0;
    sink->lost = 0;
    sink->silent_time = 0;
    atomic_store_explicit(&sink->device_state, 1, memory_order_relaxed);
    return S_OK;
}

static DWORD WINAPI sink_thread(void *argument)
{
    WindowsSink *sink = argument;
    WindowsMedia *media = (WindowsMedia *)sink->owner;
    HRESULT com = media->api.com_initialize();
    HANDLE task = media->api.priority_begin ? media->api.priority_begin() : NULL;
    while (!atomic_load_explicit(&sink->closing, memory_order_acquire)) {
        win32_media_sink_render(media, sink);
        // Without a device the ring drains on the clock: wake often enough for a smooth one.
        media->api.wait(sink->device_event, sink->command, sink->lost ? 10 : 200);
    }
    if (sink->running && sink->client)
        IAudioClient_Stop(sink->client);
    sink->running = 0;
    if (task && media->api.priority_end)
        media->api.priority_end(task);
    if (SUCCEEDED(com))
        media->api.com_uninitialize();
    return 0;
}

uint64_t win32_media_audio_open(WindowsMedia *media, uint32_t sample_rate, uint32_t channels)
{
    if (sample_rate < 8000 || sample_rate > 384000 || channels == 0 || channels > 2)
        return 0;
    WindowsSink *sink = NULL;
    for (uint32_t index = 0; index < WINDOWS_MEDIA_SINKS && !sink; index++)
        if (!media->sinks[index].ring)
            sink = &media->sinks[index];
    if (!sink) {
        set_error(media, "every audio sink slot is in use");
        return 0;
    }
    com_on_this_thread(media);
    memset(sink, 0, sizeof *sink);
    sink->owner = media;
    sink->sample_rate = sample_rate;
    sink->channels = channels;
    sink->ring_frames = sample_rate * WINDOWS_SINK_RING_SECONDS;
    sink->paused = 1;
    float unity = 1.0f;
    uint32_t bits;
    memcpy(&bits, &unity, sizeof bits);
    atomic_store(&sink->gain_bits, bits);
    atomic_store(&sink->want_paused, 1);
    // The ring only: the device stream and the render thread wait for the first play, so a
    // preloaded element that never plays costs the OS nothing (the owner's m51 had four).
    float *ring = malloc((size_t)sink->ring_frames * channels * sizeof *ring);
    sink->command = media->api.create_event();
    sink->device_event = media->api.create_event();
    if (!ring || !sink->command || !sink->device_event) {
        set_error(media, "out of memory for an audio sink");
        if (sink->command)
            media->api.close_handle(sink->command);
        if (sink->device_event)
            media->api.close_handle(sink->device_event);
        free(ring);
        memset(sink, 0, sizeof *sink);
        return 0;
    }
    sink->ring = ring;
    sink->lost = 1;
    media->sinks_opened++;
    return (uint64_t)(sink - media->sinks) + 1;
}

uint32_t win32_media_audio_write(WindowsMedia *media, uint64_t handle, const float *pcm, uint32_t frames)
{
    WindowsSink *sink = sink_of(media, handle);
    if (!sink || frames == 0)
        return 0;
    int64_t read = atomic_load_explicit(&sink->read_position, memory_order_acquire);
    int64_t free_frames = (int64_t)sink->ring_frames - (sink->written - read);
    uint32_t take = free_frames < (int64_t)frames ? (uint32_t)(free_frames > 0 ? free_frames : 0) : frames;
    uint32_t at = (uint32_t)(sink->written % sink->ring_frames);
    uint32_t first = sink->ring_frames - at < take ? sink->ring_frames - at : take;
    memcpy(sink->ring + (size_t)at * sink->channels, pcm, (size_t)first * sink->channels * sizeof *pcm);
    memcpy(sink->ring, pcm + (size_t)first * sink->channels, (size_t)(take - first) * sink->channels * sizeof *pcm);
    sink->written += take;
    atomic_store_explicit(&sink->ring_written, sink->written, memory_order_release);
    return take;
}

// Frames heard, the core's numbering: the render thread's reading, carried forward to now by
// the QPC clock (at most 200 ms, never past the ring frames queued behind it). Never goes back.
int64_t win32_media_audio_position(WindowsMedia *media, uint64_t handle)
{
    WindowsSink *sink = sink_of(media, handle);
    if (!sink)
        return -1;
    if (sink->paused)
        return sink->reported;
    int64_t heard = 0;
    int64_t time = 0;
    int64_t ahead = 0;
    uint32_t flush = 0;
    int running = 0;
    int consistent = 0;
    for (int attempt = 0; attempt < 16 && !consistent; attempt++) {
        uint32_t before = atomic_load_explicit(&sink->sequence, memory_order_acquire);
        if (before & 1)
            continue;
        heard = atomic_load_explicit(&sink->published_heard, memory_order_relaxed);
        time = atomic_load_explicit(&sink->published_time, memory_order_relaxed);
        ahead = atomic_load_explicit(&sink->published_ahead, memory_order_relaxed);
        flush = atomic_load_explicit(&sink->published_flush, memory_order_relaxed);
        running = atomic_load_explicit(&sink->published_running, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        consistent = atomic_load_explicit(&sink->sequence, memory_order_relaxed) == before;
    }
    // A flush the render thread has not acted on yet: what it says is from before it.
    if (!consistent || flush != sink->flush_generation)
        return sink->reported;
    if (running) {
        int64_t elapsed = media->api.now_100ns() - time;
        if (elapsed > EXTRAPOLATE_MAXIMUM_100NS)
            elapsed = EXTRAPOLATE_MAXIMUM_100NS;
        int64_t extra = elapsed > 0 ? elapsed * (int64_t)sink->sample_rate / 10000000 : 0;
        heard += extra < ahead ? extra : ahead;
    }
    int64_t position = heard - sink->dropped;
    if (position > sink->written - sink->dropped)
        position = sink->written - sink->dropped;
    if (position < sink->reported)
        position = sink->reported;
    sink->reported = position;
    return position;
}

void win32_media_audio_pause(WindowsMedia *media, uint64_t handle, int paused)
{
    WindowsSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    if (paused && !sink->paused)
        win32_media_audio_position(media, handle);  // the position stays where it was heard
    sink->paused = paused;
    atomic_store_explicit(&sink->want_paused, paused, memory_order_release);
    if (!paused && !sink->thread) {
        atomic_store_explicit(&sink->played, 1, memory_order_release);
        sink->thread = media->api.start_thread(sink_thread, sink);
        if (!sink->thread)
            set_error(media, "the audio render thread did not start: this sink stays silent");
    }
    media->api.set_event(sink->command);
}

// Drops what was written and not heard: the frames between the position heard and what was
// written leave the core's numbering, and the render thread skips the ring to here (and
// resets the device) on its next wake.
void win32_media_audio_flush(WindowsMedia *media, uint64_t handle)
{
    WindowsSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    win32_media_audio_position(media, handle);
    sink->dropped = sink->written - sink->reported;
    sink->flush_generation++;
    atomic_store_explicit(&sink->flush_to, sink->written, memory_order_relaxed);
    atomic_store_explicit(&sink->flush_asked, sink->flush_generation, memory_order_release);
    media->api.set_event(sink->command);
}

void win32_media_audio_volume(WindowsMedia *media, uint64_t handle, float gain)
{
    WindowsSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    if (!(gain >= 0.0f))
        gain = 0.0f;  // NaN included
    uint32_t bits;
    memcpy(&bits, &gain, sizeof bits);
    atomic_store_explicit(&sink->gain_bits, bits, memory_order_relaxed);
}

void win32_media_audio_close(WindowsMedia *media, uint64_t handle)
{
    WindowsSink *sink = sink_of(media, handle);
    if (!sink)
        return;
    atomic_store_explicit(&sink->closing, 1, memory_order_release);
    media->api.set_event(sink->command);
    if (sink->thread) {
        media->api.join_thread(sink->thread);
        media->api.close_handle(sink->thread);
    }
    // The render thread has ended: the device objects are this thread's again.
    if (sink->running && sink->client)
        IAudioClient_Stop(sink->client);
    release_device(sink);
    media->api.close_handle(sink->command);
    media->api.close_handle(sink->device_event);
    free(sink->ring);
    memset(sink, 0, sizeof *sink);
    media->sinks_closed++;
}

// ---- the audio sink: the render thread -------------------------------------------------------------------

static void publish(WindowsMedia *media, WindowsSink *sink, int64_t time, int64_t ahead, int running)
{
    (void)media;
    uint32_t sequence = atomic_load_explicit(&sink->sequence, memory_order_relaxed);
    atomic_store_explicit(&sink->sequence, sequence + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&sink->published_heard, sink->heard, memory_order_relaxed);
    atomic_store_explicit(&sink->published_time, time, memory_order_relaxed);
    atomic_store_explicit(&sink->published_ahead, ahead, memory_order_relaxed);
    atomic_store_explicit(&sink->published_flush, sink->flush_done, memory_order_relaxed);
    atomic_store_explicit(&sink->published_running, running, memory_order_relaxed);
    atomic_store_explicit(&sink->sequence, sequence + 2, memory_order_release);
}

// The device went away: what it held counts as heard (the clock moves past that bit of sound),
// and a new device is opened now or on a later wake.
static void lose_device(WindowsMedia *media, WindowsSink *sink, HRESULT result)
{
    atomic_store_explicit(&sink->render_error, (uint32_t)result, memory_order_relaxed);
    if (result != AUDCLNT_E_DEVICE_INVALIDATED)
        return;
    sink->heard = sink->ring_read;
    release_device(sink);
    sink->running = 0;
    sink->given = 0;
    sink->run_count = 0;
    sink->lost = 1;
    atomic_fetch_add_explicit(&sink->reopened, 1, memory_order_relaxed);
    if (FAILED(open_device(media, sink)))
        sink->retry_at = media->api.now_100ns() + 5000000;
}

// No device (none at play, or the last one went away and no other opened): the ring drains at
// the stream's rate on the QPC clock, unheard, so the media clock and the video go on as they
// would with no sound card; a device is looked for every half second.
static void render_silently(WindowsMedia *media, WindowsSink *sink, int64_t now, int want_paused)
{
    atomic_store_explicit(&sink->device_state, 2, memory_order_relaxed);
    int64_t available = atomic_load_explicit(&sink->ring_written, memory_order_acquire) - sink->ring_read;
    if (want_paused || sink->silent_time == 0) {
        sink->silent_time = want_paused ? 0 : now;
        publish(media, sink, now, available, !want_paused);
        return;
    }
    int64_t due = (now - sink->silent_time) * (int64_t)sink->sample_rate / 10000000;
    int64_t take = due < available ? due : available;
    sink->ring_read += take;
    sink->heard = sink->ring_read;
    atomic_store_explicit(&sink->read_position, sink->ring_read, memory_order_release);
    // The clock waits where the ring ran dry, as a device does: no burst when audio comes back.
    sink->silent_time = take < due ? now : sink->silent_time + take * 10000000 / (int64_t)sink->sample_rate;
    publish(media, sink, now, available - take, 1);
}

static void add_run(WindowsSink *sink, int64_t device_start, int64_t length, int64_t ring_start)
{
    if (sink->run_count > 0) {
        WindowsSinkRun *last = &sink->runs[sink->run_count - 1];
        int both_silence = last->ring_start < 0 && ring_start < 0;
        int ring_continues = last->ring_start >= 0 && ring_start >= 0 && last->ring_start + last->length == ring_start;
        if (last->device_start + last->length == device_start && (both_silence || ring_continues)) {
            last->length += length;
            return;
        }
    }
    if (sink->run_count == WINDOWS_SINK_RUNS) {
        // Never expected (a 100 ms buffer holds a few runs): count the oldest as played.
        if (sink->runs[0].ring_start >= 0)
            sink->heard = sink->runs[0].ring_start + sink->runs[0].length;
        memmove(sink->runs, sink->runs + 1, (WINDOWS_SINK_RUNS - 1) * sizeof sink->runs[0]);
        sink->run_count--;
    }
    WindowsSinkRun *run = &sink->runs[sink->run_count++];
    run->device_start = device_start;
    run->length = length;
    run->ring_start = ring_start;
}

void win32_media_sink_render(WindowsMedia *media, WindowsSink *sink)
{
    // A flush: the device's buffer and the ring up to the flush point go unheard.
    uint32_t asked = atomic_load_explicit(&sink->flush_asked, memory_order_acquire);
    if (asked != sink->flush_done) {
        int64_t to = atomic_load_explicit(&sink->flush_to, memory_order_relaxed);
        if (sink->client && !sink->lost) {
            if (sink->running)
                IAudioClient_Stop(sink->client);
            IAudioClient_Reset(sink->client);
        }
        sink->running = 0;
        sink->given = 0;
        sink->run_count = 0;
        if (to > sink->ring_read)
            sink->ring_read = to;
        sink->heard = sink->ring_read;
        atomic_store_explicit(&sink->read_position, sink->ring_read, memory_order_release);
        sink->flush_done = asked;
    }
    int64_t now = media->api.now_100ns();
    int want_paused = atomic_load_explicit(&sink->want_paused, memory_order_acquire);
    if (sink->lost) {
        if (!atomic_load_explicit(&sink->played, memory_order_acquire)) {
            publish(media, sink, now, 0, 0);  // a preload: no device until it plays
            return;
        }
        if (now >= sink->retry_at && FAILED(open_device(media, sink)))
            sink->retry_at = now + 5000000;
        if (sink->lost) {
            render_silently(media, sink, now, want_paused);
            return;
        }
    }
    if (want_paused && sink->running) {
        IAudioClient_Stop(sink->client);
        sink->running = 0;
    }
    // The clock: device frames played -> ring frames heard, through the runs. ahead: the ring
    // frames queued right behind the position, up to the first silence (the clock may be
    // carried that far between wakes, no further).
    int64_t time = now;
    int64_t ahead = 0;
    int counting = 1;
    if (sink->given > 0) {
        UINT64 position = 0;
        UINT64 counter = 0;
        HRESULT result = IAudioClock_GetPosition(sink->clock, &position, &counter);
        if (FAILED(result)) {
            lose_device(media, sink, result);
            publish(media, sink, now, 0, 0);
            return;
        }
        int64_t played = (int64_t)(position * sink->sample_rate / sink->clock_frequency);
        if (played > sink->given)
            played = sink->given;
        time = counter > 0 ? (int64_t)counter : now;
        int64_t heard = sink->heard;
        uint32_t keep_from = sink->run_count;
        for (uint32_t index = 0; index < sink->run_count; index++) {
            const WindowsSinkRun *run = &sink->runs[index];
            int64_t end = run->device_start + run->length;
            if (end <= played) {
                if (run->ring_start >= 0)
                    heard = run->ring_start + run->length;
                continue;
            }
            if (keep_from == sink->run_count)
                keep_from = index;
            int64_t consumed = played > run->device_start ? played - run->device_start : 0;
            if (run->ring_start >= 0) {
                if (consumed > 0)
                    heard = run->ring_start + consumed;
                if (counting)
                    ahead += run->length - consumed;
            } else {
                counting = 0;  // silence: the clock waits here
            }
        }
        memmove(sink->runs, sink->runs + keep_from, (sink->run_count - keep_from) * sizeof sink->runs[0]);
        sink->run_count -= keep_from;
        if (heard > sink->heard)
            sink->heard = heard;
    }
    // Fill the device's buffer from the ring; silence only to keep one period queued while
    // playing (more would delay the next real audio by that much).
    UINT32 padding = 0;
    HRESULT result = IAudioClient_GetCurrentPadding(sink->client, &padding);
    if (FAILED(result)) {
        lose_device(media, sink, result);
        publish(media, sink, now, 0, 0);
        return;
    }
    UINT32 room = padding < sink->device_frames ? sink->device_frames - padding : 0;
    int64_t available = atomic_load_explicit(&sink->ring_written, memory_order_acquire) - sink->ring_read;
    UINT32 take = available < (int64_t)room ? (UINT32)available : room;
    UINT32 silence = 0;
    if (!want_paused && sink->running && padding + take < sink->period_frames) {
        silence = sink->period_frames - padding - take;
        if (silence > room - take)
            silence = room - take;
    }
    if (silence > 0 && !sink->was_short)
        atomic_fetch_add_explicit(&sink->ran_short, 1, memory_order_relaxed);
    sink->was_short = silence > 0;
    if (take + silence > 0) {
        BYTE *data = NULL;
        result = IAudioRenderClient_GetBuffer(sink->render, take + silence, &data);
        if (FAILED(result) || !data) {
            lose_device(media, sink, FAILED(result) ? result : E_FAIL);
            publish(media, sink, now, 0, 0);
            return;
        }
        float *out = (float *)data;
        uint32_t channels = sink->channels;
        uint32_t at = (uint32_t)(sink->ring_read % sink->ring_frames);
        uint32_t first = sink->ring_frames - at < take ? sink->ring_frames - at : take;
        memcpy(out, sink->ring + (size_t)at * channels, (size_t)first * channels * sizeof *out);
        memcpy(out + (size_t)first * channels, sink->ring, (size_t)(take - first) * channels * sizeof *out);
        float gain = gain_of(sink);
        if (gain != 1.0f) {
            for (size_t index = 0; index < (size_t)take * channels; index++)
                out[index] *= gain;
        }
        memset(out + (size_t)take * channels, 0, (size_t)silence * channels * sizeof *out);
        result = IAudioRenderClient_ReleaseBuffer(sink->render, take + silence, 0);
        if (FAILED(result)) {
            lose_device(media, sink, result);
            publish(media, sink, now, 0, 0);
            return;
        }
        if (take > 0)
            add_run(sink, sink->given, take, sink->ring_read);
        if (counting)
            ahead += take;
        if (silence > 0)
            add_run(sink, sink->given + take, silence, -1);
        sink->given += take + silence;
        sink->ring_read += take;
        atomic_store_explicit(&sink->read_position, sink->ring_read, memory_order_release);
    }
    if (!want_paused && !sink->running && sink->given > 0) {
        result = IAudioClient_Start(sink->client);
        if (FAILED(result)) {
            lose_device(media, sink, result);
            publish(media, sink, now, 0, 0);
            return;
        }
        sink->running = 1;
        time = media->api.now_100ns();
    }
    publish(media, sink, time, ahead, sink->running);
}

// ---- about:media and the end ------------------------------------------------------------------------

// canPlayType's answers are cached from the core thread, so the media thread's way to the MFTs
// (decoder_open) would otherwise make MF objects on a thread that never initialised COM.
void win32_media_thread_begin(WindowsMedia *media)
{
    com_on_this_thread(media);
}

void win32_media_status(WindowsMedia *media, char *text, size_t capacity)
{
    if (capacity == 0)
        return;
    text[0] = 0;
    uint32_t decoders = 0;
    for (uint32_t index = 0; index < WINDOWS_MEDIA_DECODERS; index++)
        decoders += media->decoders[index].transform ? 1 : 0;
    uint32_t sinks = 0;
    for (uint32_t index = 0; index < WINDOWS_MEDIA_SINKS; index++)
        sinks += media->sinks[index].ring ? 1 : 0;
    int written;
    if (media->loaded < 0)
        written = snprintf(text, capacity, "Media Foundation unavailable: %s", media->load_error);
    else
        written = snprintf(text, capacity, "Media Foundation, software decoder MFTs%s", media->loaded ? "" : " (not loaded yet)");
    size_t at = written > 0 ? (size_t)written : 0;
    for (int index = 0; index < WINDOWS_MEDIA_CODECS && at < capacity; index++) {
        const WindowsCodecAnswer *answer = &media->answers[index];
        if (!answer->supported)
            continue;
        if (codecs[index].probe != PROBE_NONE && answer->supported > 0)
            written = snprintf(text + at, capacity - at, ", %s yes (layout %d)", codecs[index].label, answer->layout);
        else
            written = snprintf(text + at, capacity - at, ", %s %s", codecs[index].label, answer->supported > 0 ? "yes" : "no");
        at += written > 0 ? (size_t)written : 0;
    }
    if (at < capacity) {
        written = snprintf(text + at, capacity - at, "; decoders %u open in all tabs (%llu opened, %llu closed)", decoders,
                           (unsigned long long)media->decoders_opened, (unsigned long long)media->decoders_closed);
        at += written > 0 ? (size_t)written : 0;
    }
    for (uint32_t index = 0; index < WINDOWS_MEDIA_DECODERS && at < capacity; index++) {
        const WindowsDecoder *decoder = &media->decoders[index];
        if (!decoder->transform)
            continue;
        written = snprintf(text + at, capacity - at, "; %s (%s; %llu in, %llu out)", decoder->name, decoder->output_name,
                           (unsigned long long)decoder->samples, (unsigned long long)decoder->outputs);
        at += written > 0 ? (size_t)written : 0;
    }
    uint32_t on_device = 0;
    for (uint32_t index = 0; index < WINDOWS_MEDIA_SINKS; index++)
        on_device += media->sinks[index].ring && atomic_load_explicit(&media->sinks[index].device_state, memory_order_relaxed) == 1 ? 1 : 0;
    if (at < capacity) {
        written = snprintf(text + at, capacity - at, "; WASAPI sinks %u open in all tabs (%u on a device; %llu opened, %llu closed)", sinks, on_device,
                           (unsigned long long)media->sinks_opened, (unsigned long long)media->sinks_closed);
        at += written > 0 ? (size_t)written : 0;
    }
    for (uint32_t index = 0; index < WINDOWS_MEDIA_SINKS && at < capacity; index++) {
        WindowsSink *sink = &media->sinks[index];
        if (!sink->ring)
            continue;
        int64_t read = atomic_load_explicit(&sink->read_position, memory_order_acquire);
        int64_t held = sink->written - read;
        uint32_t error = atomic_load_explicit(&sink->render_error, memory_order_relaxed);
        static const char *states[3] = {"not played yet, no device", "on a device", "no device: playing silently"};
        int state = atomic_load_explicit(&sink->device_state, memory_order_relaxed);
        written = snprintf(text + at, capacity - at, "; %u Hz %u ch (%s): ring %lld of %u ms, ran short %u, devices lost %u%s", sink->sample_rate,
                           sink->channels, states[state >= 0 && state <= 2 ? state : 0], (long long)(held * 1000 / sink->sample_rate),
                           WINDOWS_SINK_RING_SECONDS * 1000, (unsigned)atomic_load_explicit(&sink->ran_short, memory_order_relaxed),
                           (unsigned)atomic_load_explicit(&sink->reopened, memory_order_relaxed), sink->paused ? ", paused" : "");
        at += written > 0 ? (size_t)written : 0;
        if (error && at < capacity) {
            written = snprintf(text + at, capacity - at, ", device error 0x%08lx", (unsigned long)error);
            at += written > 0 ? (size_t)written : 0;
        }
    }
    if (at < capacity) {
        written = snprintf(text + at, capacity - at, "; pictures converted %llu; probes %llu", (unsigned long long)media->frames_converted,
                           (unsigned long long)media->probes);
        at += written > 0 ? (size_t)written : 0;
    }
    if (at < capacity && media->last_error[0])
        snprintf(text + at, capacity - at, "; last error: %s", media->last_error);
}

void win32_media_init(WindowsMedia *media, const WindowsMediaApi *api)
{
    memset(media, 0, sizeof *media);
    media->api = *api;
}

void win32_media_free(WindowsMedia *media)
{
    for (uint32_t index = 0; index < WINDOWS_MEDIA_DECODERS; index++)
        if (media->decoders[index].transform)
            win32_media_decoder_close(media, index + 1);
    for (uint32_t index = 0; index < WINDOWS_MEDIA_SINKS; index++)
        if (media->sinks[index].ring)
            win32_media_audio_close(media, index + 1);
    if (media->loaded > 0) {
        media->api.shutdown();
        media->api.unload(&media->api);
    }
    WindowsMediaApi api = media->api;
    memset(media, 0, sizeof *media);
    media->api = api;
}

// ---- the real calls ---------------------------------------------------------------------------------------

#ifdef _WIN32
#include <avrt.h>

static HMODULE mfplat_module;

static int windows_load(WindowsMediaApi *api, char *why, size_t capacity)
{
    // System32 only: a mfplat.dll beside the exe or in the current directory is never loaded.
    HMODULE module = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        snprintf(why, capacity, "mfplat.dll not found (error %lu): Windows N without the Media Feature Pack?", (unsigned long)GetLastError());
        return -1;
    }
    api->startup = (HRESULT(WINAPI *)(ULONG, DWORD))(void *)GetProcAddress(module, "MFStartup");
    api->shutdown = (HRESULT(WINAPI *)(void))(void *)GetProcAddress(module, "MFShutdown");
    api->enumerate = (HRESULT(WINAPI *)(GUID, UINT32, const void *, const void *, IMFActivate ***, UINT32 *))(void *)GetProcAddress(module, "MFTEnumEx");
    api->create_media_type = (HRESULT(WINAPI *)(IMFMediaType **))(void *)GetProcAddress(module, "MFCreateMediaType");
    api->create_sample = (HRESULT(WINAPI *)(IMFSample **))(void *)GetProcAddress(module, "MFCreateSample");
    api->create_memory_buffer = (HRESULT(WINAPI *)(DWORD, IMFMediaBuffer **))(void *)GetProcAddress(module, "MFCreateMemoryBuffer");
    if (!api->startup || !api->shutdown || !api->enumerate || !api->create_media_type || !api->create_sample || !api->create_memory_buffer) {
        snprintf(why, capacity, "mfplat.dll lacks MFTEnumEx or another function used here (Windows 7 or older?)");
        FreeLibrary(module);
        return -1;
    }
    mfplat_module = module;
    return 0;
}

static void windows_unload(WindowsMediaApi *api)
{
    (void)api;
    if (mfplat_module)
        FreeLibrary(mfplat_module);
    mfplat_module = NULL;
}

static HRESULT windows_com_initialize(void)
{
    return CoInitializeEx(NULL, COINIT_MULTITHREADED);
}

static void windows_com_uninitialize(void)
{
    CoUninitialize();
}

static HRESULT windows_device_enumerator(IMMDeviceEnumerator **enumerator)
{
    return CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)enumerator);
}

static void windows_task_memory_free(void *memory)
{
    CoTaskMemFree(memory);
}

static HANDLE windows_create_event(void)
{
    return CreateEventW(NULL, FALSE, FALSE, NULL);
}

static void windows_set_event(HANDLE event)
{
    SetEvent(event);
}

static int windows_wait(HANDLE first, HANDLE second, DWORD timeout_ms)
{
    HANDLE handles[2] = {first, second};
    DWORD result = WaitForMultipleObjects(second ? 2 : 1, handles, FALSE, timeout_ms);
    if (result == WAIT_OBJECT_0)
        return 0;
    if (result == WAIT_OBJECT_0 + 1)
        return 1;
    return -1;
}

static HANDLE windows_start_thread(WindowsThreadEntry entry, void *argument)
{
    return CreateThread(NULL, 0, entry, argument, 0, NULL);
}

static void windows_join_thread(HANDLE thread)
{
    WaitForSingleObject(thread, INFINITE);
}

static void windows_close_handle(HANDLE handle)
{
    if (handle)
        CloseHandle(handle);
}

static HANDLE windows_priority_begin(void)
{
    DWORD index = 0;
    return AvSetMmThreadCharacteristicsW(L"Playback", &index);
}

static void windows_priority_end(HANDLE task)
{
    AvRevertMmThreadCharacteristics(task);
}

static int64_t windows_now_100ns(void)
{
    LARGE_INTEGER counter;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    int64_t seconds = counter.QuadPart / frequency.QuadPart;
    int64_t rest = counter.QuadPart % frequency.QuadPart;
    return seconds * 10000000 + rest * 10000000 / frequency.QuadPart;
}

WindowsMediaApi win32_media_windows_api(void)
{
    WindowsMediaApi api;
    memset(&api, 0, sizeof api);
    api.load = windows_load;
    api.unload = windows_unload;
    api.com_initialize = windows_com_initialize;
    api.com_uninitialize = windows_com_uninitialize;
    api.create_device_enumerator = windows_device_enumerator;
    api.task_memory_free = windows_task_memory_free;
    api.create_event = windows_create_event;
    api.set_event = windows_set_event;
    api.wait = windows_wait;
    api.start_thread = windows_start_thread;
    api.join_thread = windows_join_thread;
    api.close_handle = windows_close_handle;
    api.priority_begin = windows_priority_begin;
    api.priority_end = windows_priority_end;
    api.now_100ns = windows_now_100ns;
    return api;
}
#endif
