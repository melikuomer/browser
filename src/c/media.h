// The media core (#89, NOTES.md "#89"): our own demuxers for ISO BMFF (mp4, fragmented mp4)
// and WebM/Matroska, the track buffers coded frames are kept in, and the MIME type rules
// canPlayType and MediaSource.isTypeSupported share. Platform-free: no OS calls, no JS.
//
// Both demuxers read untrusted bytes. Every length is checked against what is left before
// anything is read through it; counts, sizes and nesting are capped (MEDIA_* limits below);
// a file that breaks a rule is an error with a message, never a partial read past the end.
//
// Lifetimes:
//   MediaDemuxer  one per byte stream (a SourceBuffer, a progressive file). The struct is the
//                 caller's (in the page arena); what it allocates (codec config copies, held
//                 frames, the mp4 sample tables) is malloc'd and freed by media_demux_free.
//   MediaFrame    valid during the sink callback only; its data pointer points into the bytes
//                 passed to media_demux_feed or into the demuxer's own copy.
#ifndef BROWSER_MEDIA_H
#define BROWSER_MEDIA_H

#include <stddef.h>
#include <stdint.h>

enum {
    MEDIA_TRACK_VIDEO = 1,
    MEDIA_TRACK_AUDIO = 2,
};

enum {
    MEDIA_FORMAT_NONE = 0,
    MEDIA_FORMAT_MP4 = 1,
    MEDIA_FORMAT_WEBM = 2,
    MEDIA_FORMAT_MP3 = 3,   // MPEG audio Layer III frames (media.c): audio/mpeg
};

// Limits. A file past one is refused: real files are far below all of them.
#define MEDIA_MAXIMUM_TRACKS 16
#define MEDIA_MAXIMUM_BOX_BYTES (256u << 20)
#define MEDIA_MAXIMUM_FRAME_BYTES (16u << 20)
#define MEDIA_MAXIMUM_SAMPLES (4u << 20)
#define MEDIA_MAXIMUM_DEPTH 16
#define MEDIA_MAXIMUM_EXTRA_BYTES (64u << 10)
#define MEDIA_MAXIMUM_CUES 65536

typedef struct MediaTrackConfig {
    uint32_t id;               // the container's track id (mp4) or TrackNumber (WebM)
    uint8_t kind;              // MEDIA_TRACK_*
    char codec[64];            // RFC 6381, as canPlayType takes it: "avc1.64000d", "vp09.00.10.08", "opus"
    uint32_t width;            // video: coded size from the container
    uint32_t height;
    uint32_t sample_rate;      // audio
    uint32_t channels;
    int64_t duration_us;       // -1 unknown
    int64_t codec_delay_us;    // WebM CodecDelay / Opus pre-skip: decoded but never heard
    int64_t default_duration_us;  // WebM DefaultDuration, mp4 trex default; 0 unknown
    const uint8_t *extra;      // the codec configuration record (avcC, hvcC, av1C, vpcC payloads, the
    uint32_t extra_length;     // AudioSpecificConfig, OpusHead), in the demuxer's own copy
} MediaTrackConfig;

typedef struct MediaFrame {
    uint32_t track;            // index into MediaDemuxer.tracks, not the container's id
    uint8_t keyframe;          // a random access point
    int64_t pts_us;
    int64_t dts_us;            // WebM has none: dts = pts there
    int64_t duration_us;
    uint64_t offset;           // in the stream: base_offset + where it sits in the bytes fed
    uint32_t length;
    const uint8_t *data;       // NULL when the bytes were not in what was fed (progressive mp4's
                               // sample tables point anywhere in the file)
} MediaFrame;

typedef struct MediaCue {
    int64_t time_us;
    uint64_t cluster_position;  // bytes from the Segment's data start
    uint32_t track;
} MediaCue;

struct MediaDemuxer;

// What a demuxer reports while it reads. Either may be NULL. Returning nonzero stops the feed
// with that as an error (the caller's own rule, such as "init segment changed its tracks").
typedef struct MediaDemuxSink {
    void *context;
    // An initialization segment completed: tracks[0..track_count) are (re)filled.
    int (*tracks)(void *context, const struct MediaDemuxer *demuxer);
    int (*frame)(void *context, const MediaFrame *frame);
} MediaDemuxSink;

// What the mp4 reader keeps per track between boxes.
typedef struct Mp4Track {
    uint32_t timescale;        // mdhd
    int64_t edit_shift;        // ticks subtracted from every timestamp (the edit list's media time)
    int64_t next_decode;       // ticks: where the next fragment starts when it has no tfdt
    uint32_t trex_duration;    // mvex/trex defaults
    uint32_t trex_size;
    uint32_t trex_flags;
} Mp4Track;

typedef struct MediaDemuxer {
    int format;                // MEDIA_FORMAT_*
    int segments;              // 1: MSE byte stream rules (init segments carry no samples)
    MediaTrackConfig tracks[MEDIA_MAXIMUM_TRACKS];
    uint32_t track_count;
    int have_init;             // an initialization segment was read
    int64_t duration_us;       // the whole presentation's (-1 unknown)
    char error[160];
    // Codec config copies for tracks[].extra.
    uint8_t *extra;
    uint32_t extra_used;
    // ---- mp4 ----
    Mp4Track mp4[MEDIA_MAXIMUM_TRACKS];
    uint32_t mp4_timescale;             // mvhd
    // The last moof's frames (absolute offsets), waiting for the mdat that holds their bytes.
    MediaFrame *pending;
    uint32_t pending_count;
    uint32_t pending_capacity;
    int mp4_moof_pending;
    // ---- webm ----
    uint64_t webm_timecode_scale;       // ns per timecode tick (default 1 000 000)
    double webm_duration;               // in timecode ticks, -1 unknown
    uint64_t webm_segment_data;         // absolute offset of the Segment's data (Cues are relative to it)
    int webm_in_segment;
    uint64_t webm_segment_end;          // absolute; UINT64_MAX: unknown size
    int webm_in_cluster;
    uint64_t webm_cluster_end;          // absolute; UINT64_MAX: unknown size
    int64_t webm_cluster_timecode;
    int webm_have_cluster_timecode;
    int webm_header_seen;               // the EBML header
    // One held frame per track (its duration may be the gap to the next one), its bytes copied.
    struct WebmHeld {
        int used;
        MediaFrame frame;
        int has_duration;
        uint8_t *bytes;
        uint32_t capacity;
    } webm_held[MEDIA_MAXIMUM_TRACKS];
    int64_t webm_largest_gap_us[MEDIA_MAXIMUM_TRACKS];
    // Every TrackNumber Tracks declared, kept or not (a subtitle track's blocks are skipped; a
    // block for an undeclared number is an error, as MSE's "tracks not identified").
    uint64_t webm_declared[64];
    uint32_t webm_declared_count;
    MediaCue *cues;
    uint32_t cue_count;
    uint32_t cue_capacity;
    // ---- mp3 ----
    uint64_t mp3_frames;                // frames emitted (their index is the timestamp)
    int mp3_tag_skipped;                // the ID3v2 tag at the start is behind us
    // Counters for about:media and tests.
    uint64_t frames_out;
    uint64_t bytes_in;
} MediaDemuxer;

// format: MEDIA_FORMAT_MP4 or MEDIA_FORMAT_WEBM. segments: 1 for MSE (byte stream format
// rules), 0 for a progressive file.
void media_demux_init(MediaDemuxer *demuxer, int format, int segments);
void media_demux_free(MediaDemuxer *demuxer);
// Reads what it can of bytes[0, length), which sit at base_offset in the stream. Returns the
// bytes it consumed (whole boxes or elements; the caller keeps the rest and feeds it again
// with more after it, base_offset advanced by what was consumed), or -1 on an error
// (demuxer->error says what). end_of_input: no more bytes will come (a held WebM frame is
// emitted; a box cut short is an error).
long media_demux_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                      const MediaDemuxSink *sink);
// The parser forgets a partial unit (MSE abort / reset parser state): held frames dropped,
// a cluster or moof in progress forgotten. Tracks and the init state stay.
void media_demux_reset(MediaDemuxer *demuxer);
// What the first bytes look like: MEDIA_FORMAT_MP4 (ftyp/styp/moov/moof...), MEDIA_FORMAT_WEBM
// (the EBML magic), or NONE (not enough bytes, or neither).
int media_sniff(const uint8_t *bytes, size_t length);

// Opus packet duration in 48 kHz samples from its TOC byte and frame count (RFC 6716 3.1);
// 0 when the packet is malformed.
uint32_t media_opus_packet_samples(const uint8_t *packet, size_t length);

// ---- MIME types (canPlayType, isTypeSupported) ---------------------------------------------

enum {
    MEDIA_SUPPORT_NO = 0,
    MEDIA_SUPPORT_MAYBE = 1,      // the container is one we read; no codecs were named
    MEDIA_SUPPORT_PROBABLY = 2,   // ... and every named codec is decoded here
};

// The platform's answer for one codec string (Platform.media_supports): 1 decodes it.
typedef int (*MediaCodecQuery)(void *context, const char *codec);

// type is a MIME type with optional parameters ('video/mp4; codecs="avc1.42E01E, mp4a.40.2"').
// Containers: video/mp4, audio/mp4, video/webm, audio/webm (audio/* refuses video codecs),
// audio/mpeg and audio/mp3 (codec "mp3", or none named).
// Every codec string is checked for its family's grammar first, then asked of query (NULL:
// nothing decodes). *format gets MEDIA_FORMAT_* for the container when it is known.
int media_type_support(const char *type, size_t length, MediaCodecQuery query, void *context, int *format);
// 1 when codec is well formed for a family we demux (avc1/avc3, hvc1/hev1, av01, vp8, vp9,
// vp09, mp4a.40.x / mp4a.69 / mp4a.6B, opus, vorbis, flac).
int media_codec_valid(const char *codec, size_t length);

// ---- track buffers -------------------------------------------------------------------------------
//
// One per track: coded frames in decode order and the bytes they point into. MSE track buffers
// own their bytes (one growing buffer; frames removed leave dead bytes, compacted in one pass
// when they outweigh the live ones or room is needed). A progressive file's track buffers
// borrow the file's bytes (offsets are file offsets) and never compact.
//
// Frames an append adds are staged and merged into decode order once at the end of the
// append, and frames it removes are marked and dropped in the same pass: one O(n + m) merge
// per append instead of a memmove per frame (an audio track holds ~25 000 frames at the cap).

typedef struct MediaSample {
    int64_t pts_us;
    int64_t dts_us;
    int64_t duration_us;
    uint64_t offset;     // into TrackBuffer.bytes, or into the file when borrowed
    uint32_t length;
    uint16_t config;     // index into TrackBuffer.configs: the init segment it came after
    uint8_t keyframe;
    uint8_t removed;     // marked by an overlap or a removal; gone at the next merge
} MediaSample;

typedef struct MediaRange {
    int64_t start_us;
    int64_t end_us;
} MediaRange;

#define TRACK_BUFFER_MAXIMUM_CONFIGS 1024

typedef struct TrackBuffer {
    // Every distinct codec configuration the track's init segments carried (an adaptive player
    // switches representations by appending a new one), each extra a malloc'd copy; frames name
    // theirs, so a decoder is reopened exactly where the configuration changes.
    MediaTrackConfig *configs;
    uint32_t config_count;
    uint16_t current_config;   // what frames staged from now on carry
    MediaSample *samples;      // decode order
    uint32_t count;
    uint32_t capacity;
    uint32_t removed_count;
    MediaSample *staged;       // added by the append in progress
    uint32_t staged_count;
    uint32_t staged_capacity;
    int64_t staged_last_dts_us;  // the last staged frame's dts, and whether staged left dts order:
    uint8_t staged_unsorted;     // in order, overlap marking searches it instead of walking it all
    uint8_t *bytes;            // NULL when borrowed
    size_t bytes_length;
    size_t bytes_capacity;
    size_t dead_bytes;
    int borrowed;
    // Coded frame processing state (MSE 3.5.8), per track.
    int64_t last_decode_us;
    int64_t last_duration_us;
    int have_last_decode;
    int64_t highest_end_us;
    int have_highest_end;
    int need_random_access;
    // pts - dts never exceeds this here (B-frame reordering): bounds the pts searches.
    int64_t reorder_us;
    int64_t largest_duration_us;
    // buffered, cached until the samples change.
    MediaRange *ranges;
    uint32_t range_count;
    uint32_t range_capacity;
    int ranges_valid;
    uint32_t generation;       // bumps on every merge: readers re-find their place
} TrackBuffer;

int track_buffer_init(TrackBuffer *track, const MediaTrackConfig *config, int borrowed);
// A new init segment's config for this track: found among the known ones or added. 0, or -1.
int track_buffer_use_config(TrackBuffer *track, const MediaTrackConfig *config);
void track_buffer_free(TrackBuffer *track);
// Stages a frame (copies data unless borrowed). 0, or -1 out of memory.
int track_buffer_stage(TrackBuffer *track, const MediaSample *sample, const uint8_t *data);
// Marks frames with pts in [start, end) removed, and every frame after one of them in decode
// order up to the next keyframe (MSE "remove decoding dependencies"). Staged frames too.
// Returns how many it marked.
uint32_t track_buffer_mark(TrackBuffer *track, int64_t start_us, int64_t end_us);
// Merges staged frames into decode order and drops marked ones.
int track_buffer_merge(TrackBuffer *track);
// buffered: the union of [pts, pts + duration), neighbours closer than the largest frame
// duration merged. Valid until the next merge.
const MediaRange *track_buffer_ranges(TrackBuffer *track, uint32_t *count);
// The decode-order index to start feeding a decoder from to show time_us: the last keyframe at
// or before the frame shown at time_us. UINT32_MAX when nothing is buffered there.
uint32_t track_buffer_seek_index(const TrackBuffer *track, int64_t time_us);
// The first frame in decode order with dts >= dts_us (count when none).
uint32_t track_buffer_index_at_dts(const TrackBuffer *track, int64_t dts_us);
// The frame's bytes, or NULL (borrowed: when the file has not arrived that far).
const uint8_t *track_buffer_data(const TrackBuffer *track, const MediaSample *sample, const uint8_t *file, size_t file_length);
// Bytes held (live and dead).
size_t track_buffer_bytes(const TrackBuffer *track);
int track_buffer_compact(TrackBuffer *track);

// ---- Media Source Extensions: one SourceBuffer's parser and track buffers -------------------------

enum {
    MEDIA_APPEND_SEGMENTS = 0,
    MEDIA_APPEND_SEQUENCE = 1,
};

#define MEDIA_SOURCE_VIDEO_CAP ((size_t)48 << 20)
#define MEDIA_SOURCE_AUDIO_CAP ((size_t)8 << 20)
#define MEDIA_TIME_INFINITE INT64_MAX

typedef struct MediaAppendResult {
    int init_received;        // an initialization segment came in this append
    int first_init;           // ... and it was the first for this SourceBuffer
    int64_t init_duration_us; // its duration (-1 unknown)
    int frames;               // coded frames added
    int64_t group_end_us;     // for the duration change algorithm
} MediaAppendResult;

typedef struct MediaSourceBuffer {
    int format;
    MediaDemuxer demuxer;
    uint8_t *input;           // appended bytes the parser has not taken yet
    size_t input_length;
    size_t input_capacity;
    uint64_t input_base;      // stream offset of input[0]
    int mode;                 // MEDIA_APPEND_*
    int generate_timestamps;  // a byte stream without timestamps (audio/mpeg): frames laid end to end
    int64_t timestamp_offset_us;
    int64_t append_window_start_us;
    int64_t append_window_end_us;   // MEDIA_TIME_INFINITE: +Infinity
    int64_t group_start_us;
    int have_group_start;
    int64_t group_end_us;
    int first_init_received;
    TrackBuffer tracks[MEDIA_MAXIMUM_TRACKS];
    uint32_t track_count;
    size_t cap_bytes;
    MediaCodecQuery query;
    void *query_context;
    MediaAppendResult *result;  // the append in progress
    char error[192];
    uint64_t bytes_appended;    // counters for about:media
    uint64_t frames_dropped;    // by the append window or a missing random access point
    uint64_t evicted_bytes;
} MediaSourceBuffer;

void media_source_buffer_init(MediaSourceBuffer *buffer, int format, MediaCodecQuery query, void *query_context);
// The mode attribute: switching to sequence starts a coded frame group at the group end.
void media_source_buffer_set_mode(MediaSourceBuffer *buffer, int mode);
void media_source_buffer_free(MediaSourceBuffer *buffer);
// MSE "prepare append": coded frame eviction for `incoming` more bytes at current_us. 0, or -1
// when the bytes still do not fit (QuotaExceededError).
int media_source_buffer_prepare(MediaSourceBuffer *buffer, size_t incoming, int64_t current_us);
// MSE "buffer append": the bytes join the input buffer and the segment parser loop runs.
// 0, or -1 (the append error algorithm: buffer->error says why).
int media_source_buffer_append(MediaSourceBuffer *buffer, const uint8_t *bytes, size_t length, MediaAppendResult *result);
// abort(): "reset parser state" (bytes waiting dropped, a partial segment forgotten).
void media_source_buffer_reset(MediaSourceBuffer *buffer);
// remove(start, end): MSE range removal on every track buffer.
void media_source_buffer_remove(MediaSourceBuffer *buffer, int64_t start_us, int64_t end_us);
// buffered: the intersection of the track buffers' ranges. ended_end > 0 (the MediaSource has
// ended): each track's last range reaches the highest end time, the larger of its own and
// ended_end (the highest across the MediaSource's SourceBuffers; MSE "buffered"). Returns the
// count (at most capacity written).
uint32_t media_source_buffer_ranges(MediaSourceBuffer *buffer, int64_t ended_end, MediaRange *output, uint32_t capacity);
size_t media_source_buffer_bytes(const MediaSourceBuffer *buffer);
// Ranges arithmetic shared with the element: a ∩ b into output; returns the count.
uint32_t media_ranges_intersect(const MediaRange *a, uint32_t a_count, const MediaRange *b, uint32_t b_count, MediaRange *output,
                                uint32_t capacity);

#endif
