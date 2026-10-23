// ISO BMFF (mp4, fragmented mp4) reader: tracks from moov, coded frames from the sample
// tables (a progressive file) or from moof + mdat pairs (fragments, MSE). Untrusted input:
// every read goes through a Reader that refuses to pass its end, and a box's size is checked
// against its parent's before anything inside it is read. media.h has the contract.
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "media.h"
#include "media_internal.h"

typedef struct Reader {
    const uint8_t *at;
    const uint8_t *end;
    int failed;  // a read wanted more than was left: what it returned is 0
} Reader;

static Reader reader(const uint8_t *at, size_t length)
{
    Reader result = {at, at + length, 0};
    return result;
}

static size_t left(const Reader *reader)
{
    return (size_t)(reader->end - reader->at);
}

static int take(Reader *reader, size_t count)
{
    if (left(reader) < count) {
        reader->failed = 1;
        reader->at = reader->end;
        return 0;
    }
    return 1;
}

static uint8_t read8(Reader *reader)
{
    if (!take(reader, 1))
        return 0;
    return *reader->at++;
}

static uint16_t read16(Reader *reader)
{
    if (!take(reader, 2))
        return 0;
    uint16_t value = (uint16_t)(reader->at[0] << 8 | reader->at[1]);
    reader->at += 2;
    return value;
}

static uint32_t read24(Reader *reader)
{
    if (!take(reader, 3))
        return 0;
    uint32_t value = (uint32_t)reader->at[0] << 16 | (uint32_t)reader->at[1] << 8 | reader->at[2];
    reader->at += 3;
    return value;
}

static uint32_t read32(Reader *reader)
{
    if (!take(reader, 4))
        return 0;
    uint32_t value = (uint32_t)reader->at[0] << 24 | (uint32_t)reader->at[1] << 16 | (uint32_t)reader->at[2] << 8 | reader->at[3];
    reader->at += 4;
    return value;
}

static uint64_t read64(Reader *reader)
{
    uint64_t high = read32(reader);
    uint64_t low = read32(reader);
    return high << 32 | low;
}

static void skip(Reader *reader, size_t count)
{
    if (take(reader, count))
        reader->at += count;
}

// One box inside reader: its type and a Reader over its payload; reader moves past it.
// Returns 0 at the end or when the box does not fit (reader->failed then).
typedef struct Box {
    uint32_t type;
    Reader payload;
} Box;

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static int next_box(Reader *reader, Box *box)
{
    if (left(reader) == 0)
        return 0;
    if (left(reader) < 8) {
        reader->failed = 1;
        return 0;
    }
    const uint8_t *start = reader->at;
    uint64_t size = read32(reader);
    box->type = read32(reader);
    if (size == 1) {
        size = read64(reader);
    } else if (size == 0) {
        size = (uint64_t)(reader->end - start);  // to the end of the parent
    }
    size_t header = (size_t)(reader->at - start);
    if (reader->failed || size < header || size - header > left(reader)) {
        reader->failed = 1;
        reader->at = reader->end;
        return 0;
    }
    box->payload = (Reader){reader->at, reader->at + (size - header), 0};
    reader->at += size - header;
    return 1;
}

static int fail(MediaDemuxer *demuxer, const char *message)
{
    if (!demuxer->error[0])
        snprintf(demuxer->error, sizeof demuxer->error, "mp4: %s", message);
    return -1;
}

// ---- codec configuration -----------------------------------------------------------------------

// Keeps a copy of a codec configuration record for tracks[].extra.
static const uint8_t *keep_extra(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint32_t *kept_length)
{
    *kept_length = 0;
    if (length == 0)
        return NULL;
    if (length > MEDIA_MAXIMUM_EXTRA_BYTES - demuxer->extra_used)
        return NULL;
    if (!demuxer->extra) {
        demuxer->extra = malloc(MEDIA_MAXIMUM_EXTRA_BYTES);
        if (!demuxer->extra)
            return NULL;
    }
    uint8_t *copy = demuxer->extra + demuxer->extra_used;
    memcpy(copy, bytes, length);
    demuxer->extra_used += (uint32_t)length;
    *kept_length = (uint32_t)length;
    return copy;
}

static void codec_vp9(MediaTrackConfig *track, const Reader *config)
{
    Reader copy = *config;
    read32(&copy);  // version and flags (a full box)
    uint8_t profile = read8(&copy);
    uint8_t level = read8(&copy);
    uint8_t depth = read8(&copy) >> 4;
    snprintf(track->codec, sizeof track->codec, "vp09.%02u.%02u.%02u", profile, level, depth);
}

// esds: an ES_Descriptor holding a DecoderConfigDescriptor holding the AudioSpecificConfig.
// Descriptor lengths use 7 bits per byte, up to 4 bytes.
static uint32_t descriptor_length(Reader *reader)
{
    uint32_t length = 0;
    for (int index = 0; index < 4; index++) {
        uint8_t byte = read8(reader);
        length = length << 7 | (byte & 0x7F);
        if (!(byte & 0x80))
            break;
    }
    return length;
}

static int codec_esds(MediaDemuxer *demuxer, MediaTrackConfig *track, Reader esds)
{
    read32(&esds);  // version and flags
    if (read8(&esds) != 3)
        return fail(demuxer, "esds without an ES descriptor");
    uint32_t length = descriptor_length(&esds);
    if (length > left(&esds))
        length = (uint32_t)left(&esds);
    Reader descriptor = reader(esds.at, length);
    read16(&descriptor);
    uint8_t flags = read8(&descriptor);
    if (flags & 0x80)
        read16(&descriptor);
    if (flags & 0x40)
        skip(&descriptor, read8(&descriptor));
    if (flags & 0x20)
        read16(&descriptor);
    if (read8(&descriptor) != 4)
        return fail(demuxer, "esds without a decoder config descriptor");
    uint32_t config_length = descriptor_length(&descriptor);
    if (config_length > left(&descriptor))
        config_length = (uint32_t)left(&descriptor);
    Reader config = reader(descriptor.at, config_length);
    uint8_t object_type = read8(&config);
    skip(&config, 12);  // stream type, buffer size, bitrates
    if (object_type != 0x40) {
        // MPEG-2 AAC profiles (0x66-0x68) are AAC by another name; 0x69 / 0x6B are MP3.
        snprintf(track->codec, sizeof track->codec, "mp4a.%02X", object_type);
        if (object_type == 0x66 || object_type == 0x67 || object_type == 0x68)
            snprintf(track->codec, sizeof track->codec, "mp4a.40.2");
        return config.failed || descriptor.failed ? fail(demuxer, "short esds") : 0;
    }
    int audio_object_type = 2;
    if (left(&config) > 0 && read8(&config) == 5) {
        uint32_t specific_length = descriptor_length(&config);
        if (specific_length > left(&config))
            specific_length = (uint32_t)left(&config);
        if (specific_length >= 1) {
            audio_object_type = media_aac_object_type(config.at, specific_length);
            track->extra = keep_extra(demuxer, config.at, specific_length, &track->extra_length);
        }
    }
    snprintf(track->codec, sizeof track->codec, "mp4a.40.%d", audio_object_type);
    return 0;
}

// dOps (big-endian, version 0) -> the OpusHead a decoder takes (little-endian, version 1).
static void codec_opus(MediaDemuxer *demuxer, MediaTrackConfig *track, Reader dops)
{
    uint8_t head[19 + 2 + 255];
    uint8_t version = read8(&dops);
    uint8_t channels = read8(&dops);
    uint16_t pre_skip = read16(&dops);
    uint32_t rate = read32(&dops);
    uint16_t gain = read16(&dops);
    uint8_t family = read8(&dops);
    if (dops.failed || version != 0)
        return;
    memcpy(head, "OpusHead", 8);
    head[8] = 1;
    head[9] = channels;
    head[10] = (uint8_t)pre_skip;
    head[11] = (uint8_t)(pre_skip >> 8);
    head[12] = (uint8_t)rate;
    head[13] = (uint8_t)(rate >> 8);
    head[14] = (uint8_t)(rate >> 16);
    head[15] = (uint8_t)(rate >> 24);
    head[16] = (uint8_t)gain;
    head[17] = (uint8_t)(gain >> 8);
    head[18] = family;
    size_t length = 19;
    if (family != 0) {
        uint8_t streams = read8(&dops);
        uint8_t coupled = read8(&dops);
        head[19] = streams;
        head[20] = coupled;
        length = 21;
        for (uint32_t index = 0; index < channels && !dops.failed; index++)
            head[length++] = read8(&dops);
        if (dops.failed)
            return;
    }
    track->extra = keep_extra(demuxer, head, length, &track->extra_length);
    track->codec_delay_us = (int64_t)pre_skip * 1000000 / 48000;
}

// ---- moov ---------------------------------------------------------------------------------------

// ticks (of timescale) to microseconds without overflow for any int64 ticks.
static int64_t ticks_to_us(int64_t ticks, uint32_t timescale)
{
    if (timescale == 0)
        return 0;
    int64_t whole = ticks / (int64_t)timescale;
    int64_t part = ticks % (int64_t)timescale;
    return whole * 1000000 + part * 1000000 / (int64_t)timescale;
}

typedef struct TrackTables {
    Reader stts;
    Reader ctts;
    Reader stsc;
    Reader stsz;
    Reader chunk_offsets;
    Reader stss;
    int have_stts;
    int have_ctts;
    int have_stsc;
    int have_stsz;
    int compact_sizes;  // stz2
    int large_offsets;  // co64
    int have_stss;
    int ctts_version;
} TrackTables;

// One stsd sample entry: the codec string and configuration.
static int read_sample_entry(MediaDemuxer *demuxer, MediaTrackConfig *track, Reader stsd)
{
    read32(&stsd);  // version and flags
    uint32_t count = read32(&stsd);
    Box entry;
    if (count == 0 || !next_box(&stsd, &entry))
        return fail(demuxer, "stsd without a sample entry");
    uint32_t format = entry.type;
    Reader body = entry.payload;
    if (format == FOURCC('e', 'n', 'c', 'v') || format == FOURCC('e', 'n', 'c', 'a'))
        return fail(demuxer, "encrypted tracks are not supported");
    if (track->kind == MEDIA_TRACK_VIDEO) {
        skip(&body, 6 + 2 + 16);
        track->width = read16(&body);
        track->height = read16(&body);
        skip(&body, 50);
    } else {
        skip(&body, 6 + 2);
        uint16_t version = read16(&body);
        skip(&body, 6);
        track->channels = read16(&body);
        skip(&body, 6);
        track->sample_rate = read32(&body) >> 16;
        if (version == 1)
            skip(&body, 16);
        else if (version == 2)
            skip(&body, 36);
    }
    if (body.failed)
        return fail(demuxer, "short sample entry");
    Box child;
    int found = 0;
    switch (format) {
    case FOURCC('a', 'v', 'c', '1'):
    case FOURCC('a', 'v', 'c', '3'):
        while (next_box(&body, &child)) {
            if (child.type == FOURCC('a', 'v', 'c', 'C')) {
                media_codec_avc_string(track->codec, sizeof track->codec, format == FOURCC('a', 'v', 'c', '3') ? "avc3" : "avc1",
                                       child.payload.at, left(&child.payload));
                track->extra = keep_extra(demuxer, child.payload.at, left(&child.payload), &track->extra_length);
                found = 1;
            }
        }
        break;
    case FOURCC('h', 'v', 'c', '1'):
    case FOURCC('h', 'e', 'v', '1'):
        while (next_box(&body, &child)) {
            if (child.type == FOURCC('h', 'v', 'c', 'C')) {
                media_codec_hevc_string(track->codec, sizeof track->codec, format == FOURCC('h', 'e', 'v', '1') ? "hev1" : "hvc1",
                                        child.payload.at, left(&child.payload));
                track->extra = keep_extra(demuxer, child.payload.at, left(&child.payload), &track->extra_length);
                found = 1;
            }
        }
        break;
    case FOURCC('a', 'v', '0', '1'):
        while (next_box(&body, &child)) {
            if (child.type == FOURCC('a', 'v', '1', 'C')) {
                media_codec_av1_string(track->codec, sizeof track->codec, child.payload.at, left(&child.payload));
                track->extra = keep_extra(demuxer, child.payload.at, left(&child.payload), &track->extra_length);
                found = 1;
            }
        }
        break;
    case FOURCC('v', 'p', '0', '9'):
        while (next_box(&body, &child)) {
            if (child.type == FOURCC('v', 'p', 'c', 'C')) {
                codec_vp9(track, &child.payload);
                track->extra = keep_extra(demuxer, child.payload.at, left(&child.payload), &track->extra_length);
                found = 1;
            }
        }
        break;
    case FOURCC('v', 'p', '0', '8'):
        snprintf(track->codec, sizeof track->codec, "vp8");
        found = 1;
        break;
    case FOURCC('m', 'p', '4', 'a'):
        while (next_box(&body, &child)) {
            if (child.type == FOURCC('e', 's', 'd', 's')) {
                if (codec_esds(demuxer, track, child.payload) < 0)
                    return -1;
                found = 1;
            }
        }
        break;
    case FOURCC('O', 'p', 'u', 's'):
        while (next_box(&body, &child)) {
            if (child.type == FOURCC('d', 'O', 'p', 's')) {
                codec_opus(demuxer, track, child.payload);
                snprintf(track->codec, sizeof track->codec, "opus");
                found = 1;
            }
        }
        break;
    case FOURCC('f', 'L', 'a', 'C'):
        snprintf(track->codec, sizeof track->codec, "flac");
        found = 1;
        break;
    default:
        break;
    }
    if (!found) {
        char name[5] = {(char)(format >> 24), (char)(format >> 16), (char)(format >> 8), (char)format, 0};
        for (int index = 0; index < 4; index++)
            if (name[index] < 0x20 || name[index] > 0x7E)
                name[index] = '?';
        // An unknown codec still makes a track: canPlayType-style checks refuse it later by name.
        snprintf(track->codec, sizeof track->codec, "%s", name);
    }
    return 0;
}

static int read_stbl(MediaDemuxer *demuxer, MediaTrackConfig *track, Reader stbl, TrackTables *tables)
{
    Box box;
    while (next_box(&stbl, &box)) {
        switch (box.type) {
        case FOURCC('s', 't', 's', 'd'):
            if (read_sample_entry(demuxer, track, box.payload) < 0)
                return -1;
            break;
        case FOURCC('s', 't', 't', 's'):
            tables->stts = box.payload;
            tables->have_stts = 1;
            break;
        case FOURCC('c', 't', 't', 's'):
            tables->ctts = box.payload;
            tables->have_ctts = 1;
            break;
        case FOURCC('s', 't', 's', 'c'):
            tables->stsc = box.payload;
            tables->have_stsc = 1;
            break;
        case FOURCC('s', 't', 's', 'z'):
            tables->stsz = box.payload;
            tables->have_stsz = 1;
            break;
        case FOURCC('s', 't', 'z', '2'):
            tables->stsz = box.payload;
            tables->have_stsz = 1;
            tables->compact_sizes = 1;
            break;
        case FOURCC('s', 't', 'c', 'o'):
            tables->chunk_offsets = box.payload;
            break;
        case FOURCC('c', 'o', '6', '4'):
            tables->chunk_offsets = box.payload;
            tables->large_offsets = 1;
            break;
        case FOURCC('s', 't', 's', 's'):
            tables->stss = box.payload;
            tables->have_stss = 1;
            break;
        default:
            break;
        }
    }
    if (stbl.failed)
        return fail(demuxer, "stbl box overruns its parent");
    return 0;
}

// The edit list as one shift: an empty edit delays the start, the first media edit names
// the media time shown at that start. Lists with more segments are read as their first
// two (players do the same for what real files carry: B-frame and AAC-priming offsets).
static int64_t edit_shift(Reader elst, uint32_t movie_timescale, uint32_t media_timescale)
{
    uint8_t version = read8(&elst);
    read24(&elst);
    uint32_t count = read32(&elst);
    int64_t delay_ticks = 0;
    for (uint32_t index = 0; index < count && index < 4 && !elst.failed; index++) {
        uint64_t duration = version == 1 ? read64(&elst) : read32(&elst);
        int64_t media_time = version == 1 ? (int64_t)read64(&elst) : (int64_t)(int32_t)read32(&elst);
        read32(&elst);  // media rate
        if (elst.failed)
            break;
        if (media_time == -1) {
            // An empty edit: the track starts later by its duration (movie timescale).
            if (movie_timescale > 0 && duration < (1ull << 40))
                delay_ticks += (int64_t)(duration * media_timescale / movie_timescale);
            continue;
        }
        return media_time - delay_ticks;
    }
    return -delay_ticks;
}

typedef struct Emitter {
    MediaDemuxer *demuxer;
    const MediaDemuxSink *sink;
    const uint8_t *bytes;
    size_t length;
    uint64_t base;
} Emitter;

static int emit(Emitter *emitter, MediaFrame *frame)
{
    frame->data = NULL;
    if (frame->offset >= emitter->base && frame->offset - emitter->base <= emitter->length &&
        frame->length <= emitter->length - (frame->offset - emitter->base))
        frame->data = emitter->bytes + (frame->offset - emitter->base);
    emitter->demuxer->frames_out++;
    if (emitter->sink && emitter->sink->frame) {
        int stopped = emitter->sink->frame(emitter->sink->context, frame);
        if (stopped)
            return fail(emitter->demuxer, "stopped by its reader");
    }
    return 0;
}

// Every sample of a progressive file's track, from its tables, in decode order.
static int emit_sample_tables(Emitter *emitter, uint32_t track_index, TrackTables *tables)
{
    MediaDemuxer *demuxer = emitter->demuxer;
    Mp4Track *state = &demuxer->mp4[track_index];
    if (!tables->have_stsz || !tables->have_stsc || !tables->have_stts)
        return fail(demuxer, "a track without sample tables");
    Reader sizes = tables->stsz;
    read32(&sizes);
    uint32_t uniform_size = 0;
    uint32_t field_bits = 32;
    if (tables->compact_sizes) {
        read24(&sizes);
        field_bits = read8(&sizes);
        if (field_bits != 4 && field_bits != 8 && field_bits != 16)
            return fail(demuxer, "stz2 field size");
    } else {
        uniform_size = read32(&sizes);
    }
    uint32_t sample_count = read32(&sizes);
    if (sample_count > MEDIA_MAXIMUM_SAMPLES)
        return fail(demuxer, "too many samples");
    Reader times = tables->stts;
    read32(&times);
    uint32_t time_entries = read32(&times);
    uint32_t time_left = 0;
    uint32_t delta = 0;
    Reader offsets_table = tables->ctts;
    uint32_t offset_entries = 0;
    uint32_t offset_left = 0;
    int32_t composition = 0;
    if (tables->have_ctts) {
        read32(&offsets_table);
        offset_entries = read32(&offsets_table);
    }
    Reader chunks = tables->stsc;
    read32(&chunks);
    uint32_t chunk_entries = read32(&chunks);
    Reader chunk_offsets = tables->chunk_offsets;
    read32(&chunk_offsets);
    uint32_t chunk_count = read32(&chunk_offsets);
    Reader syncs = tables->stss;
    uint32_t sync_entries = 0;
    uint32_t next_sync = 0;
    if (tables->have_stss) {
        read32(&syncs);
        sync_entries = read32(&syncs);
        if (sync_entries > 0) {
            next_sync = read32(&syncs);
            sync_entries--;
        }
    }
    // stsc runs: [first_chunk, next run's first_chunk) hold samples_per_chunk each.
    uint32_t run_first = read32(&chunks);
    uint32_t run_samples = read32(&chunks);
    read32(&chunks);
    chunk_entries = chunk_entries > 0 ? chunk_entries - 1 : 0;
    uint32_t next_run_first = UINT32_MAX;
    if (chunk_entries > 0) {
        Reader peek = chunks;
        next_run_first = read32(&peek);
    }
    if (run_first != 1)
        return fail(demuxer, "stsc does not start at chunk 1");
    int64_t decode_time = 0;
    uint32_t sample = 0;
    uint32_t sample_bits = 0;  // stz2 4-bit fields come two to a byte
    for (uint32_t chunk = 1; chunk <= chunk_count && sample < sample_count; chunk++) {
        if (chunk == next_run_first) {
            run_first = read32(&chunks);
            run_samples = read32(&chunks);
            read32(&chunks);
            chunk_entries--;
            next_run_first = UINT32_MAX;
            if (chunk_entries > 0) {
                Reader peek = chunks;
                next_run_first = read32(&peek);
                if (next_run_first <= run_first)
                    return fail(demuxer, "stsc runs out of order");
            }
        }
        uint64_t offset = tables->large_offsets ? read64(&chunk_offsets) : read32(&chunk_offsets);
        if (chunk_offsets.failed || chunks.failed)
            return fail(demuxer, "short chunk tables");
        for (uint32_t in_chunk = 0; in_chunk < run_samples && sample < sample_count; in_chunk++) {
            uint32_t size = uniform_size;
            if (uniform_size == 0) {
                if (field_bits == 32) {
                    size = read32(&sizes);
                } else if (field_bits == 16) {
                    size = read16(&sizes);
                } else if (field_bits == 8) {
                    size = read8(&sizes);
                } else {
                    if (sample_bits == 0) {
                        size = sizes.at < sizes.end ? sizes.at[0] >> 4 : 0;
                        sample_bits = 4;
                    } else {
                        size = read8(&sizes) & 15;
                        sample_bits = 0;
                    }
                }
            }
            while (time_left == 0 && time_entries > 0) {
                time_left = read32(&times);
                delta = read32(&times);
                time_entries--;
            }
            if (time_left == 0 || times.failed || sizes.failed)
                return fail(demuxer, "sample tables disagree on the sample count");
            time_left--;
            if (tables->have_ctts) {
                while (offset_left == 0 && offset_entries > 0) {
                    offset_left = read32(&offsets_table);
                    composition = (int32_t)read32(&offsets_table);
                    offset_entries--;
                }
                if (offset_left > 0)
                    offset_left--;
                else
                    composition = 0;
            }
            int keyframe = 1;
            if (tables->have_stss) {
                keyframe = sample + 1 == next_sync;
                if (keyframe) {
                    next_sync = sync_entries > 0 ? read32(&syncs) : 0;
                    sync_entries = sync_entries > 0 ? sync_entries - 1 : 0;
                }
            }
            if (size > MEDIA_MAXIMUM_FRAME_BYTES)
                return fail(demuxer, "a sample over 16 MB");
            MediaFrame frame;
            frame.track = track_index;
            frame.keyframe = (uint8_t)(demuxer->tracks[track_index].kind == MEDIA_TRACK_AUDIO ? 1 : keyframe);
            frame.dts_us = ticks_to_us(decode_time - state->edit_shift, state->timescale);
            frame.pts_us = ticks_to_us(decode_time + composition - state->edit_shift, state->timescale);
            // Converted end minus converted start, so a frame ends exactly where the next begins.
            frame.duration_us = ticks_to_us(decode_time + composition - state->edit_shift + delta, state->timescale) - frame.pts_us;
            frame.offset = offset;
            frame.length = size;
            if (emit(emitter, &frame) < 0)
                return -1;
            offset += size;
            decode_time += delta;
            sample++;
        }
    }
    if (sample < sample_count)
        return fail(demuxer, "fewer chunks than samples");
    return 0;
}

static int sample_tables_empty(const TrackTables *tables)
{
    if (!tables->have_stsz)
        return 1;
    Reader sizes = tables->stsz;
    skip(&sizes, 8);
    return read32(&sizes) == 0;
}

static int read_moov(Emitter *emitter, Reader moov)
{
    MediaDemuxer *demuxer = emitter->demuxer;
    TrackTables tables[MEDIA_MAXIMUM_TRACKS];
    memset(tables, 0, sizeof tables);
    MediaTrackConfig tracks[MEDIA_MAXIMUM_TRACKS];
    Mp4Track states[MEDIA_MAXIMUM_TRACKS];
    uint32_t track_count = 0;
    int64_t movie_duration = -1;
    int64_t fragment_duration = -1;
    uint32_t movie_timescale = 0;
    // Codec configs are copied again for this moov (a second init segment replaces the first).
    demuxer->extra_used = 0;
    Reader elsts[MEDIA_MAXIMUM_TRACKS];
    int have_elst[MEDIA_MAXIMUM_TRACKS] = {0};
    uint32_t trex_ids[MEDIA_MAXIMUM_TRACKS];
    uint32_t trex_values[MEDIA_MAXIMUM_TRACKS][3];
    uint32_t trex_count = 0;
    Box box;
    while (next_box(&moov, &box)) {
        if (box.type == FOURCC('m', 'v', 'h', 'd')) {
            Reader body = box.payload;
            uint8_t version = read8(&body);
            read24(&body);
            skip(&body, version == 1 ? 16 : 8);
            movie_timescale = read32(&body);
            uint64_t duration = version == 1 ? read64(&body) : read32(&body);
            int unknown = version == 1 ? duration == UINT64_MAX : duration == UINT32_MAX;
            if (!body.failed && movie_timescale > 0 && duration > 0 && !unknown && duration < (1ull << 52))
                movie_duration = ticks_to_us((int64_t)duration, movie_timescale);
        } else if (box.type == FOURCC('m', 'v', 'e', 'x')) {
            Reader mvex = box.payload;
            Box inner;
            while (next_box(&mvex, &inner)) {
                Reader body = inner.payload;
                if (inner.type == FOURCC('t', 'r', 'e', 'x') && trex_count < MEDIA_MAXIMUM_TRACKS) {
                    read32(&body);
                    trex_ids[trex_count] = read32(&body);
                    read32(&body);  // sample description index
                    trex_values[trex_count][0] = read32(&body);
                    trex_values[trex_count][1] = read32(&body);
                    trex_values[trex_count][2] = read32(&body);
                    if (!body.failed)
                        trex_count++;
                } else if (inner.type == FOURCC('m', 'e', 'h', 'd')) {
                    uint8_t version = read8(&body);
                    read24(&body);
                    uint64_t duration = version == 1 ? read64(&body) : read32(&body);
                    if (!body.failed && duration > 0 && duration < (1ull << 52))
                        fragment_duration = (int64_t)duration;
                }
            }
        } else if (box.type == FOURCC('t', 'r', 'a', 'k')) {
            if (track_count == MEDIA_MAXIMUM_TRACKS)
                return fail(demuxer, "more than 16 tracks");
            MediaTrackConfig *track = &tracks[track_count];
            memset(track, 0, sizeof *track);
            have_elst[track_count] = 0;
            memset(&tables[track_count], 0, sizeof tables[track_count]);
            track->duration_us = -1;
            Mp4Track *state = &states[track_count];
            memset(state, 0, sizeof *state);
            TrackTables *table = &tables[track_count];
            Reader trak = box.payload;
            Box inner;
            Reader mdia = {0};
            int have_mdia = 0;
            while (next_box(&trak, &inner)) {
                if (inner.type == FOURCC('t', 'k', 'h', 'd')) {
                    Reader body = inner.payload;
                    uint8_t version = read8(&body);
                    read24(&body);
                    skip(&body, version == 1 ? 16 : 8);
                    track->id = read32(&body);
                } else if (inner.type == FOURCC('m', 'd', 'i', 'a')) {
                    mdia = inner.payload;
                    have_mdia = 1;
                } else if (inner.type == FOURCC('e', 'd', 't', 's')) {
                    Reader edts = inner.payload;
                    Box edit;
                    while (next_box(&edts, &edit))
                        if (edit.type == FOURCC('e', 'l', 's', 't')) {
                            elsts[track_count] = edit.payload;
                            have_elst[track_count] = 1;
                        }
                }
            }
            if (trak.failed || !have_mdia)
                return fail(demuxer, "trak without mdia");
            Box part;
            Reader minf = {0};
            int have_minf = 0;
            uint32_t handler = 0;
            int64_t media_duration = -1;
            while (next_box(&mdia, &part)) {
                Reader body = part.payload;
                if (part.type == FOURCC('m', 'd', 'h', 'd')) {
                    uint8_t version = read8(&body);
                    read24(&body);
                    skip(&body, version == 1 ? 16 : 8);
                    state->timescale = read32(&body);
                    uint64_t duration = version == 1 ? read64(&body) : read32(&body);
                    int unknown = version == 1 ? duration == UINT64_MAX : duration == UINT32_MAX;
                    if (!body.failed && duration > 0 && !unknown && duration < (1ull << 52))
                        media_duration = (int64_t)duration;
                } else if (part.type == FOURCC('h', 'd', 'l', 'r')) {
                    read32(&body);
                    read32(&body);
                    handler = read32(&body);
                } else if (part.type == FOURCC('m', 'i', 'n', 'f')) {
                    minf = body;
                    have_minf = 1;
                }
            }
            if (mdia.failed)
                return fail(demuxer, "mdia box overruns its parent");
            if (handler != FOURCC('v', 'i', 'd', 'e') && handler != FOURCC('s', 'o', 'u', 'n'))
                continue;  // text, hints, metadata: not ours to play
            if (state->timescale == 0)
                return fail(demuxer, "a track with timescale 0");
            if (!have_minf)
                return fail(demuxer, "mdia without minf");
            track->kind = handler == FOURCC('v', 'i', 'd', 'e') ? MEDIA_TRACK_VIDEO : MEDIA_TRACK_AUDIO;
            Box stbl;
            int have_stbl = 0;
            while (next_box(&minf, &stbl)) {
                if (stbl.type == FOURCC('s', 't', 'b', 'l')) {
                    if (read_stbl(demuxer, track, stbl.payload, table) < 0)
                        return -1;
                    have_stbl = 1;
                }
            }
            if (!have_stbl || !track->codec[0])
                return fail(demuxer, "a track without a sample description");
            if (media_duration >= 0)
                track->duration_us = ticks_to_us(media_duration, state->timescale);
            for (uint32_t other = 0; other < track_count; other++)
                if (tracks[other].id == track->id)
                    return fail(demuxer, "two tracks with one id");
            track_count++;
        }
    }
    if (moov.failed)
        return fail(demuxer, "a moov child overruns it");
    if (track_count == 0)
        return fail(demuxer, "no audio or video track");
    for (uint32_t index = 0; index < track_count; index++) {
        if (have_elst[index])
            states[index].edit_shift = edit_shift(elsts[index], movie_timescale, states[index].timescale);
        for (uint32_t trex = 0; trex < trex_count; trex++) {
            if (trex_ids[trex] == tracks[index].id) {
                states[index].trex_duration = trex_values[trex][0];
                states[index].trex_size = trex_values[trex][1];
                states[index].trex_flags = trex_values[trex][2];
                if (states[index].trex_duration > 0)
                    tracks[index].default_duration_us = ticks_to_us(states[index].trex_duration, states[index].timescale);
            }
        }
        if (demuxer->segments && !sample_tables_empty(&tables[index]))
            return fail(demuxer, "an initialization segment with samples");
    }
    memcpy(demuxer->tracks, tracks, sizeof tracks[0] * track_count);
    memcpy(demuxer->mp4, states, sizeof states[0] * track_count);
    demuxer->track_count = track_count;
    demuxer->mp4_timescale = movie_timescale;
    demuxer->duration_us = movie_duration;
    if (demuxer->duration_us < 0 && fragment_duration > 0 && movie_timescale > 0)
        demuxer->duration_us = ticks_to_us(fragment_duration, movie_timescale);
    demuxer->have_init = 1;
    if (emitter->sink && emitter->sink->tracks && emitter->sink->tracks(emitter->sink->context, demuxer))
        return fail(demuxer, "initialization segment refused");
    if (!demuxer->segments) {
        for (uint32_t index = 0; index < track_count; index++)
            if (!sample_tables_empty(&tables[index]) && emit_sample_tables(emitter, index, &tables[index]) < 0)
                return -1;
    }
    return 0;
}

// ---- moof -----------------------------------------------------------------------------------------

static int pending_push(MediaDemuxer *demuxer, const MediaFrame *frame)
{
    if (demuxer->pending_count == demuxer->pending_capacity) {
        if (demuxer->pending_capacity >= MEDIA_MAXIMUM_SAMPLES)
            return fail(demuxer, "a fragment with too many samples");
        uint32_t capacity = demuxer->pending_capacity ? demuxer->pending_capacity * 2 : 256;
        MediaFrame *grown = realloc(demuxer->pending, (size_t)capacity * sizeof *grown);
        if (!grown)
            return fail(demuxer, "out of memory");
        demuxer->pending = grown;
        demuxer->pending_capacity = capacity;
    }
    demuxer->pending[demuxer->pending_count++] = *frame;
    return 0;
}

static int read_moof(MediaDemuxer *demuxer, Reader moof, uint64_t moof_offset)
{
    demuxer->pending_count = 0;
    uint64_t previous_end = moof_offset;  // where a traf without a base continues
    int first_traf = 1;
    Box box;
    while (next_box(&moof, &box)) {
        if (box.type != FOURCC('t', 'r', 'a', 'f'))
            continue;
        Reader traf = box.payload;
        Box inner;
        int track_index = -1;
        uint32_t tfhd_flags = 0;
        uint64_t base = 0;
        uint32_t default_duration = 0;
        uint32_t default_size = 0;
        uint32_t default_flags = 0;
        int have_tfdt = 0;
        int64_t decode_time = 0;
        // tfhd and tfdt come before the truns; read them first wherever they are.
        Reader scan = traf;
        while (next_box(&scan, &inner)) {
            Reader body = inner.payload;
            if (inner.type == FOURCC('t', 'f', 'h', 'd')) {
                read8(&body);
                tfhd_flags = read24(&body);
                uint32_t id = read32(&body);
                for (uint32_t index = 0; index < demuxer->track_count; index++)
                    if (demuxer->tracks[index].id == id)
                        track_index = (int)index;
                if (track_index < 0)
                    return fail(demuxer, "a fragment for a track the init segment did not name");
                Mp4Track *state = &demuxer->mp4[track_index];
                default_duration = state->trex_duration;
                default_size = state->trex_size;
                default_flags = state->trex_flags;
                if (tfhd_flags & 0x1)
                    base = read64(&body);
                if (tfhd_flags & 0x2)
                    read32(&body);
                if (tfhd_flags & 0x8)
                    default_duration = read32(&body);
                if (tfhd_flags & 0x10)
                    default_size = read32(&body);
                if (tfhd_flags & 0x20)
                    default_flags = read32(&body);
                if (body.failed)
                    return fail(demuxer, "short tfhd");
            } else if (inner.type == FOURCC('t', 'f', 'd', 't')) {
                uint8_t version = read8(&body);
                read24(&body);
                uint64_t time = version == 1 ? read64(&body) : read32(&body);
                if (body.failed || time > (1ull << 62))
                    return fail(demuxer, "bad tfdt");
                decode_time = (int64_t)time;
                have_tfdt = 1;
            }
        }
        if (track_index < 0)
            return fail(demuxer, "traf without tfhd");
        Mp4Track *state = &demuxer->mp4[track_index];
        if (!have_tfdt)
            decode_time = state->next_decode;
        if (!(tfhd_flags & 0x1))
            base = (tfhd_flags & 0x20000) || first_traf ? moof_offset : previous_end;
        first_traf = 0;
        uint64_t data_at = base;
        while (next_box(&traf, &inner)) {
            if (inner.type != FOURCC('t', 'r', 'u', 'n'))
                continue;
            Reader body = inner.payload;
            uint8_t version = read8(&body);
            uint32_t flags = read24(&body);
            uint32_t count = read32(&body);
            if (count > MEDIA_MAXIMUM_SAMPLES)
                return fail(demuxer, "a trun with too many samples");
            if (flags & 0x1) {
                int32_t data_offset = (int32_t)read32(&body);
                if ((int64_t)base + data_offset < 0)
                    return fail(demuxer, "a trun pointing before the stream");
                data_at = (uint64_t)((int64_t)base + data_offset);
            }
            uint32_t first_flags = default_flags;
            int have_first_flags = (flags & 0x4) != 0;
            if (have_first_flags)
                first_flags = read32(&body);
            for (uint32_t sample = 0; sample < count; sample++) {
                uint32_t duration = flags & 0x100 ? read32(&body) : default_duration;
                uint32_t size = flags & 0x200 ? read32(&body) : default_size;
                uint32_t sample_flags = flags & 0x400 ? read32(&body) : (sample == 0 && have_first_flags ? first_flags : default_flags);
                int64_t composition = 0;
                if (flags & 0x800)
                    composition = version == 0 ? (int64_t)read32(&body) : (int64_t)(int32_t)read32(&body);
                // Version 0 offsets are unsigned by the standard, but writers put negative
                // values there too; read as signed when the top bit says so, as players do.
                if (version == 0 && composition >= 0x80000000ll)
                    composition -= 0x100000000ll;
                if (body.failed)
                    return fail(demuxer, "short trun");
                if (size > MEDIA_MAXIMUM_FRAME_BYTES)
                    return fail(demuxer, "a sample over 16 MB");
                MediaFrame frame;
                frame.track = (uint32_t)track_index;
                frame.keyframe = (uint8_t)(demuxer->tracks[track_index].kind == MEDIA_TRACK_AUDIO || !(sample_flags & 0x10000));
                frame.dts_us = ticks_to_us(decode_time - state->edit_shift, state->timescale);
                frame.pts_us = ticks_to_us(decode_time + composition - state->edit_shift, state->timescale);
                frame.duration_us = ticks_to_us(decode_time + composition - state->edit_shift + duration, state->timescale) - frame.pts_us;
                frame.offset = data_at;
                frame.length = size;
                frame.data = NULL;
                if (pending_push(demuxer, &frame) < 0)
                    return -1;
                data_at += size;
                decode_time += duration;
            }
        }
        if (traf.failed)
            return fail(demuxer, "a traf child overruns it");
        state->next_decode = decode_time;
        previous_end = data_at;
    }
    if (moof.failed)
        return fail(demuxer, "a moof child overruns it");
    demuxer->mp4_moof_pending = 1;
    return 0;
}

// Decode order across a fragment's tracks, ties by where the frame was read (stable): players
// process a media segment's frames by decode time, and MSE's sequence mode starts a coded frame
// group at the first frame processed, so a muxed segment's earliest track sets the offset.
static int by_decode_time(const void *left, const void *right)
{
    const MediaFrame *a = left;
    const MediaFrame *b = right;
    if (a->dts_us != b->dts_us)
        return a->dts_us < b->dts_us ? -1 : 1;
    // offset increases in read order within a fragment: it keeps equal times stable.
    return a->offset < b->offset ? -1 : a->offset > b->offset;
}

// The mdat after a moof: its frames go out, each with its bytes (which must lie inside it).
static int read_mdat(Emitter *emitter, uint64_t data_start, uint64_t data_end)
{
    MediaDemuxer *demuxer = emitter->demuxer;
    if (!demuxer->mp4_moof_pending)
        return 0;
    demuxer->mp4_moof_pending = 0;
    int tracks_seen = 0;
    for (uint32_t index = 1; index < demuxer->pending_count; index++)
        tracks_seen |= demuxer->pending[index].track != demuxer->pending[0].track;
    if (tracks_seen)
        qsort(demuxer->pending, demuxer->pending_count, sizeof *demuxer->pending, by_decode_time);
    for (uint32_t index = 0; index < demuxer->pending_count; index++) {
        MediaFrame frame = demuxer->pending[index];
        if (frame.offset < data_start || frame.offset > data_end || frame.length > data_end - frame.offset)
            return fail(demuxer, "a sample outside its mdat");
        if (emit(emitter, &frame) < 0)
            return -1;
    }
    demuxer->pending_count = 0;
    return 0;
}

long media_mp4_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                    const MediaDemuxSink *sink)
{
    Emitter emitter = {demuxer, sink, bytes, length, base_offset};
    size_t position = 0;
    while (length - position >= 8) {
        Reader header = reader(bytes + position, length - position);
        uint64_t size = read32(&header);
        uint32_t type = read32(&header);
        size_t header_length = 8;
        if (size == 1) {
            if (length - position < 16)
                break;
            size = read64(&header);
            header_length = 16;
        } else if (size == 0) {
            if (!end_of_input)
                break;  // "to the end of the stream": only known at its end
            size = length - position;
        }
        if (size < header_length)
            return fail(demuxer, "a box smaller than its header");
        if (size > MEDIA_MAXIMUM_BOX_BYTES)
            return fail(demuxer, "a box over 256 MB");
        if (size > length - position)
            break;  // wait for the rest of it
        Reader payload = reader(bytes + position + header_length, (size_t)size - header_length);
        uint64_t absolute = base_offset + position;
        int result = 0;
        switch (type) {
        case FOURCC('m', 'o', 'o', 'v'):
            result = read_moov(&emitter, payload);
            break;
        case FOURCC('m', 'o', 'o', 'f'):
            if (!demuxer->have_init)
                return fail(demuxer, "a media segment before the initialization segment");
            result = read_moof(demuxer, payload, absolute);
            break;
        case FOURCC('m', 'd', 'a', 't'):
            result = read_mdat(&emitter, absolute + header_length, absolute + size);
            break;
        case FOURCC('f', 't', 'y', 'p'):
        case FOURCC('s', 't', 'y', 'p'):
        case FOURCC('s', 'i', 'd', 'x'):
        case FOURCC('s', 's', 'i', 'x'):
        case FOURCC('f', 'r', 'e', 'e'):
        case FOURCC('s', 'k', 'i', 'p'):
        case FOURCC('e', 'm', 's', 'g'):
        case FOURCC('p', 'r', 'f', 't'):
        case FOURCC('u', 'u', 'i', 'd'):
        case FOURCC('m', 'e', 't', 'a'):
        case FOURCC('m', 'f', 'r', 'a'):
        case FOURCC('p', 'd', 'i', 'n'):
        case FOURCC('w', 'i', 'd', 'e'):
            break;
        default:
            // Unknown top-level boxes are skipped, as readers must for forward compatibility.
            break;
        }
        if (result < 0)
            return -1;
        position += (size_t)size;
    }
    if (end_of_input && position < length)
        return fail(demuxer, "the stream ends inside a box");
    return (long)position;
}

void media_mp4_reset(MediaDemuxer *demuxer)
{
    demuxer->pending_count = 0;
    demuxer->mp4_moof_pending = 0;
}
