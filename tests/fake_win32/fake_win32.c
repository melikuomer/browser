// The fakes fake_win32.h describes. Every object counts itself alive so a test can say nothing
// leaked; the WASAPI ones take fake_lock, since in threaded mode the render thread and the
// test's "device" touch them at once.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fake_win32.h"

FakeTransform *fake_transforms[64];
int fake_transform_count;
int fake_transforms_alive;
int fake_activates_alive;
int fake_shutdowns;
int fake_types_alive;
int fake_samples_alive;
int fake_buffers_alive;
int fake_startups;
int fake_mfplat_missing;
int fake_offer_i420_only;
int fake_provide_samples;
uint8_t fake_picture_yuv[3] = {126, 128, 128};
int fake_queue_limit = 6;
int fake_video_hold = 2;
FakeClient *fake_clients[16];
int fake_client_count;
int fake_clients_alive;
int fake_no_audio_device;
float fake_heard[1 << 20];
int64_t fake_heard_count;
int64_t fake_now;
int fake_events_set;
int fake_threads_started;

static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;
static int com_balance;  // initialisations not yet undone, all threads (CoUninitialize must match)

typedef struct Registered {
    int kind;
    GUID subtype;
    char name[64];
    int accepts_user_data;
} Registered;

static Registered registry[16];
static int registry_count;

// ---- attributes: a small store shared by media types and samples ----

typedef struct Attribute {
    GUID key;
    int kind;  // 1 UINT32, 2 UINT64, 3 GUID, 4 blob
    UINT64 number;
    GUID guid;
    uint8_t blob[160];
    UINT32 blob_length;
} Attribute;

typedef struct Attributes {
    Attribute entries[32];
    int count;
} Attributes;

static Attribute *attribute_find(Attributes *attributes, REFGUID key, int create)
{
    for (int index = 0; index < attributes->count; index++)
        if (IsEqualGUID(&attributes->entries[index].key, key))
            return &attributes->entries[index];
    if (!create || attributes->count == 32)
        return NULL;
    Attribute *entry = &attributes->entries[attributes->count++];
    memset(entry, 0, sizeof *entry);
    entry->key = *key;
    return entry;
}

static UINT32 attribute_u32(Attributes *attributes, REFGUID key, UINT32 otherwise)
{
    Attribute *entry = attribute_find(attributes, key, 0);
    return entry && entry->kind == 1 ? (UINT32)entry->number : otherwise;
}

static UINT64 attribute_u64(Attributes *attributes, REFGUID key, UINT64 otherwise)
{
    Attribute *entry = attribute_find(attributes, key, 0);
    return entry && entry->kind == 2 ? entry->number : otherwise;
}

static int attribute_guid(Attributes *attributes, REFGUID key, GUID *value)
{
    Attribute *entry = attribute_find(attributes, key, 0);
    if (!entry || entry->kind != 3)
        return 0;
    *value = entry->guid;
    return 1;
}

// ---- IMFMediaType ----

typedef struct FakeType {
    IMFMediaType iface;
    int references;
    Attributes attributes;
} FakeType;

static ULONG type_release(IMFMediaType *self)
{
    FakeType *type = (FakeType *)self;
    if (--type->references > 0)
        return (ULONG)type->references;
    fake_types_alive--;
    free(type);
    return 0;
}

static HRESULT type_get_guid(IMFMediaType *self, REFGUID key, GUID *value)
{
    return attribute_guid(&((FakeType *)self)->attributes, key, value) ? S_OK : E_INVALIDARG;
}

static HRESULT type_get_u32(IMFMediaType *self, REFGUID key, UINT32 *value)
{
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 0);
    if (!entry || entry->kind != 1)
        return E_INVALIDARG;
    *value = (UINT32)entry->number;
    return S_OK;
}

static HRESULT type_get_u64(IMFMediaType *self, REFGUID key, UINT64 *value)
{
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 0);
    if (!entry || entry->kind != 2)
        return E_INVALIDARG;
    *value = entry->number;
    return S_OK;
}

static HRESULT type_get_blob(IMFMediaType *self, REFGUID key, UINT8 *buffer, UINT32 size, UINT32 *written)
{
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 0);
    if (!entry || entry->kind != 4)
        return E_INVALIDARG;
    if (entry->blob_length > size)
        return E_INVALIDARG;
    memcpy(buffer, entry->blob, entry->blob_length);
    if (written)
        *written = entry->blob_length;
    return S_OK;
}

static HRESULT type_set_guid(IMFMediaType *self, REFGUID key, REFGUID value)
{
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 1);
    entry->kind = 3;
    entry->guid = *value;
    return S_OK;
}

static HRESULT type_set_u32(IMFMediaType *self, REFGUID key, UINT32 value)
{
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 1);
    entry->kind = 1;
    entry->number = value;
    return S_OK;
}

static HRESULT type_set_u64(IMFMediaType *self, REFGUID key, UINT64 value)
{
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 1);
    entry->kind = 2;
    entry->number = value;
    return S_OK;
}

static HRESULT type_set_blob(IMFMediaType *self, REFGUID key, const UINT8 *buffer, UINT32 size)
{
    if (size > 160)
        return E_INVALIDARG;
    Attribute *entry = attribute_find(&((FakeType *)self)->attributes, key, 1);
    entry->kind = 4;
    memcpy(entry->blob, buffer, size);
    entry->blob_length = size;
    return S_OK;
}

static const IMFMediaTypeVtbl type_vtable = {type_release, type_get_guid, type_get_u32, type_get_u64, type_get_blob,
                                             type_set_guid, type_set_u32, type_set_u64, type_set_blob};

static FakeType *type_new(void)
{
    FakeType *type = calloc(1, sizeof *type);
    type->iface.lpVtbl = &type_vtable;
    type->references = 1;
    fake_types_alive++;
    return type;
}

// #108: COM is per thread on Windows; an MF object made on a thread that never called
// CoInitializeEx fails there. The fake counts such calls instead (the media thread opens decoders).
static _Thread_local int thread_com;
int fake_calls_without_com;

static void need_com(void)
{
    if (!thread_com)
        __atomic_fetch_add(&fake_calls_without_com, 1, __ATOMIC_RELAXED);
}

static HRESULT fake_create_media_type(IMFMediaType **type)
{
    need_com();
    *type = &type_new()->iface;
    return S_OK;
}

// ---- IMFMediaBuffer (and its IMF2DBuffer face) ----

typedef struct FakeBuffer {
    IMFMediaBuffer iface;
    IMF2DBuffer planes;
    int references;
    uint8_t *bytes;
    DWORD maximum;
    DWORD current;
    LONG pitch;                    // 0: no IMF2DBuffer
    int locked;
} FakeBuffer;

static FakeBuffer *buffer_of_planes(IMF2DBuffer *planes)
{
    return (FakeBuffer *)((char *)planes - offsetof(FakeBuffer, planes));
}

static ULONG buffer_release(IMFMediaBuffer *self)
{
    FakeBuffer *buffer = (FakeBuffer *)self;
    if (--buffer->references > 0)
        return (ULONG)buffer->references;
    fake_buffers_alive--;
    free(buffer->bytes);
    free(buffer);
    return 0;
}

static HRESULT buffer_query(IMFMediaBuffer *self, REFIID riid, void **object)
{
    FakeBuffer *buffer = (FakeBuffer *)self;
    if (buffer->pitch > 0 && IsEqualGUID(riid, &IID_IMF2DBuffer)) {
        buffer->references++;
        *object = &buffer->planes;
        return S_OK;
    }
    *object = NULL;
    return E_NOINTERFACE;
}

static HRESULT buffer_lock(IMFMediaBuffer *self, BYTE **bytes, DWORD *maximum, DWORD *current)
{
    FakeBuffer *buffer = (FakeBuffer *)self;
    buffer->locked++;
    *bytes = buffer->bytes;
    if (maximum)
        *maximum = buffer->maximum;
    if (current)
        *current = buffer->current;
    return S_OK;
}

static HRESULT buffer_unlock(IMFMediaBuffer *self)
{
    ((FakeBuffer *)self)->locked--;
    return S_OK;
}

static HRESULT buffer_get_current(IMFMediaBuffer *self, DWORD *length)
{
    *length = ((FakeBuffer *)self)->current;
    return S_OK;
}

static HRESULT buffer_set_current(IMFMediaBuffer *self, DWORD length)
{
    FakeBuffer *buffer = (FakeBuffer *)self;
    if (length > buffer->maximum)
        return E_INVALIDARG;
    buffer->current = length;
    return S_OK;
}

static HRESULT buffer_get_maximum(IMFMediaBuffer *self, DWORD *length)
{
    *length = ((FakeBuffer *)self)->maximum;
    return S_OK;
}

static ULONG planes_release(IMF2DBuffer *self)
{
    return buffer_release(&buffer_of_planes(self)->iface);
}

static HRESULT planes_lock(IMF2DBuffer *self, BYTE **scanline0, LONG *pitch)
{
    FakeBuffer *buffer = buffer_of_planes(self);
    buffer->locked++;
    *scanline0 = buffer->bytes;
    *pitch = buffer->pitch;
    return S_OK;
}

static HRESULT planes_unlock(IMF2DBuffer *self)
{
    buffer_of_planes(self)->locked--;
    return S_OK;
}

static const IMFMediaBufferVtbl buffer_vtable = {buffer_query,       buffer_release,     buffer_lock,       buffer_unlock,
                                                 buffer_get_current, buffer_set_current, buffer_get_maximum};
static const IMF2DBufferVtbl planes_vtable = {planes_release, planes_lock, planes_unlock};

static FakeBuffer *buffer_new(DWORD length, LONG pitch)
{
    FakeBuffer *buffer = calloc(1, sizeof *buffer);
    buffer->iface.lpVtbl = &buffer_vtable;
    buffer->planes.lpVtbl = &planes_vtable;
    buffer->references = 1;
    buffer->bytes = calloc(1, length > 0 ? length : 1);
    buffer->maximum = length;
    buffer->pitch = pitch;
    fake_buffers_alive++;
    return buffer;
}

static HRESULT fake_create_memory_buffer(DWORD length, IMFMediaBuffer **buffer)
{
    *buffer = &buffer_new(length, 0)->iface;
    return S_OK;
}

// ---- IMFSample ----

typedef struct FakeSample {
    IMFSample iface;
    int references;
    LONGLONG time;
    LONGLONG duration;
    int has_time;
    UINT32 clean_point;
    IMFMediaBuffer *buffers[4];
    int buffer_count;
} FakeSample;

static ULONG sample_release(IMFSample *self)
{
    FakeSample *sample = (FakeSample *)self;
    if (--sample->references > 0)
        return (ULONG)sample->references;
    for (int index = 0; index < sample->buffer_count; index++)
        IMFMediaBuffer_Release(sample->buffers[index]);
    fake_samples_alive--;
    free(sample);
    return 0;
}

static HRESULT sample_set_u32(IMFSample *self, REFGUID key, UINT32 value)
{
    if (IsEqualGUID(key, &MFSampleExtension_CleanPoint))
        ((FakeSample *)self)->clean_point = value;
    return S_OK;
}

static HRESULT sample_add_buffer(IMFSample *self, IMFMediaBuffer *buffer)
{
    FakeSample *sample = (FakeSample *)self;
    if (sample->buffer_count == 4)
        return E_FAIL;
    ((FakeBuffer *)buffer)->references++;
    sample->buffers[sample->buffer_count++] = buffer;
    return S_OK;
}

static HRESULT sample_set_time(IMFSample *self, LONGLONG time)
{
    ((FakeSample *)self)->time = time;
    ((FakeSample *)self)->has_time = 1;
    return S_OK;
}

static HRESULT sample_set_duration(IMFSample *self, LONGLONG duration)
{
    ((FakeSample *)self)->duration = duration;
    return S_OK;
}

static HRESULT sample_get_time(IMFSample *self, LONGLONG *time)
{
    *time = ((FakeSample *)self)->time;
    return ((FakeSample *)self)->has_time ? S_OK : E_FAIL;
}

static HRESULT sample_get_duration(IMFSample *self, LONGLONG *duration)
{
    *duration = ((FakeSample *)self)->duration;
    return S_OK;
}

static HRESULT sample_get_buffer(IMFSample *self, DWORD index, IMFMediaBuffer **buffer)
{
    FakeSample *sample = (FakeSample *)self;
    if ((int)index >= sample->buffer_count)
        return E_INVALIDARG;
    ((FakeBuffer *)sample->buffers[index])->references++;
    *buffer = sample->buffers[index];
    return S_OK;
}

static HRESULT sample_contiguous(IMFSample *self, IMFMediaBuffer **buffer)
{
    return sample_get_buffer(self, 0, buffer);
}

static const IMFSampleVtbl sample_vtable = {sample_release,      sample_set_u32,      sample_add_buffer, sample_set_time,  sample_set_duration,
                                            sample_get_time,     sample_get_duration, sample_get_buffer, sample_contiguous};

static FakeSample *sample_new(void)
{
    FakeSample *sample = calloc(1, sizeof *sample);
    sample->iface.lpVtbl = &sample_vtable;
    sample->references = 1;
    fake_samples_alive++;
    return sample;
}

static HRESULT fake_create_sample(IMFSample **sample)
{
    *sample = &sample_new()->iface;
    return S_OK;
}

// ---- IMFTransform ----

#define VIDEO_WIDTH 64
#define VIDEO_HEIGHT 48
#define VIDEO_PADDED_HEIGHT 64
#define PROVIDED_PITCH 128

static ULONG transform_release(IMFTransform *self)
{
    FakeTransform *transform = (FakeTransform *)self;
    if (--transform->references > 0)
        return (ULONG)transform->references;
    fake_transforms_alive--;
    transform->references = -1000;  // stays in fake_transforms for inspection; freed at reset
    return 0;
}

static int is_video(const FakeTransform *transform)
{
    return transform->kind == 1;
}

// The output types this decoder offers right now.
static int offered_count(const FakeTransform *transform)
{
    if (is_video(transform))
        return 3;
    return transform->channels > 2 ? 3 : 2;
}

static FakeType *offered(const FakeTransform *transform, DWORD index)
{
    FakeType *type = type_new();
    IMFMediaType *face = &type->iface;
    if (is_video(transform)) {
        // Before the first picture: a placeholder at the container's size; after the format
        // change: the real, padded size, cropped by the aperture.
        static const GUID *nv12_list[3] = {&MFVideoFormat_YUY2, &MFVideoFormat_NV12, &MFVideoFormat_I420};
        static const GUID *i420_list[3] = {&MFVideoFormat_YUY2, &MFVideoFormat_I420, &MFVideoFormat_YUY2};
        const GUID **list = fake_offer_i420_only ? i420_list : nv12_list;
        IMFMediaType_SetGUID(face, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(face, &MF_MT_SUBTYPE, list[index]);
        if (transform->stream_changed) {
            IMFMediaType_SetUINT64(face, &MF_MT_FRAME_SIZE, (UINT64)VIDEO_WIDTH << 32 | VIDEO_PADDED_HEIGHT);
            MFVideoArea area;
            memset(&area, 0, sizeof area);
            area.Area.cx = VIDEO_WIDTH;
            area.Area.cy = VIDEO_HEIGHT;
            IMFMediaType_SetBlob(face, &MF_MT_MINIMUM_DISPLAY_APERTURE, (const UINT8 *)&area, sizeof area);
            IMFMediaType_SetUINT32(face, &MF_MT_DEFAULT_STRIDE, VIDEO_WIDTH);
            IMFMediaType_SetUINT32(face, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
            IMFMediaType_SetUINT32(face, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        } else {
            IMFMediaType_SetUINT64(face, &MF_MT_FRAME_SIZE, transform->frame_size);
        }
        return type;
    }
    // Audio: 16-bit at the input's channels, float at the input's channels, then (wide
    // input only) float stereo, the fold-down the AAC decoder offers.
    IMFMediaType_SetGUID(face, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(face, &MF_MT_SUBTYPE, index == 0 ? &MFAudioFormat_PCM : &MFAudioFormat_Float);
    IMFMediaType_SetUINT32(face, &MF_MT_AUDIO_BITS_PER_SAMPLE, index == 0 ? 16 : 32);
    IMFMediaType_SetUINT32(face, &MF_MT_AUDIO_NUM_CHANNELS, index == 2 ? 2 : transform->channels);
    IMFMediaType_SetUINT32(face, &MF_MT_AUDIO_SAMPLES_PER_SECOND, transform->rate);
    return type;
}

static HRESULT transform_output_info(IMFTransform *self, DWORD stream, MFT_OUTPUT_STREAM_INFO *info)
{
    (void)stream;
    FakeTransform *transform = (FakeTransform *)self;
    memset(info, 0, sizeof *info);
    if (is_video(transform)) {
        info->cbSize = VIDEO_WIDTH * VIDEO_PADDED_HEIGHT * 3 / 2;
        if (transform->provides_samples)
            info->dwFlags = MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
    } else {
        info->cbSize = 4096;  // smaller than a block: win32_media.c's minimum must cover it
    }
    return S_OK;
}

static HRESULT transform_available(IMFTransform *self, DWORD stream, DWORD index, IMFMediaType **type)
{
    (void)stream;
    FakeTransform *transform = (FakeTransform *)self;
    if (!transform->input_set)
        return E_FAIL;
    if ((int)index >= offered_count(transform))
        return (HRESULT)0xc00d36b9;  // MF_E_NO_MORE_TYPES
    *type = &offered(transform, index)->iface;
    return S_OK;
}

static HRESULT transform_set_input(IMFTransform *self, DWORD stream, IMFMediaType *face, DWORD flags)
{
    (void)stream;
    (void)flags;
    FakeTransform *transform = (FakeTransform *)self;
    Attributes *attributes = &((FakeType *)face)->attributes;
    GUID subtype;
    if (!attribute_guid(attributes, &MF_MT_SUBTYPE, &subtype) || !IsEqualGUID(&subtype, &transform->subtype))
        return MF_E_INVALIDMEDIATYPE;
    transform->input_set = 1;
    transform->frame_size = attribute_u64(attributes, &MF_MT_FRAME_SIZE, 0);
    transform->interlace = attribute_u32(attributes, &MF_MT_INTERLACE_MODE, 0);
    transform->rate = attribute_u32(attributes, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
    transform->channels = attribute_u32(attributes, &MF_MT_AUDIO_NUM_CHANNELS, 0);
    transform->payload = attribute_u32(attributes, &MF_MT_AAC_PAYLOAD_TYPE, 99);
    transform->profile_level = attribute_u32(attributes, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0);
    Attribute *data = attribute_find(attributes, &MF_MT_USER_DATA, 0);
    transform->user_data_length = data && data->kind == 4 ? data->blob_length : 0;
    if (data && data->kind == 4)
        memcpy(transform->user_data, data->blob, data->blob_length < 128 ? data->blob_length : 128);
    transform->decodes = transform->accepts_user_data < 0 || (int)transform->user_data_length == transform->accepts_user_data;
    if (!is_video(transform) && (transform->rate == 0 || transform->channels == 0))
        return MF_E_INVALIDMEDIATYPE;
    return S_OK;
}

static HRESULT transform_set_output(IMFTransform *self, DWORD stream, IMFMediaType *face, DWORD flags)
{
    (void)stream;
    (void)flags;
    FakeTransform *transform = (FakeTransform *)self;
    Attributes *attributes = &((FakeType *)face)->attributes;
    if (!attribute_guid(attributes, &MF_MT_SUBTYPE, &transform->output_subtype))
        return MF_E_INVALIDMEDIATYPE;
    if (is_video(transform) && IsEqualGUID(&transform->output_subtype, &MFVideoFormat_YUY2))
        return MF_E_INVALIDMEDIATYPE;  // offered but not readable by the caller: it must not pick it
    transform->output_channels = attribute_u32(attributes, &MF_MT_AUDIO_NUM_CHANNELS, 0);
    transform->output_set = 1;
    return S_OK;
}

static HRESULT transform_current(IMFTransform *self, DWORD stream, IMFMediaType **type)
{
    (void)stream;
    FakeTransform *transform = (FakeTransform *)self;
    if (!transform->output_set)
        return E_FAIL;
    // The offered type with the chosen subtype (and channels, for audio).
    for (int index = 0; index < offered_count(transform); index++) {
        FakeType *candidate = offered(transform, (DWORD)index);
        GUID subtype;
        attribute_guid(&candidate->attributes, &MF_MT_SUBTYPE, &subtype);
        UINT32 channels = attribute_u32(&candidate->attributes, &MF_MT_AUDIO_NUM_CHANNELS, 0);
        if (IsEqualGUID(&subtype, &transform->output_subtype) && (is_video(transform) || channels == transform->output_channels)) {
            *type = &candidate->iface;
            return S_OK;
        }
        type_release(&candidate->iface);
    }
    return E_FAIL;
}

static HRESULT transform_message(IMFTransform *self, MFT_MESSAGE_TYPE message, ULONG_PTR parameter)
{
    (void)parameter;
    FakeTransform *transform = (FakeTransform *)self;
    if (message == MFT_MESSAGE_COMMAND_FLUSH) {
        transform->pending_count = 0;
        transform->draining = 0;
        transform->flushes++;
    } else if (message == MFT_MESSAGE_COMMAND_DRAIN) {
        transform->draining = 1;
        transform->drains++;
    } else if (message == MFT_MESSAGE_NOTIFY_BEGIN_STREAMING || message == MFT_MESSAGE_NOTIFY_START_OF_STREAM) {
        transform->began++;
    }
    return S_OK;
}

static HRESULT transform_input(IMFTransform *self, DWORD stream, IMFSample *face, DWORD flags)
{
    (void)stream;
    (void)flags;
    FakeTransform *transform = (FakeTransform *)self;
    FakeSample *sample = (FakeSample *)face;
    if (transform->pending_count >= fake_queue_limit || transform->pending_count == 64) {
        transform->not_accepting++;
        return MF_E_NOTACCEPTING;
    }
    if (sample->buffer_count < 1)
        return E_INVALIDARG;
    FakeBuffer *buffer = (FakeBuffer *)sample->buffers[0];
    if (transform->inputs < FAKE_INPUTS_KEPT) {
        int at = transform->inputs;
        memcpy(transform->inputs_head[at], buffer->bytes, buffer->current < 48 ? buffer->current : 48);
        transform->inputs_length[at] = buffer->current;
        transform->inputs_keyframe[at] = sample->clean_point != 0;
        transform->inputs_time[at] = sample->time;
    }
    transform->inputs++;
    if (!transform->decodes)
        return S_OK;  // a decoder given a configuration it does not understand: it eats and says nothing
    transform->pending[transform->pending_count++] = sample->time;
    return S_OK;
}

// Video: pictures leave in presentation order once two later inputs came (B-frames), or all
// at the end. Audio: one block per input at once.
static int ready_index(FakeTransform *transform)
{
    if (transform->pending_count == 0)
        return -1;
    int lowest = 0;
    for (int index = 1; index < transform->pending_count; index++)
        if (transform->pending[index] < transform->pending[lowest])
            lowest = index;
    int hold = transform->low_latency || fake_video_hold < 2 ? 2 : fake_video_hold;
    if (!is_video(transform) || transform->draining || transform->pending_count > hold)
        return lowest;
    return -1;
}

static void write_picture(FakeTransform *transform, FakeBuffer *buffer, LONG pitch)
{
    int planar = IsEqualGUID(&transform->output_subtype, &MFVideoFormat_I420);
    uint32_t height = VIDEO_PADDED_HEIGHT;
    DWORD needed = (DWORD)(pitch * height * 3 / 2);
    if (needed > buffer->maximum)
        return;
    uint8_t *luma = buffer->bytes;
    for (uint32_t row = 0; row < height; row++)
        memset(luma + (size_t)row * (size_t)pitch, row < VIDEO_HEIGHT ? fake_picture_yuv[0] : 235, (size_t)pitch);
    uint8_t *chroma = luma + (size_t)pitch * height;
    if (planar) {
        memset(chroma, fake_picture_yuv[1], (size_t)pitch / 2 * height / 2);
        memset(chroma + (size_t)pitch / 2 * height / 2, fake_picture_yuv[2], (size_t)pitch / 2 * height / 2);
    } else {
        for (size_t at = 0; at < (size_t)pitch * height / 2; at += 2) {
            chroma[at] = fake_picture_yuv[1];
            chroma[at + 1] = fake_picture_yuv[2];
        }
    }
    buffer->current = needed;
}

static HRESULT transform_output(IMFTransform *self, DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status)
{
    (void)flags;
    FakeTransform *transform = (FakeTransform *)self;
    *status = 0;
    if (count != 1)
        return E_INVALIDARG;
    if (is_video(transform) && !transform->stream_changed && transform->pending_count > 0) {
        transform->stream_changed = 1;
        transform->output_set = 0;
        return MF_E_TRANSFORM_STREAM_CHANGE;
    }
    int index = ready_index(transform);
    if (index < 0)
        return MF_E_TRANSFORM_NEED_MORE_INPUT;
    if (!transform->output_set)
        return E_FAIL;
    int64_t time = transform->pending[index];
    memmove(transform->pending + index, transform->pending + index + 1, (size_t)(transform->pending_count - index - 1) * sizeof transform->pending[0]);
    transform->pending_count--;
    FakeSample *sample;
    if (transform->provides_samples) {
        if (buffers[0].pSample)
            return E_INVALIDARG;  // a caller must not pass a sample to an MFT that provides them
        sample = sample_new();
        FakeBuffer *buffer = buffer_new(PROVIDED_PITCH * VIDEO_PADDED_HEIGHT * 3 / 2, PROVIDED_PITCH);
        sample_add_buffer(&sample->iface, &buffer->iface);
        buffer_release(&buffer->iface);
        buffers[0].pSample = &sample->iface;
    } else {
        if (!buffers[0].pSample)
            return E_INVALIDARG;
        sample = (FakeSample *)buffers[0].pSample;
    }
    FakeBuffer *buffer = (FakeBuffer *)sample->buffers[0];
    if (is_video(transform)) {
        write_picture(transform, buffer, transform->provides_samples ? PROVIDED_PITCH : VIDEO_WIDTH);
        sample->duration = 333333;
    } else {
        int float_out = IsEqualGUID(&transform->output_subtype, &MFAudioFormat_Float);
        uint32_t frames = 1024;
        uint32_t channels = transform->output_channels;
        DWORD bytes = frames * channels * (float_out ? 4 : 2);
        if (bytes > buffer->maximum)
            return E_INVALIDARG;  // the caller's buffer is too small for a block
        for (uint32_t at = 0; at < frames * channels; at++) {
            if (float_out)
                ((float *)buffer->bytes)[at] = 0.25f;
            else
                ((int16_t *)buffer->bytes)[at] = 8192;
        }
        buffer->current = bytes;
        sample->duration = (LONGLONG)frames * 10000000 / (transform->rate > 0 ? transform->rate : 48000);
    }
    sample->time = time;
    sample->has_time = 1;
    transform->outputs++;
    return S_OK;
}

static FakeTransform *transform_of_attributes(IMFAttributes *attributes)
{
    return (FakeTransform *)((char *)attributes - offsetof(FakeTransform, attributes));
}

static ULONG attributes_release(IMFAttributes *self)
{
    return transform_release(&transform_of_attributes(self)->iface);
}

static HRESULT attributes_set_u32(IMFAttributes *self, REFGUID key, UINT32 value)
{
    if (IsEqualGUID(key, &CODECAPI_AVLowLatencyMode))
        transform_of_attributes(self)->low_latency = value != 0;
    return S_OK;
}

static const IMFAttributesVtbl attributes_vtable = {attributes_release, attributes_set_u32};

static HRESULT transform_attributes(IMFTransform *self, IMFAttributes **attributes)
{
    FakeTransform *transform = (FakeTransform *)self;
    transform->references++;
    *attributes = &transform->attributes;
    return S_OK;
}

static const IMFTransformVtbl transform_vtable = {transform_release, transform_attributes, transform_output_info, transform_available, transform_set_input, transform_set_output,
                                                  transform_current, transform_message,     transform_input,     transform_output};

// ---- IMFActivate ----

typedef struct FakeActivate {
    IMFActivate iface;
    int references;
    Registered registered;
    FakeTransform *made;
} FakeActivate;

static ULONG activate_release(IMFActivate *self)
{
    FakeActivate *activate = (FakeActivate *)self;
    if (--activate->references > 0)
        return (ULONG)activate->references;
    fake_activates_alive--;
    free(activate);
    return 0;
}

static HRESULT activate_object(IMFActivate *self, REFIID riid, void **object)
{
    need_com();
    FakeActivate *activate = (FakeActivate *)self;
    if (!IsEqualGUID(riid, &IID_IMFTransform) || fake_transform_count == 64)
        return E_NOINTERFACE;
    FakeTransform *transform = calloc(1, sizeof *transform);
    transform->iface.lpVtbl = &transform_vtable;
    transform->attributes.lpVtbl = &attributes_vtable;
    transform->references = 1;
    transform->kind = activate->registered.kind;
    transform->subtype = activate->registered.subtype;
    transform->accepts_user_data = activate->registered.accepts_user_data;
    transform->provides_samples = transform->kind == 1 && fake_provide_samples;
    snprintf(transform->name, sizeof transform->name, "%s", activate->registered.name);
    fake_transforms[fake_transform_count++] = transform;
    fake_transforms_alive++;
    activate->made = transform;
    *object = &transform->iface;
    return S_OK;
}

static HRESULT activate_shutdown(IMFActivate *self)
{
    (void)self;
    fake_shutdowns++;
    return S_OK;
}

static HRESULT activate_string(IMFActivate *self, REFGUID key, LPWSTR *value, UINT32 *length)
{
    FakeActivate *activate = (FakeActivate *)self;
    if (!IsEqualGUID(key, &MFT_FRIENDLY_NAME_Attribute))
        return E_INVALIDARG;
    size_t count = strlen(activate->registered.name);
    WCHAR *wide = malloc((count + 1) * sizeof *wide);
    for (size_t index = 0; index <= count; index++)
        wide[index] = (WCHAR)(unsigned char)activate->registered.name[index];
    *value = wide;
    *length = (UINT32)count;
    return S_OK;
}

static const IMFActivateVtbl activate_vtable = {activate_release, activate_object, activate_shutdown, activate_string};

static HRESULT WINAPI fake_enumerate(GUID category, UINT32 flags, const void *input, const void *output, IMFActivate ***activates, UINT32 *count)
{
    (void)output;
    const MFT_REGISTER_TYPE_INFO *info = input;
    *activates = NULL;
    *count = 0;
    if (!(flags & MFT_ENUM_FLAG_SYNCMFT) || (flags & (MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE)))
        return E_INVALIDARG;  // win32_media.c asks for synchronous software MFTs only
    int video = IsEqualGUID(&category, &MFT_CATEGORY_VIDEO_DECODER);
    IMFActivate **list = malloc(16 * sizeof *list);
    UINT32 found = 0;
    for (int index = 0; index < registry_count; index++) {
        if ((registry[index].kind == 1) != video || !IsEqualGUID(&registry[index].subtype, &info->guidSubtype))
            continue;
        FakeActivate *activate = calloc(1, sizeof *activate);
        activate->iface.lpVtbl = &activate_vtable;
        activate->references = 1;
        activate->registered = registry[index];
        fake_activates_alive++;
        list[found++] = &activate->iface;
    }
    *activates = list;
    *count = found;
    return S_OK;
}

static HRESULT WINAPI fake_startup(ULONG version, DWORD flags)
{
    (void)version;
    (void)flags;
    fake_startups++;
    return S_OK;
}

static HRESULT WINAPI fake_shutdown(void)
{
    fake_startups--;
    return S_OK;
}

static int fake_load(WindowsMediaApi *api, char *why, size_t capacity)
{
    if (fake_mfplat_missing) {
        snprintf(why, capacity, "mfplat.dll not found (fake)");
        return -1;
    }
    api->startup = fake_startup;
    api->shutdown = fake_shutdown;
    api->enumerate = fake_enumerate;
    api->create_media_type = fake_create_media_type;
    api->create_sample = fake_create_sample;
    api->create_memory_buffer = fake_create_memory_buffer;
    return 0;
}

static void fake_unload(WindowsMediaApi *api)
{
    (void)api;
}

static HRESULT fake_com_initialize(void)
{
    thread_com = 1;
    __atomic_fetch_add(&com_balance, 1, __ATOMIC_RELAXED);
    return S_OK;
}

static void fake_com_uninitialize(void)
{
    __atomic_fetch_sub(&com_balance, 1, __ATOMIC_RELAXED);
}

static void fake_task_memory_free(void *memory)
{
    free(memory);
}

// ---- WASAPI ----

typedef struct FakeRender {
    IAudioRenderClient iface;
    FakeClient *client;
} FakeRender;

typedef struct FakeClock {
    IAudioClock iface;
    FakeClient *client;
} FakeClock;

static FakeRender *render_of(FakeClient *client);
static FakeClock *clock_of(FakeClient *client);

static void client_unref(FakeClient *client)
{
    if (--client->references > 0)
        return;
    fake_clients_alive--;
    client->references = -1000;  // kept for inspection; freed at reset
}

static ULONG client_release(IAudioClient *self)
{
    pthread_mutex_lock(&fake_lock);
    client_unref((FakeClient *)self);
    pthread_mutex_unlock(&fake_lock);
    return 0;
}

#define CLIENT_ENTER(client)                       \
    pthread_mutex_lock(&fake_lock);                \
    if ((client)->invalid) {                       \
        pthread_mutex_unlock(&fake_lock);          \
        return AUDCLNT_E_DEVICE_INVALIDATED;       \
    }

static HRESULT client_initialize(IAudioClient *self, AUDCLNT_SHAREMODE mode, DWORD flags, REFERENCE_TIME duration, REFERENCE_TIME periodicity,
                                 const WAVEFORMATEX *format, LPCGUID session)
{
    (void)periodicity;
    (void)session;
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    HRESULT result = S_OK;
    if (client->initialized || mode != AUDCLNT_SHAREMODE_SHARED)
        result = E_INVALIDARG;
    if (result == S_OK) {
        client->initialized = 1;
        client->format = *format;
        client->flags = flags;
        client->duration = duration;
        client->buffer_frames = (UINT32)(duration * format->nSamplesPerSec / 10000000);
        client->staging = calloc((size_t)client->buffer_frames * format->nChannels, sizeof(float));
    }
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static HRESULT client_buffer_size(IAudioClient *self, UINT32 *frames)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    *frames = client->buffer_frames;
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static HRESULT client_padding(IAudioClient *self, UINT32 *frames)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    *frames = (UINT32)(client->written - client->played);
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static HRESULT client_period(IAudioClient *self, REFERENCE_TIME *period, REFERENCE_TIME *minimum)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    if (period)
        *period = 100000;  // 10 ms
    if (minimum)
        *minimum = 30000;
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static HRESULT client_start(IAudioClient *self)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    HRESULT result = client->started ? AUDCLNT_E_NOT_STOPPED : S_OK;
    if (client->started)
        client->bad_calls++;
    client->started = 1;
    client->starts++;
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static HRESULT client_stop(IAudioClient *self)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    HRESULT result = client->started ? S_OK : S_FALSE;
    client->started = 0;
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static HRESULT client_reset(IAudioClient *self)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    HRESULT result = S_OK;
    if (client->started) {
        client->bad_calls++;
        result = AUDCLNT_E_NOT_STOPPED;
    } else {
        // What it held is dropped unheard, and its position starts over.
        client->written = 0;
        client->played = 0;
        client->resets++;
    }
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static HRESULT client_set_event(IAudioClient *self, HANDLE event)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    client->event = event;
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static HRESULT client_service(IAudioClient *self, REFIID riid, void **service)
{
    FakeClient *client = (FakeClient *)self;
    CLIENT_ENTER(client);
    HRESULT result = S_OK;
    if (IsEqualGUID(riid, &IID_IAudioRenderClient))
        *service = &render_of(client)->iface;
    else if (IsEqualGUID(riid, &IID_IAudioClock))
        *service = &clock_of(client)->iface;
    else
        result = E_NOINTERFACE;
    if (result == S_OK)
        client->references++;
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static const IAudioClientVtbl client_vtable = {client_release, client_initialize, client_buffer_size, client_padding, client_period,
                                               client_start,   client_stop,       client_reset,       client_set_event, client_service};

static ULONG render_release(IAudioRenderClient *self)
{
    pthread_mutex_lock(&fake_lock);
    client_unref(((FakeRender *)self)->client);
    free(self);
    pthread_mutex_unlock(&fake_lock);
    return 0;
}

static HRESULT render_get_buffer(IAudioRenderClient *self, UINT32 frames, BYTE **data)
{
    FakeClient *client = ((FakeRender *)self)->client;
    CLIENT_ENTER(client);
    HRESULT result = S_OK;
    if (frames > client->buffer_frames - (UINT32)(client->written - client->played)) {
        client->bad_calls++;
        result = (HRESULT)0x88890006;  // AUDCLNT_E_BUFFER_TOO_LARGE
    } else {
        *data = (BYTE *)client->staging;
    }
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static HRESULT render_release_buffer(IAudioRenderClient *self, UINT32 frames, DWORD flags)
{
    (void)flags;
    FakeClient *client = ((FakeRender *)self)->client;
    CLIENT_ENTER(client);
    for (UINT32 frame = 0; frame < frames; frame++)
        client->queue[(client->written + frame) % 96000] = client->staging[(size_t)frame * client->format.nChannels];
    client->written += frames;
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static const IAudioRenderClientVtbl render_vtable = {render_release, render_get_buffer, render_release_buffer};

static ULONG clock_release(IAudioClock *self)
{
    pthread_mutex_lock(&fake_lock);
    client_unref(((FakeClock *)self)->client);
    free(self);
    pthread_mutex_unlock(&fake_lock);
    return 0;
}

// Byte-rate units, as a shared-mode stream reports them: frames x 8 per second for stereo float.
static HRESULT clock_frequency(IAudioClock *self, UINT64 *frequency)
{
    FakeClient *client = ((FakeClock *)self)->client;
    CLIENT_ENTER(client);
    *frequency = (UINT64)client->format.nSamplesPerSec * client->format.nBlockAlign;
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static HRESULT clock_position(IAudioClock *self, UINT64 *position, UINT64 *counter)
{
    FakeClient *client = ((FakeClock *)self)->client;
    CLIENT_ENTER(client);
    *position = (UINT64)client->played * client->format.nBlockAlign;
    if (counter)
        *counter = (UINT64)fake_now;
    pthread_mutex_unlock(&fake_lock);
    return S_OK;
}

static const IAudioClockVtbl clock_vtable = {clock_release, clock_frequency, clock_position};

static FakeRender *render_of(FakeClient *client)
{
    FakeRender *render = calloc(1, sizeof *render);
    render->iface.lpVtbl = &render_vtable;
    render->client = client;
    return render;
}

static FakeClock *clock_of(FakeClient *client)
{
    FakeClock *clock = calloc(1, sizeof *clock);
    clock->iface.lpVtbl = &clock_vtable;
    clock->client = client;
    return clock;
}

typedef struct FakeDevice {
    IMMDevice iface;
} FakeDevice;

static int devices_alive;

static ULONG device_release(IMMDevice *self)
{
    devices_alive--;
    free(self);
    return 0;
}

static HRESULT device_activate(IMMDevice *self, REFIID iid, DWORD context, PROPVARIANT *parameters, void **object)
{
    (void)self;
    (void)context;
    (void)parameters;
    if (!IsEqualGUID(iid, &IID_IAudioClient))
        return E_NOINTERFACE;
    pthread_mutex_lock(&fake_lock);
    HRESULT result = E_OUTOFMEMORY;
    if (fake_client_count < 16) {
        FakeClient *client = calloc(1, sizeof *client);
        client->iface.lpVtbl = &client_vtable;
        client->references = 1;
        fake_clients[fake_client_count++] = client;
        fake_clients_alive++;
        *object = &client->iface;
        result = S_OK;
    }
    pthread_mutex_unlock(&fake_lock);
    return result;
}

static const IMMDeviceVtbl device_vtable = {device_release, device_activate};

typedef struct FakeEnumerator {
    IMMDeviceEnumerator iface;
} FakeEnumerator;

static ULONG enumerator_release(IMMDeviceEnumerator *self)
{
    free(self);
    return 0;
}

static HRESULT enumerator_default(IMMDeviceEnumerator *self, EDataFlow flow, ERole role, IMMDevice **device)
{
    (void)self;
    (void)role;
    if (flow != eRender || fake_no_audio_device)
        return (HRESULT)0x80070490;  // E_NOTFOUND: no speakers
    FakeDevice *made = calloc(1, sizeof *made);
    made->iface.lpVtbl = &device_vtable;
    devices_alive++;
    *device = &made->iface;
    return S_OK;
}

static const IMMDeviceEnumeratorVtbl enumerator_vtable = {enumerator_release, enumerator_default};

static HRESULT fake_device_enumerator(IMMDeviceEnumerator **enumerator)
{
    FakeEnumerator *made = calloc(1, sizeof *made);
    made->iface.lpVtbl = &enumerator_vtable;
    *enumerator = &made->iface;
    return S_OK;
}

// ---- events and threads ----

typedef struct FakeEvent {
    int set;
} FakeEvent;

static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t event_changed = PTHREAD_COND_INITIALIZER;
static int threaded_mode;

static HANDLE fake_create_event(void)
{
    return calloc(1, sizeof(FakeEvent));
}

static void fake_set_event(HANDLE event)
{
    if (!event)
        return;
    pthread_mutex_lock(&event_lock);
    ((FakeEvent *)event)->set = 1;
    fake_events_set++;
    pthread_cond_broadcast(&event_changed);
    pthread_mutex_unlock(&event_lock);
}

static int fake_wait(HANDLE first, HANDLE second, DWORD timeout_ms)
{
    if (!threaded_mode)
        return -1;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += timeout_ms / 1000;
    until.tv_nsec += (long)(timeout_ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&event_lock);
    int which = -1;
    for (;;) {
        if (first && ((FakeEvent *)first)->set) {
            ((FakeEvent *)first)->set = 0;
            which = 0;
            break;
        }
        if (second && ((FakeEvent *)second)->set) {
            ((FakeEvent *)second)->set = 0;
            which = 1;
            break;
        }
        if (pthread_cond_timedwait(&event_changed, &event_lock, &until) != 0)
            break;
    }
    pthread_mutex_unlock(&event_lock);
    return which;
}

typedef struct FakeThread {
    pthread_t thread;
    WindowsThreadEntry entry;
    void *argument;
    int started;
} FakeThread;

static void *thread_main(void *argument)
{
    FakeThread *thread = argument;
    thread->entry(thread->argument);
    return NULL;
}

static HANDLE fake_start_thread(WindowsThreadEntry entry, void *argument)
{
    FakeThread *thread = calloc(1, sizeof *thread);
    fake_threads_started++;
    thread->entry = entry;
    thread->argument = argument;
    if (threaded_mode) {
        pthread_create(&thread->thread, NULL, thread_main, thread);
        thread->started = 1;
    }
    return thread;
}

static void fake_join_thread(HANDLE handle)
{
    FakeThread *thread = handle;
    if (thread && thread->started) {
        pthread_join(thread->thread, NULL);
        thread->started = 0;
    }
}

static void fake_close_handle(HANDLE handle)
{
    free(handle);  // events and threads alike are plain allocations here
}

static int64_t fake_now_100ns(void)
{
    pthread_mutex_lock(&fake_lock);
    int64_t now = fake_now;
    pthread_mutex_unlock(&fake_lock);
    return now;
}

// ---- the test's controls ----

void fake_win32_reset(void)
{
    fake_calls_without_com = 0;
    for (int index = 0; index < fake_transform_count; index++)
        free(fake_transforms[index]);
    for (int index = 0; index < fake_client_count; index++) {
        free(fake_clients[index]->staging);
        free(fake_clients[index]);
    }
    fake_transform_count = 0;
    fake_transforms_alive = 0;
    fake_activates_alive = 0;
    fake_shutdowns = 0;
    fake_types_alive = 0;
    fake_samples_alive = 0;
    fake_buffers_alive = 0;
    fake_startups = 0;
    fake_mfplat_missing = 0;
    fake_offer_i420_only = 0;
    fake_provide_samples = 0;
    fake_picture_yuv[0] = 126;
    fake_picture_yuv[1] = 128;
    fake_picture_yuv[2] = 128;
    fake_queue_limit = 6;
    fake_video_hold = 2;
    fake_client_count = 0;
    fake_clients_alive = 0;
    fake_no_audio_device = 0;
    fake_heard_count = 0;
    fake_now = 1000000000;
    fake_events_set = 0;
    fake_threads_started = 0;
    registry_count = 0;
    devices_alive = 0;
}

void fake_register(int kind, const GUID *subtype, const char *name, int accepts_user_data)
{
    if (registry_count == 16)
        return;
    Registered *entry = &registry[registry_count++];
    entry->kind = kind;
    entry->subtype = *subtype;
    snprintf(entry->name, sizeof entry->name, "%s", name);
    entry->accepts_user_data = accepts_user_data;
}

static FakeClient *newest_live_client(void)
{
    for (int index = fake_client_count - 1; index >= 0; index--)
        if (fake_clients[index]->references > 0)
            return fake_clients[index];
    return NULL;
}

void fake_device_play(int64_t frames)
{
    pthread_mutex_lock(&fake_lock);
    FakeClient *client = newest_live_client();
    HANDLE event = NULL;
    if (client && client->started && !client->invalid) {
        int64_t held = client->written - client->played;
        if (frames > held)
            frames = held;
        for (int64_t frame = 0; frame < frames; frame++) {
            if (fake_heard_count < (int64_t)(sizeof fake_heard / sizeof fake_heard[0]))
                fake_heard[fake_heard_count++] = client->queue[(client->played + frame) % 96000];
        }
        client->played += frames;
        event = client->event;
    }
    pthread_mutex_unlock(&fake_lock);
    fake_set_event(event);
}

void fake_advance(int64_t delta_100ns)
{
    pthread_mutex_lock(&fake_lock);
    fake_now += delta_100ns;
    pthread_mutex_unlock(&fake_lock);
}

void fake_device_invalidate(void)
{
    pthread_mutex_lock(&fake_lock);
    FakeClient *client = newest_live_client();
    if (client)
        client->invalid = 1;
    pthread_mutex_unlock(&fake_lock);
}

WindowsMediaApi fake_api(int threaded)
{
    threaded_mode = threaded;
    WindowsMediaApi api;
    memset(&api, 0, sizeof api);
    api.load = fake_load;
    api.unload = fake_unload;
    api.com_initialize = fake_com_initialize;
    api.com_uninitialize = fake_com_uninitialize;
    api.create_device_enumerator = fake_device_enumerator;
    api.task_memory_free = fake_task_memory_free;
    api.create_event = fake_create_event;
    api.set_event = fake_set_event;
    api.wait = fake_wait;
    api.start_thread = fake_start_thread;
    api.join_thread = fake_join_thread;
    api.close_handle = fake_close_handle;
    api.now_100ns = fake_now_100ns;
    return api;
}

int fake_com_balance(void)
{
    return __atomic_load_n(&com_balance, __ATOMIC_RELAXED);
}
