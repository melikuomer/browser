// What Android's MediaCodec wants from the media core (#91, NOTES.md "#91"): the MIME type,
// profile and level a codec string names, the codec-specific data ("csd-0", "csd-1", "csd-2")
// a track's configuration record turns into, samples whose NAL units carry length prefixes
// rewritten with start codes, decoded YUV converted to the BGRA the platform seam hands out,
// and decoded PCM converted to float. Plain byte transforms with no Android call in them, so
// tests/test_mediacodec.c checks every layout on the host (against ffmpeg's own Annex B
// output for the fixtures); media_android.c is the only user on the phone.
//
// Every input is untrusted: configuration records come from the page's files, buffer layouts
// from a vendor codec. Each length is checked against what is left before it is read, and a
// record or layout that breaks a rule is refused (-1), never read past.
#ifndef BROWSER_MEDIACODEC_CONFIG_H
#define BROWSER_MEDIACODEC_CONFIG_H

#include <stddef.h>
#include <stdint.h>

enum {
    MEDIACODEC_KIND_VIDEO = 1,  // media.h MEDIA_TRACK_VIDEO
    MEDIACODEC_KIND_AUDIO = 2,
};

typedef struct MediacodecType {
    char mime[32];             // "video/avc", "audio/opus", ...
    int kind;                  // MEDIACODEC_KIND_*
    int32_t profile;           // MediaCodecInfo.CodecProfileLevel's constant; -1 when the string names none
    int32_t level;             // the same table's level constant; -1 when the string names none
} MediacodecType;

// 0 and *type when MediaCodec has a type for this RFC 6381 string (spelled as canPlayType
// passes it), -1 when it has none, or when the string asks for something this platform would
// not show right: PQ and HLG transfer functions (the TextureView composes in SDR), AV1 High
// and Professional profiles and HEVC range extensions (Android defines no constant for them,
// so no decoder can claim them).
int mediacodec_type(const char *codec, MediacodecType *type);

#define MEDIACODEC_CSD_MAXIMUM 3

typedef struct MediacodecSetup {
    const uint8_t *csd[MEDIACODEC_CSD_MAXIMUM];  // point into the caller's storage
    size_t csd_length[MEDIACODEC_CSD_MAXIMUM];
    uint32_t csd_count;
    // H.264 and HEVC: bytes in each NAL unit's big-endian length prefix inside a sample (1, 2
    // or 4); MediaCodec wants start codes there (mediacodec_annexb). 0: samples go as they are.
    uint32_t nal_length_size;
} MediacodecSetup;

// Storage that always suffices for mediacodec_setup's output.
#define MEDIACODEC_SETUP_STORAGE(extra_length) ((size_t)(extra_length) * 2 + 64)

// The codec-specific data for one track, per Android's MediaCodec table: H.264 SPS and PPS
// with start codes (csd-0, csd-1); HEVC every parameter set and SEI array with start codes
// (csd-0); AV1 the AV1CodecConfigurationRecord (csd-0); VP9 the WebM CodecPrivate feature list
// (csd-0, made from an mp4 vpcC); AAC the AudioSpecificConfig; Opus the identification header,
// the codec delay and the seek pre-roll in ns; Vorbis the identification and setup headers;
// FLAC "fLaC" and its metadata blocks; VP8 and MP3 nothing. codec_delay_us is the track's
// (media.h MediaTrackConfig). 0, or -1 when the record is malformed.
int mediacodec_setup(const char *codec, const uint8_t *extra, size_t extra_length, int64_t codec_delay_us, uint8_t *storage,
                     size_t capacity, MediacodecSetup *setup);

// A sample's NAL units, each behind a nal_length_size-byte big-endian length, rewritten behind
// 4-byte start codes (00 00 00 01). Returns the bytes written, or with output NULL the bytes it
// would write; -1 when a length runs past the sample or the output is too small.
long mediacodec_annexb(const uint8_t *sample, size_t length, uint32_t nal_length_size, uint8_t *output, size_t capacity);

// One decoded YUV 4:2:0 picture's layout inside a MediaCodec output buffer.
typedef struct MediacodecPlane {
    uint32_t offset;           // the plane's first sample, from the buffer's start
    int32_t column_step;       // bytes between neighbouring samples of a row (2 for NV12's chroma)
    int32_t row_step;          // bytes between rows
} MediacodecPlane;

typedef struct MediacodecPicture {
    MediacodecPlane planes[3];  // Y, U (Cb), V (Cr); chroma is subsampled by 2 both ways
    uint32_t width;            // the picture the planes hold (the crop rectangle lies inside it)
    uint32_t height;
    uint32_t bytes_per_sample;  // 1, or 2: 16-bit little-endian containers (P010), the high byte is used
} MediacodecPicture;

// From the output format's "image-data" (a MediaImage2: frameworks/native's VideoAPI.h), the
// codec's own description of its buffer. -1 for anything but 3-plane YUV with 2x2 chroma.
int mediacodec_picture_from_image(const uint8_t *image_data, size_t length, MediacodecPicture *picture);

// From "color-format", "stride" and "slice-height" when there is no image-data: 19 (planar,
// I420), 21 (semi-planar, NV12), 0x7FA30C04 (Qualcomm's linear NV12 with padded rows). -1 for
// any other format.
int mediacodec_picture_from_color_format(int32_t color_format, uint32_t width, uint32_t height, uint32_t stride, uint32_t slice_height,
                                         MediacodecPicture *picture);

enum {
    MEDIACODEC_MATRIX_BT601 = 0,
    MEDIACODEC_MATRIX_BT709 = 1,
    MEDIACODEC_MATRIX_BT2020 = 2,
};

// The crop rectangle (inside the picture) to opaque BGRA, bgra_stride bytes per row. matrix
// MEDIACODEC_MATRIX_*, full_range 1 for 0-255 luma (else 16-235). -1 when the crop leaves the
// picture or any plane would be read past length.
int mediacodec_picture_to_bgra(const uint8_t *buffer, size_t length, const MediacodecPicture *picture, uint32_t crop_left,
                               uint32_t crop_top, uint32_t crop_width, uint32_t crop_height, int matrix, int full_range, uint8_t *bgra,
                               uint32_t bgra_stride);

// MediaCodec's "pcm-encoding" values (AudioFormat.ENCODING_*).
enum {
    MEDIACODEC_PCM_16BIT = 2,
    MEDIACODEC_PCM_8BIT = 3,
    MEDIACODEC_PCM_FLOAT = 4,
    MEDIACODEC_PCM_24BIT_PACKED = 21,
    MEDIACODEC_PCM_32BIT = 22,
};

// Interleaved PCM to interleaved float in [-1, 1]; more than two channels are mixed down to
// stereo (Android's channel order: front left, front right, centre, LFE, back left, back
// right). *output_channels gets 1 or 2. Returns the frames written (at most
// capacity_frames), -1 for an unknown encoding or no channels.
long mediacodec_pcm_to_float(const uint8_t *bytes, size_t length, int encoding, uint32_t channels, float *output, size_t capacity_frames,
                             uint32_t *output_channels);

#endif
