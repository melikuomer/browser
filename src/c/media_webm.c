// WebM / Matroska reader: EBML header, Segment (known or unknown size), Info, Tracks, Cues,
// and Clusters (known or unknown size) with SimpleBlocks and BlockGroups, all three lacings.
// Untrusted input: element sizes are checked against what is left before they are read, and
// numbers are capped before arithmetic. media.h has the contract.
//
// Parsing is incremental and whole-element: a top-level element (or, inside a Cluster, one
// child) is read only once all of its bytes are here; Segment and Cluster headers are
// entered rather than read whole, so a Cluster's blocks come out as they arrive.
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "media.h"
#include "media_internal.h"

enum {
    ID_EBML = 0x1A45DFA3,
    ID_DOCTYPE = 0x4282,
    ID_SEGMENT = 0x18538067,
    ID_SEEK_HEAD = 0x114D9B74,
    ID_INFO = 0x1549A966,
    ID_TIMECODE_SCALE = 0x2AD7B1,
    ID_DURATION = 0x4489,
    ID_TRACKS = 0x1654AE6B,
    ID_TRACK_ENTRY = 0xAE,
    ID_TRACK_NUMBER = 0xD7,
    ID_TRACK_TYPE = 0x83,
    ID_CODEC_ID = 0x86,
    ID_CODEC_PRIVATE = 0x63A2,
    ID_DEFAULT_DURATION = 0x23E383,
    ID_CODEC_DELAY = 0x56AA,
    ID_VIDEO = 0xE0,
    ID_PIXEL_WIDTH = 0xB0,
    ID_PIXEL_HEIGHT = 0xBA,
    ID_AUDIO = 0xE1,
    ID_SAMPLING_FREQUENCY = 0xB5,
    ID_CHANNELS = 0x9F,
    ID_CONTENT_ENCODINGS = 0x6D80,
    ID_CLUSTER = 0x1F43B675,
    ID_TIMECODE = 0xE7,
    ID_SIMPLE_BLOCK = 0xA3,
    ID_BLOCK_GROUP = 0xA0,
    ID_BLOCK = 0xA1,
    ID_BLOCK_DURATION = 0x9B,
    ID_REFERENCE_BLOCK = 0xFB,
    ID_POSITION = 0xA7,
    ID_PREV_SIZE = 0xAB,
    ID_CUES = 0x1C53BB6B,
    ID_CUE_POINT = 0xBB,
    ID_CUE_TIME = 0xB3,
    ID_CUE_TRACK_POSITIONS = 0xB7,
    ID_CUE_TRACK = 0xF7,
    ID_CUE_CLUSTER_POSITION = 0xF1,
    ID_VOID = 0xEC,
    ID_CRC32 = 0xBF,
    ID_TAGS = 0x1254C367,
    ID_CHAPTERS = 0x1043A770,
    ID_ATTACHMENTS = 0x1941A469,
};

#define UNKNOWN_SIZE UINT64_MAX

static int fail(MediaDemuxer *demuxer, const char *message)
{
    if (!demuxer->error[0])
        snprintf(demuxer->error, sizeof demuxer->error, "webm: %s", message);
    return -1;
}

// An element id (marker bit kept, 1-4 bytes). Returns its byte length, 0 when more bytes are
// needed, -1 when malformed.
static int read_id(const uint8_t *at, size_t left, uint32_t *id)
{
    if (left == 0)
        return 0;
    uint8_t first = at[0];
    int length = first & 0x80 ? 1 : first & 0x40 ? 2 : first & 0x20 ? 3 : first & 0x10 ? 4 : -1;
    if (length < 0)
        return -1;
    if ((size_t)length > left)
        return 0;
    uint32_t value = 0;
    for (int index = 0; index < length; index++)
        value = value << 8 | at[index];
    *id = value;
    return length;
}

// A size vint (marker removed, 1-8 bytes; all value bits set: unknown). Same returns as read_id.
static int read_size(const uint8_t *at, size_t left, uint64_t *size)
{
    if (left == 0)
        return 0;
    uint8_t first = at[0];
    int length = 1;
    while (length <= 8 && !(first & (0x80 >> (length - 1))))
        length++;
    if (length > 8)
        return -1;
    if ((size_t)length > left)
        return 0;
    uint64_t value = first & (0xFFu >> length);
    int all_ones = value == (0xFFu >> length);
    for (int index = 1; index < length; index++) {
        value = value << 8 | at[index];
        all_ones &= at[index] == 0xFF;
    }
    *size = all_ones ? UNKNOWN_SIZE : value;
    return length;
}

typedef struct Element {
    uint32_t id;
    uint64_t size;          // UNKNOWN_SIZE allowed only where the caller says so
    size_t header_length;
} Element;

// 1 read, 0 need more bytes, -1 malformed.
static int read_header(const uint8_t *at, size_t left, Element *element)
{
    int id_length = read_id(at, left, &element->id);
    if (id_length <= 0)
        return id_length;
    int size_length = read_size(at + id_length, left - (size_t)id_length, &element->size);
    if (size_length <= 0)
        return size_length;
    element->header_length = (size_t)(id_length + size_length);
    return 1;
}

static uint64_t read_unsigned(const uint8_t *at, uint64_t size)
{
    uint64_t value = 0;
    for (uint64_t index = 0; index < size && index < 8; index++)
        value = value << 8 | at[index];
    return value;
}

static double read_float(const uint8_t *at, uint64_t size)
{
    if (size == 4) {
        uint32_t bits = (uint32_t)read_unsigned(at, 4);
        float value;
        memcpy(&value, &bits, sizeof value);
        return value;
    }
    if (size == 8) {
        uint64_t bits = read_unsigned(at, 8);
        double value;
        memcpy(&value, &bits, sizeof value);
        return value;
    }
    return 0;
}

// Children of a master element held whole in [at, end): calls visit for each. Returns 0, or -1
// when a child does not fit (an unknown size is not allowed inside a whole element).
typedef int (*Visit)(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size);

static int each_child(MediaDemuxer *demuxer, const uint8_t *at, uint64_t size, Visit visit, void *context)
{
    const uint8_t *end = at + size;
    while (at < end) {
        Element element;
        int read = read_header(at, (size_t)(end - at), &element);
        if (read <= 0 || element.size == UNKNOWN_SIZE || element.size > (uint64_t)(end - at) - element.header_length)
            return fail(demuxer, "an element overruns its parent");
        if (visit(demuxer, context, element.id, at + element.header_length, element.size) < 0)
            return -1;
        at += element.header_length + element.size;
    }
    return 0;
}

// ---- Info, Tracks, Cues ------------------------------------------------------------------------

static int visit_info(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    (void)context;
    if (id == ID_TIMECODE_SCALE) {
        uint64_t scale = read_unsigned(data, size);
        if (scale == 0 || scale > 1000000000ull)
            return fail(demuxer, "TimecodeScale out of range");
        demuxer->webm_timecode_scale = scale;
    } else if (id == ID_DURATION) {
        double duration = read_float(data, size);
        if (duration > 0 && duration < 1e15)
            demuxer->webm_duration = duration;
    }
    return 0;
}

typedef struct TrackBuilder {
    MediaTrackConfig track;
    uint64_t type;
    char codec_id[32];
    const uint8_t *private_data;
    uint64_t private_size;
    uint64_t default_duration_ns;
    uint64_t codec_delay_ns;
    int encoded;
} TrackBuilder;

static int visit_video(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    (void)demuxer;
    TrackBuilder *builder = context;
    if (id == ID_PIXEL_WIDTH)
        builder->track.width = (uint32_t)read_unsigned(data, size);
    else if (id == ID_PIXEL_HEIGHT)
        builder->track.height = (uint32_t)read_unsigned(data, size);
    return 0;
}

static int visit_audio(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    (void)demuxer;
    TrackBuilder *builder = context;
    if (id == ID_SAMPLING_FREQUENCY) {
        double rate = read_float(data, size);
        builder->track.sample_rate = rate > 0 && rate < 1e7 ? (uint32_t)rate : 0;
    } else if (id == ID_CHANNELS) {
        uint64_t channels = read_unsigned(data, size);
        builder->track.channels = channels < 256 ? (uint32_t)channels : 0;
    }
    return 0;
}

static int visit_track_entry(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    TrackBuilder *builder = context;
    switch (id) {
    case ID_TRACK_NUMBER:
        builder->track.id = (uint32_t)read_unsigned(data, size);
        break;
    case ID_TRACK_TYPE:
        builder->type = read_unsigned(data, size);
        break;
    case ID_CODEC_ID: {
        size_t length = size < sizeof builder->codec_id - 1 ? (size_t)size : sizeof builder->codec_id - 1;
        memcpy(builder->codec_id, data, length);
        builder->codec_id[length] = 0;
        break;
    }
    case ID_CODEC_PRIVATE:
        builder->private_data = data;
        builder->private_size = size;
        break;
    case ID_DEFAULT_DURATION:
        builder->default_duration_ns = read_unsigned(data, size);
        break;
    case ID_CODEC_DELAY:
        builder->codec_delay_ns = read_unsigned(data, size);
        break;
    case ID_VIDEO:
        return each_child(demuxer, data, size, visit_video, builder);
    case ID_AUDIO:
        return each_child(demuxer, data, size, visit_audio, builder);
    case ID_CONTENT_ENCODINGS:
        builder->encoded = 1;
        break;
    default:
        break;
    }
    return 0;
}

static const uint8_t *keep_extra(MediaDemuxer *demuxer, const uint8_t *bytes, uint64_t length, uint32_t *kept_length)
{
    *kept_length = 0;
    if (length == 0 || length > MEDIA_MAXIMUM_EXTRA_BYTES - demuxer->extra_used)
        return NULL;
    if (!demuxer->extra) {
        demuxer->extra = malloc(MEDIA_MAXIMUM_EXTRA_BYTES);
        if (!demuxer->extra)
            return NULL;
    }
    uint8_t *copy = demuxer->extra + demuxer->extra_used;
    memcpy(copy, bytes, (size_t)length);
    demuxer->extra_used += (uint32_t)length;
    *kept_length = (uint32_t)length;
    return copy;
}

typedef struct TracksContext {
    MediaTrackConfig tracks[MEDIA_MAXIMUM_TRACKS];
    uint32_t count;
} TracksContext;

static int visit_tracks(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    TracksContext *tracks = context;
    if (id != ID_TRACK_ENTRY)
        return 0;
    TrackBuilder builder;
    memset(&builder, 0, sizeof builder);
    builder.track.duration_us = -1;
    if (each_child(demuxer, data, size, visit_track_entry, &builder) < 0)
        return -1;
    if (builder.track.id != 0 && demuxer->webm_declared_count < 64)
        demuxer->webm_declared[demuxer->webm_declared_count++] = builder.track.id;
    if (builder.type != 1 && builder.type != 2)
        return 0;  // subtitles, buttons, metadata
    if (builder.encoded)
        return fail(demuxer, "encrypted or compressed tracks are not supported");
    if (builder.track.id == 0)
        return fail(demuxer, "a track without a number");
    if (tracks->count == MEDIA_MAXIMUM_TRACKS)
        return fail(demuxer, "more than 16 tracks");
    for (uint32_t index = 0; index < tracks->count; index++)
        if (tracks->tracks[index].id == builder.track.id)
            return fail(demuxer, "two tracks with one number");
    MediaTrackConfig *track = &builder.track;
    track->kind = builder.type == 1 ? MEDIA_TRACK_VIDEO : MEDIA_TRACK_AUDIO;
    track->default_duration_us = (int64_t)(builder.default_duration_ns / 1000);
    track->codec_delay_us = (int64_t)(builder.codec_delay_ns / 1000);
    track->extra = keep_extra(demuxer, builder.private_data, builder.private_size, &track->extra_length);
    const char *codec = builder.codec_id;
    if (strcmp(codec, "V_VP8") == 0) {
        snprintf(track->codec, sizeof track->codec, "vp8");
    } else if (strcmp(codec, "V_VP9") == 0) {
        snprintf(track->codec, sizeof track->codec, "vp9");
    } else if (strcmp(codec, "V_AV1") == 0) {
        if (builder.private_size >= 4)
            media_codec_av1_string(track->codec, sizeof track->codec, builder.private_data, (size_t)builder.private_size);
        else
            snprintf(track->codec, sizeof track->codec, "av01");
    } else if (strcmp(codec, "V_MPEG4/ISO/AVC") == 0) {
        media_codec_avc_string(track->codec, sizeof track->codec, "avc1", builder.private_data, (size_t)builder.private_size);
    } else if (strcmp(codec, "V_MPEGH/ISO/HEVC") == 0) {
        media_codec_hevc_string(track->codec, sizeof track->codec, "hvc1", builder.private_data, (size_t)builder.private_size);
    } else if (strcmp(codec, "A_OPUS") == 0) {
        snprintf(track->codec, sizeof track->codec, "opus");
        // CodecDelay is the container's word for the OpusHead pre-skip; take the head's when absent.
        if (track->codec_delay_us == 0 && builder.private_size >= 12 && memcmp(builder.private_data, "OpusHead", 8) == 0)
            track->codec_delay_us = (int64_t)(builder.private_data[10] | builder.private_data[11] << 8) * 1000000 / 48000;
        if (track->sample_rate == 0)
            track->sample_rate = 48000;
    } else if (strcmp(codec, "A_VORBIS") == 0) {
        snprintf(track->codec, sizeof track->codec, "vorbis");
    } else if (strncmp(codec, "A_AAC", 5) == 0) {
        int object_type = media_aac_object_type(builder.private_data, (size_t)builder.private_size);
        snprintf(track->codec, sizeof track->codec, "mp4a.40.%d", object_type > 0 ? object_type : 2);
    } else if (strcmp(codec, "A_FLAC") == 0) {
        snprintf(track->codec, sizeof track->codec, "flac");
    } else {
        snprintf(track->codec, sizeof track->codec, "%s", codec[0] ? codec : "unknown");
    }
    tracks->tracks[tracks->count++] = *track;
    return 0;
}

typedef struct CueBuilder {
    int64_t time;
    uint64_t position;
    uint32_t track;
    int have_position;
} CueBuilder;

static int visit_cue_positions(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    (void)demuxer;
    CueBuilder *cue = context;
    if (id == ID_CUE_TRACK) {
        cue->track = (uint32_t)read_unsigned(data, size);
    } else if (id == ID_CUE_CLUSTER_POSITION) {
        cue->position = read_unsigned(data, size);
        cue->have_position = 1;
    }
    return 0;
}

static int visit_cue_point(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    CueBuilder *cue = context;
    if (id == ID_CUE_TIME)
        cue->time = (int64_t)(read_unsigned(data, size) & 0x7FFFFFFFFFFFull);
    else if (id == ID_CUE_TRACK_POSITIONS && !cue->have_position)
        return each_child(demuxer, data, size, visit_cue_positions, cue);
    return 0;
}

static int visit_cues(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    (void)context;
    if (id != ID_CUE_POINT)
        return 0;
    CueBuilder cue = {0, 0, 0, 0};
    if (each_child(demuxer, data, size, visit_cue_point, &cue) < 0)
        return -1;
    if (!cue.have_position || demuxer->cue_count >= MEDIA_MAXIMUM_CUES)
        return 0;
    if (demuxer->cue_count == demuxer->cue_capacity) {
        uint32_t capacity = demuxer->cue_capacity ? demuxer->cue_capacity * 2 : 64;
        MediaCue *grown = realloc(demuxer->cues, (size_t)capacity * sizeof *grown);
        if (!grown)
            return fail(demuxer, "out of memory");
        demuxer->cues = grown;
        demuxer->cue_capacity = capacity;
    }
    MediaCue *entry = &demuxer->cues[demuxer->cue_count++];
    entry->time_us = (int64_t)((uint64_t)cue.time * demuxer->webm_timecode_scale / 1000);
    entry->cluster_position = cue.position;
    entry->track = cue.track;
    return 0;
}

static int visit_ebml(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    (void)context;
    if (id == ID_DOCTYPE) {
        int webm = size == 4 && memcmp(data, "webm", 4) == 0;
        int matroska = size == 8 && memcmp(data, "matroska", 8) == 0;
        // Writers pad strings with NULs.
        while (size > 0 && data[size - 1] == 0)
            size--;
        webm |= size == 4 && memcmp(data, "webm", 4) == 0;
        matroska |= size == 8 && memcmp(data, "matroska", 8) == 0;
        if (!webm && !matroska)
            return fail(demuxer, "DocType is neither webm nor matroska");
    }
    return 0;
}

// ---- blocks ----------------------------------------------------------------------------------------

static int find_track(const MediaDemuxer *demuxer, uint64_t number)
{
    for (uint32_t index = 0; index < demuxer->track_count; index++)
        if (demuxer->tracks[index].id == number)
            return (int)index;
    return -1;
}

static int64_t timecode_to_us(const MediaDemuxer *demuxer, int64_t timecode)
{
    // Clamped so the product stays inside int64 for any TimecodeScale (<= 1e9): no real file
    // comes near 2^62 ns (146 years).
    int64_t scale = (int64_t)demuxer->webm_timecode_scale;
    int64_t limit = ((int64_t)1 << 62) / scale;
    if (timecode > limit)
        timecode = limit;
    if (timecode < -limit)
        timecode = -limit;
    return timecode * scale / 1000;
}

static int deliver(MediaDemuxer *demuxer, const MediaDemuxSink *sink, MediaFrame *frame)
{
    demuxer->frames_out++;
    if (sink && sink->frame && sink->frame(sink->context, frame))
        return fail(demuxer, "stopped by its reader");
    return 0;
}

// The held frame of a track goes out, its duration the gap to `next_pts` when it had none
// (next_pts < 0: the cluster ended; the largest gap seen on the track stands in).
static int release_held(MediaDemuxer *demuxer, const MediaDemuxSink *sink, uint32_t track, int64_t next_pts)
{
    struct WebmHeld *held = &demuxer->webm_held[track];
    if (!held->used)
        return 0;
    held->used = 0;
    MediaFrame frame = held->frame;
    if (!held->has_duration) {
        if (next_pts >= 0 && next_pts > frame.pts_us) {
            frame.duration_us = next_pts - frame.pts_us;
            if (frame.duration_us > demuxer->webm_largest_gap_us[track])
                demuxer->webm_largest_gap_us[track] = frame.duration_us;
        } else {
            frame.duration_us = demuxer->webm_largest_gap_us[track];
        }
    }
    frame.data = held->bytes;
    return deliver(demuxer, sink, &frame);
}

static int release_all(MediaDemuxer *demuxer, const MediaDemuxSink *sink)
{
    for (uint32_t index = 0; index < demuxer->track_count; index++)
        if (release_held(demuxer, sink, index, -1) < 0)
            return -1;
    return 0;
}

// One frame of a block: out at once when its duration is known, else held for the next one.
static int frame_out(MediaDemuxer *demuxer, const MediaDemuxSink *sink, MediaFrame *frame, int has_duration)
{
    uint32_t track = frame->track;
    if (release_held(demuxer, sink, track, frame->pts_us) < 0)
        return -1;
    if (has_duration)
        return deliver(demuxer, sink, frame);
    struct WebmHeld *held = &demuxer->webm_held[track];
    if (frame->length > held->capacity) {
        uint8_t *grown = realloc(held->bytes, frame->length);
        if (!grown)
            return fail(demuxer, "out of memory");
        held->bytes = grown;
        held->capacity = frame->length;
    }
    if (frame->length)
        memcpy(held->bytes, frame->data, frame->length);
    held->frame = *frame;
    held->has_duration = 0;
    held->used = 1;
    return 0;
}

// A Block or SimpleBlock payload. duration_ticks < 0: none given (BlockDuration absent).
static int read_block(MediaDemuxer *demuxer, const MediaDemuxSink *sink, const uint8_t *data, uint64_t size, uint64_t absolute,
                      int simple, int keyframe_from_group, int64_t duration_ticks)
{
    if (!demuxer->have_init)
        return fail(demuxer, "a block before Tracks");
    if (!demuxer->webm_have_cluster_timecode)
        return fail(demuxer, "a block before its Cluster's Timecode");
    uint64_t number;
    int number_length = read_size(data, (size_t)size, &number);
    if (number_length <= 0 || number == UNKNOWN_SIZE || size < (uint64_t)number_length + 3)
        return fail(demuxer, "short block header");
    int track = find_track(demuxer, number);
    if (track < 0) {
        for (uint32_t index = 0; index < demuxer->webm_declared_count; index++)
            if (demuxer->webm_declared[index] == number)
                return 0;  // a track we did not keep (subtitles): its blocks are skipped
        return fail(demuxer, "a block for a track Tracks did not declare");
    }
    const uint8_t *at = data + number_length;
    int16_t relative = (int16_t)(at[0] << 8 | at[1]);
    uint8_t flags = at[2];
    at += 3;
    uint64_t left = size - (uint64_t)number_length - 3;
    uint64_t header_bytes = (uint64_t)number_length + 3;
    int keyframe = simple ? (flags & 0x80) != 0 : keyframe_from_group;
    if (demuxer->tracks[track].kind == MEDIA_TRACK_AUDIO)
        keyframe = 1;
    int64_t pts = timecode_to_us(demuxer, demuxer->webm_cluster_timecode + relative);
    int lacing = (flags >> 1) & 3;
    uint32_t frame_count = 1;
    uint64_t sizes[256];
    if (lacing != 0) {
        if (left < 1)
            return fail(demuxer, "short lace count");
        frame_count = (uint32_t)at[0] + 1;
        at++;
        left--;
        header_bytes++;
        uint64_t used = 0;
        if (lacing == 1) {  // Xiph: each size as a run of 255s and a final byte
            for (uint32_t index = 0; index + 1 < frame_count; index++) {
                uint64_t value = 0;
                for (;;) {
                    if (left == 0)
                        return fail(demuxer, "short Xiph lace");
                    uint8_t byte = *at++;
                    left--;
                    header_bytes++;
                    value += byte;
                    if (byte != 255)
                        break;
                }
                sizes[index] = value;
                used += value;
            }
        } else if (lacing == 3) {  // EBML: the first size, then signed differences
            uint64_t first;
            int length = read_size(at, (size_t)left, &first);
            if (length <= 0 || first == UNKNOWN_SIZE)
                return fail(demuxer, "bad EBML lace");
            at += length;
            left -= (uint64_t)length;
            header_bytes += (uint64_t)length;
            sizes[0] = first;
            used = first;
            int64_t previous = (int64_t)first;
            for (uint32_t index = 1; index + 1 < frame_count; index++) {
                uint64_t raw;
                length = read_size(at, (size_t)left, &raw);
                if (length <= 0 || raw == UNKNOWN_SIZE)
                    return fail(demuxer, "bad EBML lace");
                int64_t bias = ((int64_t)1 << (7 * length - 1)) - 1;
                int64_t value = previous + ((int64_t)raw - bias);
                if (value < 0 || value > (int64_t)MEDIA_MAXIMUM_FRAME_BYTES)
                    return fail(demuxer, "bad EBML lace size");
                at += length;
                left -= (uint64_t)length;
                header_bytes += (uint64_t)length;
                sizes[index] = (uint64_t)value;
                used += (uint64_t)value;
                previous = value;
            }
        }
        if (lacing == 2) {  // fixed: equal parts
            if (left % frame_count != 0)
                return fail(demuxer, "fixed lace does not divide");
            for (uint32_t index = 0; index < frame_count; index++)
                sizes[index] = left / frame_count;
        } else {
            if (used > left)
                return fail(demuxer, "laced sizes overrun the block");
            sizes[frame_count - 1] = left - used;
        }
    } else {
        sizes[0] = left;
    }
    const MediaTrackConfig *config = &demuxer->tracks[track];
    int is_opus = strcmp(config->codec, "opus") == 0;
    int64_t block_duration = duration_ticks >= 0 ? timecode_to_us(demuxer, duration_ticks) : -1;
    uint64_t offset = absolute + header_bytes;
    for (uint32_t index = 0; index < frame_count; index++) {
        if (sizes[index] > MEDIA_MAXIMUM_FRAME_BYTES)
            return fail(demuxer, "a frame over 16 MB");
        MediaFrame frame;
        frame.track = (uint32_t)track;
        frame.keyframe = (uint8_t)keyframe;
        frame.pts_us = pts;
        frame.dts_us = pts;
        frame.offset = offset;
        frame.length = (uint32_t)sizes[index];
        frame.data = at;
        int64_t duration = -1;
        if (block_duration >= 0 && frame_count == 1)
            duration = block_duration;
        else if (config->default_duration_us > 0)
            duration = config->default_duration_us;
        else if (is_opus && frame.length > 0)
            duration = (int64_t)media_opus_packet_samples(at, frame.length) * 1000000 / 48000;
        else if (block_duration >= 0)
            duration = block_duration / frame_count;
        if (frame_count > 1 && duration < 0)
            return fail(demuxer, "a laced block whose frames have no duration");
        frame.duration_us = duration > 0 ? duration : 0;
        if (frame_out(demuxer, sink, &frame, duration >= 0) < 0)
            return -1;
        at += sizes[index];
        offset += sizes[index];
        pts += duration > 0 ? duration : 0;
    }
    return 0;
}

typedef struct GroupContext {
    const uint8_t *block;
    uint64_t block_size;
    uint64_t block_offset;  // from the group's data start
    int64_t duration;
    int referenced;
    const uint8_t *group_start;
} GroupContext;

static int visit_group(MediaDemuxer *demuxer, void *context, uint32_t id, const uint8_t *data, uint64_t size)
{
    GroupContext *group = context;
    if (id == ID_BLOCK) {
        group->block = data;
        group->block_size = size;
        group->block_offset = (uint64_t)(data - group->group_start);
    } else if (id == ID_BLOCK_DURATION) {
        group->duration = (int64_t)(read_unsigned(data, size) & 0xFFFFFFFFFFull);
    } else if (id == ID_REFERENCE_BLOCK) {
        group->referenced = 1;
    }
    (void)demuxer;
    return 0;
}

// ---- the top-level loop ----------------------------------------------------------------------------

static int end_cluster(MediaDemuxer *demuxer, const MediaDemuxSink *sink)
{
    demuxer->webm_in_cluster = 0;
    demuxer->webm_have_cluster_timecode = 0;
    return release_all(demuxer, sink);
}

static int is_cluster_child(uint32_t id)
{
    return id == ID_TIMECODE || id == ID_SIMPLE_BLOCK || id == ID_BLOCK_GROUP || id == ID_POSITION || id == ID_PREV_SIZE || id == ID_VOID ||
           id == ID_CRC32 || id == 0xAF /* EncryptedBlock */ || id == 0x5854 /* SilentTracks */;
}

long media_webm_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                     const MediaDemuxSink *sink)
{
    size_t position = 0;
    for (;;) {
        uint64_t absolute = base_offset + position;
        if (demuxer->webm_in_cluster && demuxer->webm_cluster_end != UNKNOWN_SIZE && absolute >= demuxer->webm_cluster_end) {
            if (end_cluster(demuxer, sink) < 0)
                return -1;
        }
        if (demuxer->webm_in_segment && demuxer->webm_segment_end != UNKNOWN_SIZE && absolute >= demuxer->webm_segment_end)
            demuxer->webm_in_segment = 0;
        if (position == length)
            break;
        Element element;
        int read = read_header(bytes + position, length - position, &element);
        if (read < 0)
            return fail(demuxer, "malformed element header");
        if (read == 0)
            break;
        uint32_t id = element.id;
        uint64_t data_start = absolute + element.header_length;
        if (id == ID_EBML) {
            // A (new) stream starts: whatever cluster was open is over.
            if (demuxer->webm_in_cluster && end_cluster(demuxer, sink) < 0)
                return -1;
            demuxer->webm_in_segment = 0;
            if (element.size == UNKNOWN_SIZE)
                return fail(demuxer, "an EBML header of unknown size");
        }
        if (id == ID_SEGMENT) {
            if (demuxer->webm_in_cluster && end_cluster(demuxer, sink) < 0)
                return -1;
            demuxer->webm_in_segment = 1;
            demuxer->webm_segment_data = data_start;
            // MSE appends a Segment's clusters from anywhere in the file, so its size cannot be
            // trusted against stream positions there: treated as unknown (as players do).
            demuxer->webm_segment_end = element.size == UNKNOWN_SIZE || demuxer->segments ? UNKNOWN_SIZE : data_start + element.size;
            position += element.header_length;
            continue;
        }
        if (id == ID_CLUSTER) {
            if (!demuxer->have_init)
                return fail(demuxer, "a Cluster before Tracks");
            if (demuxer->webm_in_cluster && end_cluster(demuxer, sink) < 0)
                return -1;
            demuxer->webm_in_cluster = 1;
            demuxer->webm_have_cluster_timecode = 0;
            demuxer->webm_cluster_end = element.size == UNKNOWN_SIZE ? UNKNOWN_SIZE : data_start + element.size;
            position += element.header_length;
            continue;
        }
        if (demuxer->webm_in_cluster && !is_cluster_child(id)) {
            // Only an unknown-size cluster ends this way: a known one ends by its size above.
            if (end_cluster(demuxer, sink) < 0)
                return -1;
        }
        if (element.size == UNKNOWN_SIZE)
            return fail(demuxer, "an element of unknown size where one is not allowed");
        if (element.size > MEDIA_MAXIMUM_BOX_BYTES)
            return fail(demuxer, "an element over 256 MB");
        if (element.size > length - position - element.header_length)
            break;  // wait for the rest
        const uint8_t *data = bytes + position + element.header_length;
        int result = 0;
        if (demuxer->webm_in_cluster) {
            if (id == ID_TIMECODE) {
                uint64_t timecode = read_unsigned(data, element.size);
                if (timecode > (1ull << 43))
                    return fail(demuxer, "Cluster Timecode out of range");
                demuxer->webm_cluster_timecode = (int64_t)timecode;
                demuxer->webm_have_cluster_timecode = 1;
            } else if (id == ID_SIMPLE_BLOCK) {
                result = read_block(demuxer, sink, data, element.size, data_start, 1, 0, -1);
            } else if (id == ID_BLOCK_GROUP) {
                GroupContext group = {NULL, 0, 0, -1, 0, data};
                result = each_child(demuxer, data, element.size, visit_group, &group);
                if (result == 0 && group.block)
                    result = read_block(demuxer, sink, group.block, group.block_size, data_start + group.block_offset, 0, !group.referenced,
                                        group.duration);
            }
        } else if (id == ID_EBML) {
            result = each_child(demuxer, data, element.size, visit_ebml, NULL);
            demuxer->webm_header_seen = result == 0;
        } else if (id == ID_INFO) {
            result = each_child(demuxer, data, element.size, visit_info, NULL);
            if (result == 0 && demuxer->webm_duration > 0)
                demuxer->duration_us = (int64_t)(demuxer->webm_duration * (double)demuxer->webm_timecode_scale / 1000.0);
        } else if (id == ID_TRACKS) {
            if (!demuxer->webm_header_seen)
                return fail(demuxer, "Tracks without an EBML header");
            TracksContext tracks;
            tracks.count = 0;
            demuxer->extra_used = 0;
            demuxer->webm_declared_count = 0;
            result = each_child(demuxer, data, element.size, visit_tracks, &tracks);
            if (result == 0 && tracks.count == 0)
                result = fail(demuxer, "no audio or video track");
            if (result == 0) {
                memcpy(demuxer->tracks, tracks.tracks, sizeof tracks.tracks[0] * tracks.count);
                demuxer->track_count = tracks.count;
                for (uint32_t index = 0; index < tracks.count; index++)
                    demuxer->tracks[index].duration_us = demuxer->duration_us;
                demuxer->have_init = 1;
                if (sink && sink->tracks && sink->tracks(sink->context, demuxer))
                    result = fail(demuxer, "initialization segment refused");
            }
        } else if (id == ID_CUES) {
            demuxer->cue_count = 0;
            result = each_child(demuxer, data, element.size, visit_cues, NULL);
        } else {
            // SeekHead, Tags, Chapters, Attachments, Void, CRC-32, and ids we do not know.
        }
        if (result < 0)
            return -1;
        position += element.header_length + (size_t)element.size;
    }
    if (end_of_input) {
        if (release_all(demuxer, sink) < 0)
            return -1;
        if (position < length)
            return fail(demuxer, "the stream ends inside an element");
    }
    return (long)position;
}

void media_webm_reset(MediaDemuxer *demuxer)
{
    for (uint32_t index = 0; index < MEDIA_MAXIMUM_TRACKS; index++)
        demuxer->webm_held[index].used = 0;
    demuxer->webm_in_cluster = 0;
    demuxer->webm_have_cluster_timecode = 0;
}

void media_webm_free(MediaDemuxer *demuxer)
{
    for (uint32_t index = 0; index < MEDIA_MAXIMUM_TRACKS; index++) {
        free(demuxer->webm_held[index].bytes);
        demuxer->webm_held[index].bytes = NULL;
        demuxer->webm_held[index].capacity = 0;
    }
    free(demuxer->cues);
    demuxer->cues = NULL;
    demuxer->cue_count = 0;
    demuxer->cue_capacity = 0;
}
