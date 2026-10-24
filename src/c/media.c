// The platform-free half of the media core (#89): which demuxer reads a stream, codec strings,
// the MIME type rules, and the track buffers with the Media Source Extensions algorithms
// that fill and empty them. No JS and no platform calls here: media_player.c is the element.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "media.h"
#include "media_internal.h"

// ---- demuxers ---------------------------------------------------------------------------------

void media_demux_init(MediaDemuxer *demuxer, int format, int segments)
{
    memset(demuxer, 0, sizeof *demuxer);
    demuxer->format = format;
    demuxer->segments = segments;
    demuxer->duration_us = -1;
    demuxer->webm_timecode_scale = 1000000;
    demuxer->webm_duration = -1;
}

void media_demux_free(MediaDemuxer *demuxer)
{
    media_webm_free(demuxer);
    free(demuxer->extra);
    demuxer->extra = NULL;
    demuxer->extra_used = 0;
    free(demuxer->pending);
    demuxer->pending = NULL;
    demuxer->pending_count = 0;
    demuxer->pending_capacity = 0;
}

static long mp3_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                     const MediaDemuxSink *sink);

long media_demux_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                      const MediaDemuxSink *sink)
{
    long consumed;
    if (demuxer->format == MEDIA_FORMAT_MP3) {
        consumed = mp3_feed(demuxer, bytes, length, base_offset, end_of_input, sink);
    } else if (demuxer->format == MEDIA_FORMAT_MP4) {
        consumed = media_mp4_feed(demuxer, bytes, length, base_offset, end_of_input, sink);
    } else if (demuxer->format == MEDIA_FORMAT_WEBM) {
        consumed = media_webm_feed(demuxer, bytes, length, base_offset, end_of_input, sink);
    } else {
        snprintf(demuxer->error, sizeof demuxer->error, "no demuxer for this stream");
        return -1;
    }
    if (consumed > 0)
        demuxer->bytes_in += (uint64_t)consumed;
    return consumed;
}

void media_demux_reset(MediaDemuxer *demuxer)
{
    demuxer->mp3_tag_skipped = demuxer->mp3_tag_skipped && demuxer->have_init;
    media_mp4_reset(demuxer);
    media_webm_reset(demuxer);
}

static int mp3_header(const uint8_t *at, size_t length, uint32_t *frame_bytes, uint32_t *rate, uint32_t *channels, uint32_t *samples);

int media_sniff(const uint8_t *bytes, size_t length)
{
    if (length >= 4 && bytes[0] == 0x1A && bytes[1] == 0x45 && bytes[2] == 0xDF && bytes[3] == 0xA3)
        return MEDIA_FORMAT_WEBM;
    if (length >= 10 && bytes[0] == 'I' && bytes[1] == 'D' && bytes[2] == '3')
        return MEDIA_FORMAT_MP3;
    uint32_t frame_bytes;
    uint32_t rate;
    uint32_t channels;
    uint32_t samples;
    // A frame header and the next one right where it says: two in a row is not chance.
    if (mp3_header(bytes, length, &frame_bytes, &rate, &channels, &samples) &&
        mp3_header(bytes + frame_bytes, length > frame_bytes ? length - frame_bytes : 0, &frame_bytes, &rate, &channels, &samples))
        return MEDIA_FORMAT_MP3;
    if (length >= 8) {
        static const char *const types[] = {"ftyp", "styp", "moov", "moof", "sidx", "free", "skip", "mdat", "wide", "pdin"};
        for (size_t index = 0; index < sizeof types / sizeof types[0]; index++)
            if (memcmp(bytes + 4, types[index], 4) == 0)
                return MEDIA_FORMAT_MP4;
    }
    return MEDIA_FORMAT_NONE;
}

// RFC 6716 3.1: the TOC's config picks the frame size, the code the frame count.
uint32_t media_opus_packet_samples(const uint8_t *packet, size_t length)
{
    if (length < 1)
        return 0;
    uint8_t toc = packet[0];
    uint32_t config = toc >> 3;
    static const uint32_t silk[4] = {480, 960, 1920, 2880};  // 10, 20, 40, 60 ms at 48 kHz
    static const uint32_t celt[4] = {120, 240, 480, 960};    // 2.5, 5, 10, 20 ms
    uint32_t frame;
    if (config < 12)
        frame = silk[config & 3];
    else if (config < 16)
        frame = (config & 1) ? 960 : 480;  // hybrid: 10 or 20 ms
    else
        frame = celt[config & 3];
    uint32_t count;
    switch (toc & 3) {
    case 0:
        count = 1;
        break;
    case 1:
    case 2:
        count = 2;
        break;
    default:
        if (length < 2)
            return 0;
        count = packet[1] & 0x3F;
        break;
    }
    uint32_t samples = frame * count;
    return samples > 5760 ? 0 : samples;  // 120 ms is the most a packet may hold
}

// ---- MP3: MPEG audio Layer III frames -------------------------------------------------------------
//
// No container: an optional ID3v2 tag, then frames, each with a 4-byte header that says its own
// length. The first frame may be a Xing/Info or VBRI header (LAME writes one): no audio, skipped.
// Timestamps are frame index x samples per frame; the encoder delay a LAME tag names is left to
// the decoder, as for Opus's pre-skip. A trailing ID3v1 or APE tag ends the frames.

// One Layer III frame header at `at`: its length, sample rate, channels and samples. 0 when not one.
static int mp3_header(const uint8_t *at, size_t length, uint32_t *frame_bytes, uint32_t *rate, uint32_t *channels, uint32_t *samples)
{
    if (length < 4 || at[0] != 0xFF || (at[1] & 0xE0) != 0xE0)
        return 0;
    uint32_t version = (at[1] >> 3) & 3;   // 0 MPEG-2.5, 2 MPEG-2, 3 MPEG-1
    uint32_t layer = (at[1] >> 1) & 3;     // 1 Layer III
    uint32_t bitrate_index = at[2] >> 4;
    uint32_t rate_index = (at[2] >> 2) & 3;
    if (version == 1 || layer != 1 || bitrate_index == 0 || bitrate_index == 15 || rate_index == 3)
        return 0;
    static const uint16_t bitrates_v1[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static const uint16_t bitrates_v2[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    static const uint32_t rates[3] = {44100, 48000, 32000};
    uint32_t bitrate = (version == 3 ? bitrates_v1 : bitrates_v2)[bitrate_index] * 1000u;
    uint32_t sample_rate = rates[rate_index] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    uint32_t padding = (at[2] >> 1) & 1;
    uint32_t per_frame = version == 3 ? 1152 : 576;
    *frame_bytes = per_frame / 8 * bitrate / sample_rate + padding;
    *rate = sample_rate;
    *channels = (at[3] >> 6) == 3 ? 1 : 2;
    *samples = per_frame;
    return *frame_bytes >= 4;
}

static int mp3_fail(MediaDemuxer *demuxer, const char *message)
{
    if (!demuxer->error[0])
        snprintf(demuxer->error, sizeof demuxer->error, "mp3: %s", message);
    return -1;
}

static long mp3_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                     const MediaDemuxSink *sink)
{
    size_t position = 0;
    if (!demuxer->mp3_tag_skipped) {
        if (length < 10 && !end_of_input)
            return 0;
        if (length >= 10 && bytes[0] == 'I' && bytes[1] == 'D' && bytes[2] == '3') {
            if ((bytes[6] | bytes[7] | bytes[8] | bytes[9]) & 0x80)
                return mp3_fail(demuxer, "ID3v2 size is not syncsafe");
            size_t tag = 10 + ((size_t)bytes[6] << 21 | (size_t)bytes[7] << 14 | (size_t)bytes[8] << 7 | bytes[9]) + ((bytes[5] & 0x10) ? 10 : 0);
            if (tag > length)
                return end_of_input ? mp3_fail(demuxer, "the stream ends inside its ID3v2 tag") : 0;
            position = tag;
        }
        demuxer->mp3_tag_skipped = 1;
    }
    size_t skipped = 0;
    while (position < length) {
        uint32_t frame_bytes;
        uint32_t rate;
        uint32_t channels;
        uint32_t samples;
        if (length - position < 4)
            break;
        if (!mp3_header(bytes + position, length - position, &frame_bytes, &rate, &channels, &samples)) {
            if (length - position >= 3 && (memcmp(bytes + position, "TAG", 3) == 0 || memcmp(bytes + position, "APE", 3) == 0) && demuxer->have_init) {
                position = length;  // trailing tags: no more frames
                break;
            }
            // Junk between frames: resync byte by byte, but not forever.
            if (++skipped > 65536)
                return mp3_fail(demuxer, "no frame header in 64 KB");
            position++;
            continue;
        }
        if (frame_bytes > length - position)
            break;  // wait for the whole frame
        skipped = 0;
        const uint8_t *frame = bytes + position;
        if (!demuxer->have_init) {
            MediaTrackConfig *track = &demuxer->tracks[0];
            memset(track, 0, sizeof *track);
            track->id = 1;
            track->kind = MEDIA_TRACK_AUDIO;
            snprintf(track->codec, sizeof track->codec, "mp3");
            track->sample_rate = rate;
            track->channels = channels;
            track->duration_us = -1;
            track->default_duration_us = (int64_t)samples * 1000000 / rate;
            demuxer->track_count = 1;
            demuxer->have_init = 1;
            // The Xing/Info or VBRI header: frame count (duration), no audio.
            size_t side = (frame[1] & 0x08) ? (channels == 1 ? 17 : 32) : (channels == 1 ? 9 : 17);
            int xing = frame_bytes >= 4 + side + 12 && (memcmp(frame + 4 + side, "Xing", 4) == 0 || memcmp(frame + 4 + side, "Info", 4) == 0);
            int vbri = frame_bytes >= 4 + 32 + 18 && memcmp(frame + 36, "VBRI", 4) == 0;
            if (xing && (frame[4 + side + 7] & 1)) {
                const uint8_t *count = frame + 4 + side + 8;
                uint64_t frames = (uint64_t)count[0] << 24 | (uint64_t)count[1] << 16 | (uint64_t)count[2] << 8 | count[3];
                demuxer->duration_us = (int64_t)(frames * samples * 1000000 / rate);
            } else if (vbri) {
                const uint8_t *count = frame + 36 + 14;
                uint64_t frames = (uint64_t)count[0] << 24 | (uint64_t)count[1] << 16 | (uint64_t)count[2] << 8 | count[3];
                demuxer->duration_us = (int64_t)(frames * samples * 1000000 / rate);
            }
            track->duration_us = demuxer->duration_us;
            if (sink && sink->tracks && sink->tracks(sink->context, demuxer))
                return mp3_fail(demuxer, "initialization refused");
            if (xing || vbri) {
                position += frame_bytes;
                continue;
            }
        }
        const MediaTrackConfig *track = &demuxer->tracks[0];
        MediaFrame out;
        out.track = 0;
        out.keyframe = 1;
        out.pts_us = (int64_t)(demuxer->mp3_frames * samples * 1000000 / track->sample_rate);
        out.dts_us = out.pts_us;
        out.duration_us = (int64_t)((demuxer->mp3_frames + 1) * samples * 1000000 / track->sample_rate) - out.pts_us;
        out.offset = base_offset + position;
        out.length = frame_bytes;
        out.data = frame;
        demuxer->mp3_frames++;
        demuxer->frames_out++;
        if (sink && sink->frame && sink->frame(sink->context, &out))
            return mp3_fail(demuxer, "stopped by its reader");
        position += frame_bytes;
    }
    if (end_of_input)
        return (long)length;  // a cut-off last frame is dropped, as decoders do
    return (long)position;
}

// ---- codec strings ------------------------------------------------------------------------------

void media_codec_avc_string(char *output, size_t capacity, const char *prefix, const uint8_t *avcc, size_t length)
{
    if (length < 4) {
        snprintf(output, capacity, "%s", prefix);
        return;
    }
    snprintf(output, capacity, "%s.%02x%02x%02x", prefix, avcc[1], avcc[2], avcc[3]);
}

// ISO 14496-15 E.3: <prefix>.<space><profile>.<compatibility, bits reversed>.<tier><level>.<constraint bytes>
void media_codec_hevc_string(char *output, size_t capacity, const char *prefix, const uint8_t *hvcc, size_t length)
{
    if (length < 13) {
        snprintf(output, capacity, "%s", prefix);
        return;
    }
    uint8_t first = hvcc[1];
    uint32_t compatibility = (uint32_t)hvcc[2] << 24 | (uint32_t)hvcc[3] << 16 | (uint32_t)hvcc[4] << 8 | hvcc[5];
    uint32_t reversed = 0;
    for (int bit = 0; bit < 32; bit++)
        if (compatibility & (1u << bit))
            reversed |= 1u << (31 - bit);
    static const char *const spaces[] = {"", "A", "B", "C"};
    int written = snprintf(output, capacity, "%s.%s%u.%X.%c%u", prefix, spaces[first >> 6], first & 31u, reversed, (first & 0x20) ? 'H' : 'L',
                           hvcc[12]);
    int last = 5;
    while (last >= 0 && hvcc[6 + last] == 0)
        last--;
    for (int index = 0; index <= last && written > 0 && (size_t)written + 4 < capacity; index++)
        written += snprintf(output + written, capacity - (size_t)written, ".%X", hvcc[6 + index]);
}

void media_codec_av1_string(char *output, size_t capacity, const uint8_t *av1c, size_t length)
{
    if (length < 3) {
        snprintf(output, capacity, "av01");
        return;
    }
    uint8_t first = av1c[1];
    uint8_t second = av1c[2];
    int bit_depth = (second & 0x40) ? ((second & 0x20) ? 12 : 10) : 8;
    snprintf(output, capacity, "av01.%u.%02u%c.%02d", first >> 5, first & 31u, (second & 0x80) ? 'H' : 'M', bit_depth);
}

int media_aac_object_type(const uint8_t *config, size_t length)
{
    if (length < 1)
        return 0;
    int type = config[0] >> 3;
    if (type == 31) {
        if (length < 2)
            return 0;
        type = 32 + ((config[0] & 7) << 3 | config[1] >> 5);
    }
    return type;
}

// ---- MIME types ---------------------------------------------------------------------------------

static int digits(const char *text, size_t length, size_t count)
{
    if (length != count)
        return 0;
    for (size_t index = 0; index < length; index++)
        if (!isdigit((unsigned char)text[index]))
            return 0;
    return 1;
}

static int hex_digits(const char *text, size_t length, size_t minimum, size_t maximum)
{
    if (length < minimum || length > maximum)
        return 0;
    for (size_t index = 0; index < length; index++)
        if (!isxdigit((unsigned char)text[index]))
            return 0;
    return 1;
}

// Splits text at '.' into at most capacity parts; returns the part count.
static size_t split_dots(const char *text, size_t length, const char **parts, size_t *lengths, size_t capacity)
{
    size_t count = 0;
    size_t start = 0;
    for (size_t index = 0; index <= length; index++) {
        if (index == length || text[index] == '.') {
            if (count == capacity)
                return capacity + 1;
            parts[count] = text + start;
            lengths[count] = index - start;
            count++;
            start = index + 1;
        }
    }
    return count;
}

static int same(const char *text, size_t length, const char *word)
{
    return strlen(word) == length && memcmp(text, word, length) == 0;
}

int media_codec_valid(const char *codec, size_t length)
{
    const char *parts[12];
    size_t lengths[12];
    size_t count = split_dots(codec, length, parts, lengths, 11);
    if (count == 0 || count > 11)
        return 0;
    const char *name = parts[0];
    size_t name_length = lengths[0];
    if (same(name, name_length, "avc1") || same(name, name_length, "avc3"))
        return count == 2 && hex_digits(parts[1], lengths[1], 6, 6);
    if (same(name, name_length, "hvc1") || same(name, name_length, "hev1")) {
        if (count < 5)
            return 0;
        const char *profile = parts[1];
        size_t profile_length = lengths[1];
        if (profile_length > 0 && (profile[0] == 'A' || profile[0] == 'B' || profile[0] == 'C')) {
            profile++;
            profile_length--;
        }
        if (profile_length == 0 || profile_length > 2 || !digits(profile, profile_length, profile_length))
            return 0;
        if (!hex_digits(parts[2], lengths[2], 1, 8))
            return 0;
        if (lengths[3] < 2 || (parts[3][0] != 'L' && parts[3][0] != 'H') || !digits(parts[3] + 1, lengths[3] - 1, lengths[3] - 1))
            return 0;
        for (size_t index = 4; index < count; index++)
            if (!hex_digits(parts[index], lengths[index], 1, 2))
                return 0;
        return count <= 10;
    }
    if (same(name, name_length, "av01")) {
        if (count < 4)
            return 0;
        if (!digits(parts[1], lengths[1], 1) || parts[1][0] > '2')
            return 0;
        if (lengths[2] != 3 || !digits(parts[2], 2, 2) || (parts[2][2] != 'M' && parts[2][2] != 'H'))
            return 0;
        if (!same(parts[3], lengths[3], "08") && !same(parts[3], lengths[3], "10") && !same(parts[3], lengths[3], "12"))
            return 0;
        for (size_t index = 4; index < count; index++)
            if (lengths[index] == 0 || lengths[index] > 3 || !digits(parts[index], lengths[index], lengths[index]))
                return 0;
        return 1;
    }
    if (same(name, name_length, "vp8") || same(name, name_length, "vp9"))
        return count == 1 || (count == 2 && same(parts[1], lengths[1], "0"));
    if (same(name, name_length, "vp08") || same(name, name_length, "vp09")) {
        if (count != 4 && count != 9)
            return 0;
        for (size_t index = 1; index < count; index++)
            if (!digits(parts[index], lengths[index], 2))
                return 0;
        int depth = (parts[3][0] - '0') * 10 + (parts[3][1] - '0');
        return depth == 8 || depth == 10 || depth == 12;
    }
    if (same(name, name_length, "mp4a")) {
        if (count == 2)
            return same(parts[1], lengths[1], "67") || same(parts[1], lengths[1], "69") || same(parts[1], lengths[1], "6B") ||
                   same(parts[1], lengths[1], "6b");
        if (count == 3 && same(parts[1], lengths[1], "40") && lengths[2] >= 1 && lengths[2] <= 2 && digits(parts[2], lengths[2], lengths[2]))
            return 1;
        return 0;
    }
    if (count == 1 && (same(name, name_length, "opus") || same(name, name_length, "vorbis") || same(name, name_length, "flac") ||
                       same(name, name_length, "mp3")))
        return 1;
    return 0;
}

static int codec_is_video(const char *codec)
{
    return strncmp(codec, "avc", 3) == 0 || strncmp(codec, "hvc1", 4) == 0 || strncmp(codec, "hev1", 4) == 0 || strncmp(codec, "av01", 4) == 0 ||
           strncmp(codec, "vp", 2) == 0;
}

static int codec_in_container(const char *codec, int format)
{
    if (format == MEDIA_FORMAT_MP3)
        return strcmp(codec, "mp3") == 0;
    if (format == MEDIA_FORMAT_WEBM)
        return strncmp(codec, "vp8", 3) == 0 || strncmp(codec, "vp9", 3) == 0 || strncmp(codec, "vp08", 4) == 0 ||
               strncmp(codec, "vp09", 4) == 0 || strncmp(codec, "av01", 4) == 0 || strcmp(codec, "opus") == 0 || strcmp(codec, "vorbis") == 0;
    // mp4: everything above but bare vp8/vp9 and vorbis.
    return strncmp(codec, "avc", 3) == 0 || strncmp(codec, "hvc1", 4) == 0 || strncmp(codec, "hev1", 4) == 0 || strncmp(codec, "av01", 4) == 0 ||
           strncmp(codec, "vp09", 4) == 0 || strncmp(codec, "mp4a", 4) == 0 || strcmp(codec, "opus") == 0 || strcmp(codec, "flac") == 0;
}

static const char *trim(const char *start, const char *end, const char **trimmed_end)
{
    while (start < end && (*start == ' ' || *start == '\t'))
        start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
        end--;
    *trimmed_end = end;
    return start;
}

int media_type_support(const char *type, size_t length, MediaCodecQuery query, void *context, int *format)
{
    if (format)
        *format = MEDIA_FORMAT_NONE;
    const char *end = type + length;
    const char *semicolon = memchr(type, ';', length);
    const char *essence_end;
    const char *essence = trim(type, semicolon ? semicolon : end, &essence_end);
    size_t essence_length = (size_t)(essence_end - essence);
    char lowered[32];
    if (essence_length == 0 || essence_length >= sizeof lowered)
        return MEDIA_SUPPORT_NO;
    for (size_t index = 0; index < essence_length; index++)
        lowered[index] = (char)tolower((unsigned char)essence[index]);
    lowered[essence_length] = 0;
    int container;
    int audio_only;
    if (strcmp(lowered, "video/mp4") == 0) {
        container = MEDIA_FORMAT_MP4;
        audio_only = 0;
    } else if (strcmp(lowered, "audio/mp4") == 0) {
        container = MEDIA_FORMAT_MP4;
        audio_only = 1;
    } else if (strcmp(lowered, "video/webm") == 0) {
        container = MEDIA_FORMAT_WEBM;
        audio_only = 0;
    } else if (strcmp(lowered, "audio/webm") == 0) {
        container = MEDIA_FORMAT_WEBM;
        audio_only = 1;
    } else if (strcmp(lowered, "audio/mpeg") == 0 || strcmp(lowered, "audio/mp3") == 0) {
        container = MEDIA_FORMAT_MP3;
        audio_only = 1;
    } else {
        return MEDIA_SUPPORT_NO;
    }
    if (format)
        *format = container;
    // Parameters: name=value or name="value"; only codecs matters.
    const char *codecs = NULL;
    const char *codecs_end = NULL;
    const char *at = semicolon;
    while (at && at < end) {
        at++;
        const char *next = at;
        int quoted = 0;
        while (next < end && (quoted || *next != ';')) {
            if (*next == '"')
                quoted = !quoted;
            next++;
        }
        const char *parameter_end;
        const char *parameter = trim(at, next, &parameter_end);
        const char *equals = memchr(parameter, '=', (size_t)(parameter_end - parameter));
        if (equals) {
            const char *name_end;
            const char *name = trim(parameter, equals, &name_end);
            if (name_end - name == 6 && strncasecmp(name, "codecs", 6) == 0) {
                const char *value_end;
                const char *value = trim(equals + 1, parameter_end, &value_end);
                if (value_end - value >= 2 && value[0] == '"' && value_end[-1] == '"') {
                    value++;
                    value_end--;
                } else if (value < value_end && (value[0] == '"' || value_end[-1] == '"')) {
                    return MEDIA_SUPPORT_NO;  // an unbalanced quote
                }
                // An empty list names no codec: "maybe", as with no parameter (HTML canPlayType).
                if (value < value_end) {
                    codecs = value;
                    codecs_end = value_end;
                }
            }
        }
        at = next < end ? next : NULL;
    }
    if (!codecs) {
        // No codecs named: "maybe" when the platform decodes anything this container carries.
        static const char *const probes_mp4[] = {"avc1.42e01e", "mp4a.40.2", "hvc1.1.6.L93.B0", "av01.0.04M.08", "vp09.00.10.08", "opus", "flac"};
        static const char *const probes_webm[] = {"vp8", "vp9", "vp09.00.10.08", "av01.0.04M.08", "opus", "vorbis"};
        static const char *const probes_mp3[] = {"mp3"};
        const char *const *probes = container == MEDIA_FORMAT_MP4 ? probes_mp4 : container == MEDIA_FORMAT_MP3 ? probes_mp3 : probes_webm;
        size_t probe_count = container == MEDIA_FORMAT_MP4 ? sizeof probes_mp4 / sizeof probes_mp4[0]
                             : container == MEDIA_FORMAT_MP3 ? 1
                                                             : sizeof probes_webm / sizeof probes_webm[0];
        for (size_t index = 0; index < probe_count; index++) {
            if (audio_only && codec_is_video(probes[index]))
                continue;
            if (query && query(context, probes[index]))
                return MEDIA_SUPPORT_MAYBE;
        }
        return MEDIA_SUPPORT_NO;
    }
    int named = 0;
    const char *item = codecs;
    while (item <= codecs_end) {
        const char *comma = memchr(item, ',', (size_t)(codecs_end - item));
        const char *item_end = comma ? comma : codecs_end;
        const char *codec_end;
        const char *codec = trim(item, item_end, &codec_end);
        size_t codec_length = (size_t)(codec_end - codec);
        char name[64];
        if (codec_length == 0 || codec_length >= sizeof name)
            return MEDIA_SUPPORT_NO;
        memcpy(name, codec, codec_length);
        name[codec_length] = 0;
        // mp4 sample entries spell these "Opus" and "fLaC", and pages copy that spelling.
        if (strcasecmp(name, "opus") == 0 || strcasecmp(name, "flac") == 0 || strcasecmp(name, "vorbis") == 0 || strcasecmp(name, "mp3") == 0)
            for (size_t index = 0; index < codec_length; index++)
                name[index] = (char)tolower((unsigned char)name[index]);
        if (!media_codec_valid(name, codec_length) || !codec_in_container(name, container))
            return MEDIA_SUPPORT_NO;
        if (audio_only && codec_is_video(name))
            return MEDIA_SUPPORT_NO;
        if (!query || !query(context, name))
            return MEDIA_SUPPORT_NO;
        named++;
        if (!comma)
            break;
        item = comma + 1;
    }
    return named > 0 ? MEDIA_SUPPORT_PROBABLY : MEDIA_SUPPORT_NO;
}

// ---- track buffers -------------------------------------------------------------------------------

static int copy_config(MediaTrackConfig *copy, const MediaTrackConfig *config)
{
    *copy = *config;
    copy->extra = NULL;
    copy->extra_length = 0;
    if (config->extra && config->extra_length > 0) {
        uint8_t *extra = malloc(config->extra_length);
        if (!extra)
            return -1;
        memcpy(extra, config->extra, config->extra_length);
        copy->extra = extra;
        copy->extra_length = config->extra_length;
    }
    return 0;
}

int track_buffer_use_config(TrackBuffer *track, const MediaTrackConfig *config)
{
    for (uint32_t index = 0; index < track->config_count; index++) {
        const MediaTrackConfig *known = &track->configs[index];
        if (strcmp(known->codec, config->codec) == 0 && known->extra_length == config->extra_length &&
            (config->extra_length == 0 || memcmp(known->extra, config->extra, config->extra_length) == 0) && known->width == config->width &&
            known->height == config->height && known->sample_rate == config->sample_rate && known->channels == config->channels) {
            track->current_config = (uint16_t)index;
            return 0;
        }
    }
    if (track->config_count == TRACK_BUFFER_MAXIMUM_CONFIGS)
        return -1;
    MediaTrackConfig *grown = realloc(track->configs, (size_t)(track->config_count + 1) * sizeof *grown);
    if (!grown)
        return -1;
    track->configs = grown;
    if (copy_config(&track->configs[track->config_count], config) < 0)
        return -1;
    track->current_config = (uint16_t)track->config_count;
    track->config_count++;
    return 0;
}

int track_buffer_init(TrackBuffer *track, const MediaTrackConfig *config, int borrowed)
{
    memset(track, 0, sizeof *track);
    track->borrowed = borrowed;
    track->need_random_access = 1;
    return track_buffer_use_config(track, config);
}

void track_buffer_free(TrackBuffer *track)
{
    for (uint32_t index = 0; index < track->config_count; index++)
        free((void *)track->configs[index].extra);
    free(track->configs);
    free(track->samples);
    free(track->staged);
    free(track->bytes);
    free(track->ranges);
    memset(track, 0, sizeof *track);
}

int track_buffer_stage(TrackBuffer *track, const MediaSample *sample, const uint8_t *data)
{
    if (track->staged_count == track->staged_capacity) {
        uint32_t capacity = track->staged_capacity ? track->staged_capacity * 2 : 64;
        MediaSample *grown = realloc(track->staged, (size_t)capacity * sizeof *grown);
        if (!grown)
            return -1;
        track->staged = grown;
        track->staged_capacity = capacity;
    }
    MediaSample copy = *sample;
    copy.removed = 0;
    copy.config = track->current_config;
    if (!track->borrowed) {
        if (track->bytes_length + sample->length > track->bytes_capacity) {
            size_t capacity = track->bytes_capacity ? track->bytes_capacity : 64 * 1024;
            while (capacity < track->bytes_length + sample->length)
                capacity *= 2;
            uint8_t *grown = realloc(track->bytes, capacity);
            if (!grown)
                return -1;
            track->bytes = grown;
            track->bytes_capacity = capacity;
        }
        if (sample->length)
            memcpy(track->bytes + track->bytes_length, data, sample->length);
        copy.offset = track->bytes_length;
        track->bytes_length += sample->length;
    }
    if (track->staged_count > 0 && copy.dts_us < track->staged_last_dts_us)
        track->staged_unsorted = 1;
    track->staged_last_dts_us = copy.dts_us;
    track->staged[track->staged_count++] = copy;
    int64_t reorder = copy.pts_us - copy.dts_us;
    if (reorder > track->reorder_us)
        track->reorder_us = reorder;
    if (copy.duration_us > track->largest_duration_us)
        track->largest_duration_us = copy.duration_us;
    track->ranges_valid = 0;
    return 0;
}

// The first of list[0, count) (in dts order) with dts at or after dts_us.
static uint32_t index_at_dts(const MediaSample *list, uint32_t count, int64_t dts_us)
{
    uint32_t low = 0;
    uint32_t high = count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (list[middle].dts_us < dts_us)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

uint32_t track_buffer_index_at_dts(const TrackBuffer *track, int64_t dts_us)
{
    return index_at_dts(track->samples, track->count, dts_us);
}

// Marks frames of list[from, count) with pts in [start, end) and their dependents (later
// non-keyframes up to the next keyframe). In a list in dts order (`committed`: the merged
// samples, or staged ones still in order) it stops past `end` once no dependents are being
// removed. Returns the number marked.
static uint32_t mark_in(TrackBuffer *track, MediaSample *list, uint32_t from, uint32_t count, int64_t start_us, int64_t end_us, int committed)
{
    uint32_t marked = 0;
    int removing_dependents = 0;
    for (uint32_t index = from; index < count; index++) {
        MediaSample *sample = &list[index];
        // pts >= dts, so once dts reaches end no later frame is in range.
        if (sample->dts_us >= end_us && !removing_dependents && committed)
            break;
        if (sample->removed)
            continue;
        int inside = sample->pts_us >= start_us && sample->pts_us < end_us;
        if (inside || (removing_dependents && !sample->keyframe)) {
            sample->removed = 1;
            marked++;
            removing_dependents = 1;
            if (!track->borrowed)
                track->dead_bytes += sample->length;
        } else if (sample->keyframe) {
            removing_dependents = 0;
        }
    }
    return marked;
}

uint32_t track_buffer_mark(TrackBuffer *track, int64_t start_us, int64_t end_us)
{
    if (end_us <= start_us)
        return 0;
    // A frame shown at start or later was decoded no earlier than start - reorder.
    int64_t earliest = start_us == INT64_MIN ? INT64_MIN : start_us - track->reorder_us;
    uint32_t from = earliest == INT64_MIN ? 0 : track_buffer_index_at_dts(track, earliest);
    uint32_t marked = mark_in(track, track->samples, from, track->count, start_us, end_us, 1);
    track->removed_count += marked;
    // Staged frames are almost always in dts order; then they are searched like the merged ones.
    // Walking them all for every frame made a 30 MB append quadratic: 90 000 frames, 6 s (#108).
    int sorted = !track->staged_unsorted;
    uint32_t staged_from = sorted && earliest != INT64_MIN ? index_at_dts(track->staged, track->staged_count, earliest) : 0;
    uint32_t staged = mark_in(track, track->staged, staged_from, track->staged_count, start_us, end_us, sorted);
    if (marked + staged > 0)
        track->ranges_valid = 0;
    return marked + staged;
}

int track_buffer_compact(TrackBuffer *track)
{
    if (track->borrowed || track->dead_bytes == 0)
        return 0;
    size_t live = track->bytes_length - track->dead_bytes;
    uint8_t *packed = malloc(live > 0 ? live : 1);
    if (!packed)
        return -1;
    size_t at = 0;
    for (uint32_t index = 0; index < track->count; index++) {
        MediaSample *sample = &track->samples[index];
        if (sample->removed)
            continue;
        memcpy(packed + at, track->bytes + sample->offset, sample->length);
        sample->offset = at;
        at += sample->length;
    }
    for (uint32_t index = 0; index < track->staged_count; index++) {
        MediaSample *sample = &track->staged[index];
        if (sample->removed)
            continue;
        memcpy(packed + at, track->bytes + sample->offset, sample->length);
        sample->offset = at;
        at += sample->length;
    }
    free(track->bytes);
    track->bytes = packed;
    track->bytes_length = at;
    track->bytes_capacity = live > 0 ? live : 1;
    track->dead_bytes = 0;
    return 0;
}

int track_buffer_merge(TrackBuffer *track)
{
    if (track->removed_count > 0) {
        uint32_t kept = 0;
        for (uint32_t index = 0; index < track->count; index++)
            if (!track->samples[index].removed)
                track->samples[kept++] = track->samples[index];
        track->count = kept;
        track->removed_count = 0;
        track->generation++;
        track->ranges_valid = 0;
    }
    uint32_t staged = 0;
    for (uint32_t index = 0; index < track->staged_count; index++)
        if (!track->staged[index].removed)
            track->staged[staged++] = track->staged[index];
    track->staged_count = 0;
    track->staged_unsorted = 0;
    if (staged > 0) {
        // Stable insertion sort by dts: an append's frames are almost always in order already.
        for (uint32_t index = 1; index < staged; index++) {
            MediaSample moving = track->staged[index];
            uint32_t at = index;
            while (at > 0 && track->staged[at - 1].dts_us > moving.dts_us) {
                track->staged[at] = track->staged[at - 1];
                at--;
            }
            track->staged[at] = moving;
        }
        if (track->count + staged > track->capacity) {
            uint32_t capacity = track->capacity ? track->capacity : 256;
            while (capacity < track->count + staged)
                capacity *= 2;
            MediaSample *grown = realloc(track->samples, (size_t)capacity * sizeof *grown);
            if (!grown)
                return -1;
            track->samples = grown;
            track->capacity = capacity;
        }
        if (track->count == 0 || track->staged[0].dts_us >= track->samples[track->count - 1].dts_us) {
            memcpy(track->samples + track->count, track->staged, (size_t)staged * sizeof *track->staged);
        } else {
            // From the back: the larger dts goes last; equal dts keep the older frame first.
            int64_t from = (int64_t)track->count - 1;
            int64_t take = (int64_t)staged - 1;
            int64_t to = (int64_t)(track->count + staged) - 1;
            while (take >= 0) {
                if (from >= 0 && track->samples[from].dts_us > track->staged[take].dts_us)
                    track->samples[to--] = track->samples[from--];
                else
                    track->samples[to--] = track->staged[take--];
            }
        }
        track->count += staged;
        track->generation++;
        track->ranges_valid = 0;
    }
    // Dead bytes are given back once they outweigh the live ones (a whole GOP re-appended, an
    // eviction): one copy then, instead of one per removal.
    if (!track->borrowed && track->dead_bytes > 0 && track->dead_bytes * 2 > track->bytes_length)
        track_buffer_compact(track);
    return 0;
}

static int compare_ranges(const void *left, const void *right)
{
    const MediaRange *a = left;
    const MediaRange *b = right;
    return a->start_us < b->start_us ? -1 : a->start_us > b->start_us ? 1 : 0;
}

const MediaRange *track_buffer_ranges(TrackBuffer *track, uint32_t *count)
{
    if (track->ranges_valid) {
        *count = track->range_count;
        return track->ranges;
    }
    track->range_count = 0;
    if (track->count > track->range_capacity) {
        MediaRange *grown = realloc(track->ranges, (size_t)track->count * sizeof *grown);
        if (!grown) {
            *count = 0;
            return NULL;
        }
        track->ranges = grown;
        track->range_capacity = track->count;
    }
    uint32_t used = 0;
    for (uint32_t index = 0; index < track->count; index++) {
        const MediaSample *sample = &track->samples[index];
        if (sample->removed)
            continue;
        track->ranges[used].start_us = sample->pts_us;
        track->ranges[used].end_us = sample->pts_us + (sample->duration_us > 0 ? sample->duration_us : 1);
        used++;
    }
    if (used > 1)
        qsort(track->ranges, used, sizeof *track->ranges, compare_ranges);
    // A gap no longer than a frame is not a gap a player could wait on.
    int64_t tolerance = track->largest_duration_us;
    uint32_t merged = 0;
    for (uint32_t index = 0; index < used; index++) {
        MediaRange range = track->ranges[index];
        if (merged > 0 && range.start_us <= track->ranges[merged - 1].end_us + tolerance) {
            if (range.end_us > track->ranges[merged - 1].end_us)
                track->ranges[merged - 1].end_us = range.end_us;
        } else {
            track->ranges[merged++] = range;
        }
    }
    track->range_count = merged;
    track->ranges_valid = 1;
    *count = merged;
    return track->ranges;
}

uint32_t track_buffer_seek_index(const TrackBuffer *track, int64_t time_us)
{
    // The frame shown at time_us: the latest pts <= time_us whose interval reaches it (B-frames
    // make pts unordered in decode order, so look around the dts position).
    if (track->count == 0)
        return UINT32_MAX;
    uint32_t around = track_buffer_index_at_dts(track, time_us);
    uint32_t best = UINT32_MAX;
    int64_t best_pts = INT64_MIN;
    uint32_t first = around;
    while (first > 0 && track->samples[first - 1].dts_us >= time_us - track->reorder_us - track->largest_duration_us)
        first--;
    for (uint32_t index = first; index < track->count && track->samples[index].dts_us <= time_us; index++) {
        const MediaSample *sample = &track->samples[index];
        if (sample->pts_us <= time_us && sample->pts_us > best_pts) {
            best_pts = sample->pts_us;
            best = index;
        }
    }
    if (best != UINT32_MAX && time_us >= track->samples[best].pts_us + track->samples[best].duration_us + track->largest_duration_us)
        best = UINT32_MAX;  // in a gap after that frame
    if (best == UINT32_MAX) {
        // Before a range: its first keyframe, when it starts within a second (the start of a
        // stream with B-frames, a seek into a small gap).
        for (uint32_t index = around; index < track->count; index++) {
            const MediaSample *sample = &track->samples[index];
            if (sample->dts_us > time_us + 1000000)
                break;
            if (sample->keyframe && sample->pts_us >= time_us && sample->pts_us - time_us <= 1000000)
                return index;
        }
        return UINT32_MAX;
    }
    while (best > 0 && !track->samples[best].keyframe)
        best--;
    return track->samples[best].keyframe ? best : UINT32_MAX;
}

const uint8_t *track_buffer_data(const TrackBuffer *track, const MediaSample *sample, const uint8_t *file, size_t file_length)
{
    if (!track->borrowed)
        return track->bytes + sample->offset;
    if (!file || sample->offset > file_length || sample->length > file_length - sample->offset)
        return NULL;
    return file + sample->offset;
}

size_t track_buffer_bytes(const TrackBuffer *track)
{
    return track->borrowed ? 0 : track->bytes_length;
}

uint32_t media_ranges_intersect(const MediaRange *a, uint32_t a_count, const MediaRange *b, uint32_t b_count, MediaRange *output,
                                uint32_t capacity)
{
    uint32_t count = 0;
    uint32_t left = 0;
    uint32_t right = 0;
    while (left < a_count && right < b_count) {
        int64_t start = a[left].start_us > b[right].start_us ? a[left].start_us : b[right].start_us;
        int64_t end = a[left].end_us < b[right].end_us ? a[left].end_us : b[right].end_us;
        if (start < end) {
            if (count < capacity) {
                output[count].start_us = start;
                output[count].end_us = end;
            }
            count++;
        }
        if (a[left].end_us < b[right].end_us)
            left++;
        else
            right++;
    }
    return count;
}

// ---- SourceBuffer ------------------------------------------------------------------------------------

void media_source_buffer_init(MediaSourceBuffer *buffer, int format, MediaCodecQuery query, void *query_context)
{
    memset(buffer, 0, sizeof *buffer);
    buffer->format = format;
    media_demux_init(&buffer->demuxer, format, 1);
    buffer->append_window_end_us = MEDIA_TIME_INFINITE;
    buffer->cap_bytes = MEDIA_SOURCE_VIDEO_CAP;
    buffer->query = query;
    buffer->query_context = query_context;
}

void media_source_buffer_free(MediaSourceBuffer *buffer)
{
    media_demux_free(&buffer->demuxer);
    for (uint32_t index = 0; index < buffer->track_count; index++)
        track_buffer_free(&buffer->tracks[index]);
    free(buffer->input);
    buffer->input = NULL;
    buffer->track_count = 0;
}

void media_source_buffer_set_mode(MediaSourceBuffer *buffer, int mode)
{
    if (mode == MEDIA_APPEND_SEQUENCE && buffer->mode != MEDIA_APPEND_SEQUENCE) {
        buffer->group_start_us = buffer->group_end_us;
        buffer->have_group_start = 1;
    }
    buffer->mode = mode;
}

static int source_error(MediaSourceBuffer *buffer, const char *message)
{
    if (!buffer->error[0])
        snprintf(buffer->error, sizeof buffer->error, "%s", message);
    return 1;
}

// MSE "initialization segment received".
static int on_init_segment(void *context, const MediaDemuxer *demuxer)
{
    MediaSourceBuffer *buffer = context;
    MediaAppendResult *result = buffer->result;
    for (uint32_t index = 0; index < demuxer->track_count; index++) {
        const char *codec = demuxer->tracks[index].codec;
        if (!media_codec_valid(codec, strlen(codec)) || !buffer->query || !buffer->query(buffer->query_context, codec)) {
            char message[160];
            snprintf(message, sizeof message, "no decoder here for %s", codec);
            return source_error(buffer, message);
        }
    }
    if (!buffer->first_init_received) {
        int has_video = 0;
        for (uint32_t index = 0; index < demuxer->track_count; index++) {
            if (track_buffer_init(&buffer->tracks[index], &demuxer->tracks[index], 0) < 0) {
                for (uint32_t made = 0; made <= index; made++)
                    track_buffer_free(&buffer->tracks[made]);
                return source_error(buffer, "out of memory");
            }
            has_video |= demuxer->tracks[index].kind == MEDIA_TRACK_VIDEO;
        }
        buffer->track_count = demuxer->track_count;
        buffer->cap_bytes = has_video ? MEDIA_SOURCE_VIDEO_CAP : MEDIA_SOURCE_AUDIO_CAP;
        buffer->first_init_received = 1;
        if (result)
            result->first_init = 1;
    } else {
        // Later init segments must describe the same tracks (an adaptive switch changes the
        // codec configuration, not the track set).
        if (demuxer->track_count != buffer->track_count)
            return source_error(buffer, "an initialization segment with a different number of tracks");
        for (uint32_t index = 0; index < demuxer->track_count; index++) {
            if (demuxer->tracks[index].kind != buffer->tracks[index].configs[0].kind)
                return source_error(buffer, "an initialization segment with different track kinds");
            if (track_buffer_use_config(&buffer->tracks[index], &demuxer->tracks[index]) < 0)
                return source_error(buffer, "too many codec configurations");
        }
    }
    if (result) {
        result->init_received = 1;
        result->init_duration_us = demuxer->duration_us;
    }
    return 0;
}

// MSE "coded frame processing", one frame.
static int on_coded_frame(void *context, const MediaFrame *frame)
{
    MediaSourceBuffer *buffer = context;
    if (frame->track >= buffer->track_count)
        return 0;
    TrackBuffer *track = &buffer->tracks[frame->track];
    int64_t pts;
    int64_t dts;
    int64_t duration = frame->duration_us > 0 ? frame->duration_us : 0;
    // Generate timestamps (MSE 3.5.8 step 1.2): every frame starts at 0 before the offset, and
    // the offset moves to each frame's end (step 21), so frames lie end to end.
    int64_t frame_pts = buffer->generate_timestamps ? 0 : frame->pts_us;
    int64_t frame_dts = buffer->generate_timestamps ? 0 : frame->dts_us;
    for (int restarted = 0; restarted < 2; restarted++) {
        if (buffer->mode == MEDIA_APPEND_SEQUENCE && buffer->have_group_start) {
            buffer->timestamp_offset_us = buffer->group_start_us - frame_pts;
            buffer->group_end_us = buffer->group_start_us;
            for (uint32_t index = 0; index < buffer->track_count; index++)
                buffer->tracks[index].need_random_access = 1;
            buffer->have_group_start = 0;
        }
        pts = frame_pts + buffer->timestamp_offset_us;
        dts = frame_dts + buffer->timestamp_offset_us;
        // A frame with no duration of its own: the track's longest stands in for the jump test.
        int64_t last_duration = track->last_duration_us > 0 ? track->last_duration_us : track->largest_duration_us;
        if (track->have_last_decode && (dts < track->last_decode_us || dts - track->last_decode_us > 2 * last_duration)) {
            if (buffer->mode == MEDIA_APPEND_SEGMENTS)
                buffer->group_end_us = pts;
            if (buffer->mode == MEDIA_APPEND_SEQUENCE) {
                buffer->group_start_us = buffer->group_end_us;
                buffer->have_group_start = 1;
            }
            for (uint32_t index = 0; index < buffer->track_count; index++) {
                TrackBuffer *other = &buffer->tracks[index];
                other->have_last_decode = 0;
                other->last_duration_us = 0;
                other->have_highest_end = 0;
                other->need_random_access = 1;
            }
            continue;
        }
        break;
    }
    int64_t end = pts + duration;
    if (pts < buffer->append_window_start_us || (buffer->append_window_end_us != MEDIA_TIME_INFINITE && end > buffer->append_window_end_us)) {
        track->need_random_access = 1;
        buffer->frames_dropped++;
        return 0;
    }
    if (track->need_random_access) {
        if (!frame->keyframe) {
            buffer->frames_dropped++;
            return 0;
        }
        track->need_random_access = 0;
    }
    if (!track->have_highest_end)
        track_buffer_mark(track, pts, end);
    else if (track->highest_end_us <= pts)
        track_buffer_mark(track, track->highest_end_us, end);
    MediaSample sample;
    memset(&sample, 0, sizeof sample);
    sample.pts_us = pts;
    sample.dts_us = dts;
    sample.duration_us = duration;
    sample.length = frame->length;
    sample.keyframe = frame->keyframe;
    if (track_buffer_stage(track, &sample, frame->data) < 0)
        return source_error(buffer, "out of memory");
    track->last_decode_us = dts;
    track->last_duration_us = duration;
    track->have_last_decode = 1;
    if (!track->have_highest_end || end > track->highest_end_us) {
        track->highest_end_us = end;
        track->have_highest_end = 1;
    }
    if (end > buffer->group_end_us)
        buffer->group_end_us = end;
    if (buffer->generate_timestamps)
        buffer->timestamp_offset_us = end;
    if (buffer->result) {
        buffer->result->frames++;
        if (end > buffer->result->group_end_us)
            buffer->result->group_end_us = end;
    }
    return 0;
}

static void merge_all(MediaSourceBuffer *buffer)
{
    for (uint32_t index = 0; index < buffer->track_count; index++)
        track_buffer_merge(&buffer->tracks[index]);
}

int media_source_buffer_append(MediaSourceBuffer *buffer, const uint8_t *bytes, size_t length, MediaAppendResult *result)
{
    memset(result, 0, sizeof *result);
    result->init_duration_us = -1;
    buffer->error[0] = 0;
    if (buffer->input_length + length > buffer->input_capacity) {
        size_t capacity = buffer->input_capacity ? buffer->input_capacity : 64 * 1024;
        while (capacity < buffer->input_length + length)
            capacity *= 2;
        uint8_t *grown = realloc(buffer->input, capacity);
        if (!grown) {
            source_error(buffer, "out of memory");
            return -1;
        }
        buffer->input = grown;
        buffer->input_capacity = capacity;
    }
    if (length)
        memcpy(buffer->input + buffer->input_length, bytes, length);
    buffer->input_length += length;
    buffer->bytes_appended += length;
    buffer->result = result;
    MediaDemuxSink sink = {buffer, on_init_segment, on_coded_frame};
    long consumed = media_demux_feed(&buffer->demuxer, buffer->input, buffer->input_length, buffer->input_base, 0, &sink);
    buffer->result = NULL;
    merge_all(buffer);
    if (consumed < 0) {
        if (!buffer->error[0])
            snprintf(buffer->error, sizeof buffer->error, "%s", buffer->demuxer.error);
        // The append error algorithm resets the parser: what was waiting is gone.
        media_source_buffer_reset(buffer);
        return -1;
    }
    memmove(buffer->input, buffer->input + consumed, buffer->input_length - (size_t)consumed);
    buffer->input_length -= (size_t)consumed;
    buffer->input_base += (uint64_t)consumed;
    return 0;
}

void media_source_buffer_reset(MediaSourceBuffer *buffer)
{
    // The stream offset moves on past what was dropped: offsets only ever grow.
    buffer->input_base += buffer->input_length;
    buffer->input_length = 0;
    media_demux_reset(&buffer->demuxer);
    // "reset parser state" also discards a moof whose mdat never came, and a coded frame group
    // in sequence mode restarts at the group end.
    if (buffer->mode == MEDIA_APPEND_SEQUENCE) {
        buffer->group_start_us = buffer->group_end_us;
        buffer->have_group_start = 1;
    }
    for (uint32_t index = 0; index < buffer->track_count; index++) {
        TrackBuffer *track = &buffer->tracks[index];
        track->have_last_decode = 0;
        track->last_duration_us = 0;
        track->have_highest_end = 0;
        track->need_random_access = 1;
    }
}

void media_source_buffer_remove(MediaSourceBuffer *buffer, int64_t start_us, int64_t end_us)
{
    for (uint32_t index = 0; index < buffer->track_count; index++)
        track_buffer_mark(&buffer->tracks[index], start_us, end_us);
    merge_all(buffer);
}

size_t media_source_buffer_bytes(const MediaSourceBuffer *buffer)
{
    size_t total = buffer->input_length;
    for (uint32_t index = 0; index < buffer->track_count; index++)
        total += track_buffer_bytes(&buffer->tracks[index]);
    return total;
}

static void compact_all(MediaSourceBuffer *buffer)
{
    for (uint32_t index = 0; index < buffer->track_count; index++)
        track_buffer_compact(&buffer->tracks[index]);
}

// The keyframe pts in the first video track (else the first track) at or before (latest) or
// at or after (earliest) time_us; *found 0 when there is none.
static int64_t keyframe_near(const MediaSourceBuffer *buffer, int64_t time_us, int after, int *found)
{
    const TrackBuffer *track = NULL;
    for (uint32_t index = 0; index < buffer->track_count && !track; index++)
        if (buffer->tracks[index].configs[0].kind == MEDIA_TRACK_VIDEO)
            track = &buffer->tracks[index];
    if (!track && buffer->track_count > 0)
        track = &buffer->tracks[0];
    *found = 0;
    int64_t best = 0;
    for (uint32_t index = 0; track && index < track->count; index++) {
        const MediaSample *sample = &track->samples[index];
        if (!sample->keyframe)
            continue;
        if (!after && sample->pts_us <= time_us && (!*found || sample->pts_us > best)) {
            best = sample->pts_us;
            *found = 1;
        }
        if (after && sample->pts_us >= time_us && (!*found || sample->pts_us < best)) {
            best = sample->pts_us;
            *found = 1;
        }
    }
    return best;
}

int media_source_buffer_prepare(MediaSourceBuffer *buffer, size_t incoming, int64_t current_us)
{
    if (media_source_buffer_bytes(buffer) + incoming <= buffer->cap_bytes)
        return 0;
    compact_all(buffer);
    size_t before = media_source_buffer_bytes(buffer);
    if (before + incoming <= buffer->cap_bytes)
        return 0;
    // Behind the playback position first: whole GOPs ending before current - 10 s.
    int found;
    int64_t behind = keyframe_near(buffer, current_us - 10000000, 0, &found);
    if (found) {
        media_source_buffer_remove(buffer, INT64_MIN, behind);
        compact_all(buffer);
    }
    // Then far ahead of it: from the first keyframe 30 s past current to the end.
    if (media_source_buffer_bytes(buffer) + incoming > buffer->cap_bytes) {
        int64_t ahead = keyframe_near(buffer, current_us + 30000000, 1, &found);
        if (found) {
            media_source_buffer_remove(buffer, ahead, INT64_MAX);
            compact_all(buffer);
        }
    }
    size_t after = media_source_buffer_bytes(buffer);
    buffer->evicted_bytes += before > after ? before - after : 0;
    return after + incoming <= buffer->cap_bytes ? 0 : -1;
}

uint32_t media_source_buffer_ranges(MediaSourceBuffer *buffer, int64_t ended_end, MediaRange *output, uint32_t capacity)
{
    int ended = ended_end > 0;
    if (buffer->track_count == 0)
        return 0;
    int64_t highest = INT64_MIN;
    for (uint32_t index = 0; index < buffer->track_count; index++) {
        uint32_t count;
        const MediaRange *ranges = track_buffer_ranges(&buffer->tracks[index], &count);
        if (count > 0 && ranges[count - 1].end_us > highest)
            highest = ranges[count - 1].end_us;
    }
    if (ended && ended_end > highest)
        highest = ended_end;
    // Intersect pairwise through two scratch arrays the size of the first track's ranges.
    uint32_t count;
    const MediaRange *first = track_buffer_ranges(&buffer->tracks[0], &count);
    if (count == 0)
        return 0;
    MediaRange *current = malloc((size_t)count * sizeof *current * 2);
    if (!current)
        return 0;
    MediaRange *scratch = current + count;
    memcpy(current, first, (size_t)count * sizeof *current);
    if (ended)
        current[count - 1].end_us = highest;
    for (uint32_t index = 1; index < buffer->track_count && count > 0; index++) {
        uint32_t other_count;
        const MediaRange *other = track_buffer_ranges(&buffer->tracks[index], &other_count);
        MediaRange last;
        MediaRange *list = (MediaRange *)other;
        if (ended && other_count > 0) {
            // The other track's last range reaches the highest end too: intersect with a copy.
            last = other[other_count - 1];
            last.end_us = highest;
        }
        uint32_t made = 0;
        if (ended && other_count > 0) {
            made = media_ranges_intersect(current, count, list, other_count - 1, scratch, count);
            uint32_t tail = media_ranges_intersect(current, count, &last, 1, scratch + (made < count ? made : count), count - (made < count ? made : count));
            made += tail;
        } else {
            made = media_ranges_intersect(current, count, list, other_count, scratch, count);
        }
        if (made > count)
            made = count;
        memcpy(current, scratch, (size_t)made * sizeof *current);
        count = made;
    }
    uint32_t written = count < capacity ? count : capacity;
    memcpy(output, current, (size_t)written * sizeof *output);
    free(current);
    return count;
}
