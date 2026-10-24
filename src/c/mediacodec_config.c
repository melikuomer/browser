// What MediaCodec is handed (#91); mediacodec_config.h has the contract. Every record read here
// came from a page's file: each length is checked against what is left before the read.
#include <string.h>

#include "mediacodec_config.h"

// ---- codec strings ---------------------------------------------------------------------------------

#define PARTS_MAXIMUM 10
#define PART_BYTES 16

// "av01.0.04M.08" -> {"av01", "0", "04M", "08"}. -1 when there are too many parts or one is too long.
static int split_codec(const char *codec, char parts[PARTS_MAXIMUM][PART_BYTES])
{
    int count = 0;
    size_t length = 0;
    for (const char *at = codec;; at++) {
        if (*at == '.' || *at == 0) {
            if (count == PARTS_MAXIMUM)
                return -1;
            parts[count][length] = 0;
            count++;
            length = 0;
            if (*at == 0)
                break;
            continue;
        }
        if (length + 1 == PART_BYTES || count == PARTS_MAXIMUM)
            return -1;
        parts[count][length++] = *at;
    }
    return count;
}

static int hex_value(char digit)
{
    if (digit >= '0' && digit <= '9')
        return digit - '0';
    if (digit >= 'a' && digit <= 'f')
        return digit - 'a' + 10;
    if (digit >= 'A' && digit <= 'F')
        return digit - 'A' + 10;
    return -1;
}

// The decimal digits of text, -1 when it is empty or holds anything else.
static int decimal(const char *text)
{
    if (!text[0])
        return -1;
    int value = 0;
    for (const char *at = text; *at; at++) {
        if (*at < '0' || *at > '9' || value > 100000)
            return -1;
        value = value * 10 + (*at - '0');
    }
    return value;
}

static int index_of(const int *table, int count, int value)
{
    for (int index = 0; index < count; index++)
        if (table[index] == value)
            return index;
    return -1;
}

static void set_type(MediacodecType *type, const char *mime, int kind, int32_t profile, int32_t level)
{
    strncpy(type->mime, mime, sizeof type->mime - 1);
    type->mime[sizeof type->mime - 1] = 0;
    type->kind = kind;
    type->profile = profile;
    type->level = level;
}

// PQ (16) and HLG (18): HDR transfer functions. The skin composes video in SDR, so a page that
// asks for HDR is told no rather than shown washed-out pictures.
static int hdr_transfer(int transfer)
{
    return transfer == 16 || transfer == 18;
}

static int avc_type(char parts[PARTS_MAXIMUM][PART_BYTES], int count, MediacodecType *type)
{
    if (count != 2 || strlen(parts[1]) != 6)
        return -1;
    int digits[6];
    for (int index = 0; index < 6; index++) {
        digits[index] = hex_value(parts[1][index]);
        if (digits[index] < 0)
            return -1;
    }
    int profile_idc = digits[0] * 16 + digits[1];
    int constraints = digits[2] * 16 + digits[3];
    int level_idc = digits[4] * 16 + digits[5];
    // CodecProfileLevel: Baseline 1, Main 2, Extended 4, High 8, High10 0x10, High422 0x20,
    // High444 0x40. Constrained Baseline and Constrained High ask for their supersets: a decoder
    // of the superset decodes them, and not every decoder lists the constrained constants.
    static const int profile_ids[7] = {66, 77, 88, 100, 110, 122, 244};
    int profile_index = index_of(profile_ids, 7, profile_idc);
    if (profile_index < 0)
        return -1;
    int32_t profile = (int32_t)1 << profile_index;
    // Level 1b is spelled two ways: level_idc 9, or 11 with constraint_set3 in the
    // Baseline/Main/Extended profiles.
    int32_t level;
    if (level_idc == 9 || (level_idc == 11 && (constraints & 0x10) && profile_index <= 2)) {
        level = 0x2;
    } else {
        // AVCLevel1 0x1, (1b 0x2), 1.1 0x4, ... 6.2 0x80000: one bit per level in this order.
        static const int levels[20] = {10, -1, 11, 12, 13, 20, 21, 22, 30, 31, 32, 40, 41, 42, 50, 51, 52, 60, 61, 62};
        int level_index = index_of(levels, 20, level_idc);
        if (level_index < 0)
            return -1;
        level = (int32_t)1 << level_index;
    }
    set_type(type, "video/avc", MEDIACODEC_KIND_VIDEO, profile, level);
    return 0;
}

static int hevc_type(char parts[PARTS_MAXIMUM][PART_BYTES], int count, MediacodecType *type)
{
    if (count < 4)
        return -1;
    // A profile space other than 0 (a leading A, B or C) is not general HEVC.
    int profile_idc = decimal(parts[1]);
    if (profile_idc < 1 || profile_idc > 3)
        return -1;  // Main, Main 10, Main Still; range extensions and beyond have no constant
    int32_t profile = (int32_t)1 << (profile_idc - 1);
    char tier = parts[3][0];
    if (tier != 'L' && tier != 'H')
        return -1;
    static const int levels[13] = {30, 60, 63, 90, 93, 120, 123, 150, 153, 156, 180, 183, 186};
    int level_index = index_of(levels, 13, decimal(parts[3] + 1));
    if (level_index < 0)
        return -1;
    int32_t level = (int32_t)1 << (level_index * 2 + (tier == 'H' ? 1 : 0));
    set_type(type, "video/hevc", MEDIACODEC_KIND_VIDEO, profile, level);
    return 0;
}

static int vp9_type(char parts[PARTS_MAXIMUM][PART_BYTES], int count, MediacodecType *type)
{
    if (count != 4 && count != 9)
        return -1;
    int profile = decimal(parts[1]);
    if (profile < 0 || profile > 3)
        return -1;
    static const int levels[14] = {10, 11, 20, 21, 30, 31, 40, 41, 50, 51, 52, 60, 61, 62};
    int level_index = index_of(levels, 14, decimal(parts[2]));
    if (level_index < 0)
        return -1;
    int depth = decimal(parts[3]);
    if (depth != 8 && depth != 10 && depth != 12)
        return -1;
    if (count == 9 && hdr_transfer(decimal(parts[6])))
        return -1;
    set_type(type, "video/x-vnd.on2.vp9", MEDIACODEC_KIND_VIDEO, (int32_t)1 << profile, (int32_t)1 << level_index);
    return 0;
}

static int av1_type(char parts[PARTS_MAXIMUM][PART_BYTES], int count, MediacodecType *type)
{
    if (count < 4)
        return -1;
    if (decimal(parts[1]) != 0)
        return -1;  // High and Professional: Android has Main only
    if (strlen(parts[2]) != 3 || (parts[2][2] != 'M' && parts[2][2] != 'H'))
        return -1;
    char level_digits[3] = {parts[2][0], parts[2][1], 0};
    int level_index = decimal(level_digits);
    if (level_index < 0 || level_index > 23)
        return -1;
    int depth = decimal(parts[3]);
    if (depth != 8 && depth != 10)
        return -1;
    if (count >= 8 && hdr_transfer(decimal(parts[7])))
        return -1;
    set_type(type, "video/av01", MEDIACODEC_KIND_VIDEO, depth == 8 ? 0x1 : 0x2, (int32_t)1 << level_index);
    return 0;
}

int mediacodec_type(const char *codec, MediacodecType *type)
{
    memset(type, 0, sizeof *type);
    type->profile = -1;
    type->level = -1;
    char parts[PARTS_MAXIMUM][PART_BYTES];
    int count = split_codec(codec, parts);
    if (count < 1)
        return -1;
    const char *name = parts[0];
    if (strcmp(name, "avc1") == 0 || strcmp(name, "avc3") == 0)
        return avc_type(parts, count, type);
    if (strcmp(name, "hvc1") == 0 || strcmp(name, "hev1") == 0)
        return hevc_type(parts, count, type);
    if (strcmp(name, "vp09") == 0)
        return vp9_type(parts, count, type);
    if (strcmp(name, "av01") == 0)
        return av1_type(parts, count, type);
    if (strcmp(name, "vp9") == 0 && (count == 1 || (count == 2 && strcmp(parts[1], "0") == 0))) {
        set_type(type, "video/x-vnd.on2.vp9", MEDIACODEC_KIND_VIDEO, -1, -1);
        return 0;
    }
    if ((strcmp(name, "vp8") == 0 && (count == 1 || (count == 2 && strcmp(parts[1], "0") == 0))) || (strcmp(name, "vp08") == 0 && count >= 4)) {
        set_type(type, "video/x-vnd.on2.vp8", MEDIACODEC_KIND_VIDEO, -1, -1);
        return 0;
    }
    if (strcmp(name, "mp4a") == 0) {
        if (count == 2 && (strcmp(parts[1], "69") == 0 || strcmp(parts[1], "6B") == 0 || strcmp(parts[1], "6b") == 0)) {
            set_type(type, "audio/mpeg", MEDIACODEC_KIND_AUDIO, -1, -1);
            return 0;
        }
        if (count == 2 && strcmp(parts[1], "67") == 0) {
            set_type(type, "audio/mp4a-latm", MEDIACODEC_KIND_AUDIO, 2, -1);  // MPEG-2 AAC LC is AAC LC
            return 0;
        }
        if (count != 3 || strcmp(parts[1], "40") != 0)
            return -1;
        int object_type = decimal(parts[2]);
        if (object_type == 34) {
            set_type(type, "audio/mpeg", MEDIACODEC_KIND_AUDIO, -1, -1);  // MPEG-1/2 Layer III in mp4
            return 0;
        }
        // The AAC object types MediaCodecInfo.CodecProfileLevel names (AACObject*).
        static const int objects[12] = {1, 2, 3, 4, 5, 6, 17, 20, 23, 29, 39, 42};
        if (index_of(objects, 12, object_type) < 0)
            return -1;
        set_type(type, "audio/mp4a-latm", MEDIACODEC_KIND_AUDIO, object_type, -1);
        return 0;
    }
    if (count != 1)
        return -1;
    if (strcmp(name, "opus") == 0)
        set_type(type, "audio/opus", MEDIACODEC_KIND_AUDIO, -1, -1);
    else if (strcmp(name, "vorbis") == 0)
        set_type(type, "audio/vorbis", MEDIACODEC_KIND_AUDIO, -1, -1);
    else if (strcmp(name, "flac") == 0)
        set_type(type, "audio/flac", MEDIACODEC_KIND_AUDIO, -1, -1);
    else if (strcmp(name, "mp3") == 0)
        set_type(type, "audio/mpeg", MEDIACODEC_KIND_AUDIO, -1, -1);
    else
        return -1;
    return 0;
}

// ---- codec-specific data -------------------------------------------------------------------------

typedef struct Writer {
    uint8_t *storage;
    size_t capacity;
    size_t used;
    int failed;
} Writer;

static void write_bytes(Writer *writer, const uint8_t *bytes, size_t length)
{
    if (writer->failed || length > writer->capacity - writer->used) {
        writer->failed = 1;
        return;
    }
    memcpy(writer->storage + writer->used, bytes, length);
    writer->used += length;
}

static const uint8_t start_code[4] = {0, 0, 0, 1};

static void write_u64_little(Writer *writer, uint64_t value)
{
    uint8_t bytes[8];
    for (int index = 0; index < 8; index++)
        bytes[index] = (uint8_t)(value >> (8 * index));
    write_bytes(writer, bytes, 8);
}

// The csd buffer that starts at `from` and ends where the writer is now.
static void end_csd(MediacodecSetup *setup, Writer *writer, size_t from)
{
    if (writer->failed || writer->used == from)
        return;
    setup->csd[setup->csd_count] = writer->storage + from;
    setup->csd_length[setup->csd_count] = writer->used - from;
    setup->csd_count++;
}

static uint32_t read_u16(const uint8_t *at)
{
    return (uint32_t)at[0] << 8 | at[1];
}

// `count` NAL units, each behind a 2-byte length, from extra[*at...], written behind start
// codes. -1 when one runs past the record.
static int copy_parameter_sets(const uint8_t *extra, size_t length, size_t *at, uint32_t count, Writer *writer)
{
    for (uint32_t index = 0; index < count; index++) {
        if (length - *at < 2)
            return -1;
        uint32_t size = read_u16(extra + *at);
        *at += 2;
        if (size > length - *at)
            return -1;
        if (size > 0) {
            write_bytes(writer, start_code, 4);
            write_bytes(writer, extra + *at, size);
        }
        *at += size;
    }
    return 0;
}

static int avc_setup(const uint8_t *extra, size_t length, Writer *writer, MediacodecSetup *setup)
{
    // AVCDecoderConfigurationRecord: version, profile, compatibility, level, 6 reserved bits and
    // lengthSizeMinusOne, 3 reserved bits and the SPS count, the SPS, the PPS count, the PPS.
    if (!extra || length < 7 || extra[0] != 1)
        return -1;
    uint32_t nal_length_size = (uint32_t)(extra[4] & 3) + 1;
    if (nal_length_size == 3)
        return -1;  // not a size the format allows
    size_t at = 6;
    size_t from = writer->used;
    if (copy_parameter_sets(extra, length, &at, extra[5] & 0x1f, writer) < 0)
        return -1;
    end_csd(setup, writer, from);
    if (at >= length)
        return -1;
    uint32_t picture_sets = extra[at++];
    from = writer->used;
    if (copy_parameter_sets(extra, length, &at, picture_sets, writer) < 0)
        return -1;
    end_csd(setup, writer, from);
    setup->nal_length_size = nal_length_size;
    return writer->failed ? -1 : 0;
}

static int hevc_setup(const uint8_t *extra, size_t length, Writer *writer, MediacodecSetup *setup)
{
    // HEVCDecoderConfigurationRecord: 22 bytes of profile, tier, level and stream facts (byte 21
    // ends in lengthSizeMinusOne), the array count, then per array its NAL type and its units.
    // Version 0 is what early muxers wrote for 1; both are read the same.
    if (!extra || length < 23 || extra[0] > 1)
        return -1;
    uint32_t nal_length_size = (uint32_t)(extra[21] & 3) + 1;
    if (nal_length_size == 3)
        return -1;
    uint32_t arrays = extra[22];
    size_t at = 23;
    size_t from = writer->used;
    for (uint32_t array = 0; array < arrays; array++) {
        if (length - at < 3)
            return -1;
        uint32_t count = read_u16(extra + at + 1);
        at += 3;
        if (copy_parameter_sets(extra, length, &at, count, writer) < 0)
            return -1;
    }
    end_csd(setup, writer, from);
    setup->nal_length_size = nal_length_size;
    return writer->failed ? -1 : 0;
}

// mp4's vpcC (version 1: profile, level, bit depth / chroma subsampling / full range, colour
// facts, initialization data) -> WebM's CodecPrivate feature list (id, length, value), the
// form Android's VP9 csd-0 takes (MatroskaExtractor hands it over as it is).
static int vp9_setup(const uint8_t *extra, size_t length, Writer *writer, MediacodecSetup *setup)
{
    if (!extra || length == 0)
        return 0;  // optional for VP9
    size_t from = writer->used;
    int is_vpcc = length >= 12 && extra[1] == 0 && extra[2] == 0 && extra[3] == 0;
    if (is_vpcc) {
        if (extra[0] != 1)
            return 0;  // the version 0 draft: nothing worth translating, and csd-0 is optional
        uint8_t features[12] = {1, 1, extra[4], 2, 1, extra[5], 3, 1, (uint8_t)(extra[6] >> 4), 4, 1, (uint8_t)((extra[6] >> 1) & 7)};
        write_bytes(writer, features, sizeof features);
    } else {
        write_bytes(writer, extra, length);
    }
    end_csd(setup, writer, from);
    return writer->failed ? -1 : 0;
}

// Xiph lacing (WebM's Vorbis CodecPrivate): packet count - 1, the sizes of all but the last
// packet as runs of bytes summed until one is below 255, then the packets.
static int vorbis_setup(const uint8_t *extra, size_t length, Writer *writer, MediacodecSetup *setup)
{
    if (!extra || length < 3 || extra[0] != 2)
        return -1;
    size_t at = 1;
    size_t sizes[2];
    for (int packet = 0; packet < 2; packet++) {
        size_t size = 0;
        for (;;) {
            if (at >= length)
                return -1;
            uint8_t part = extra[at++];
            size += part;
            if (part < 255)
                break;
        }
        sizes[packet] = size;
    }
    if (sizes[0] > length - at || sizes[1] > length - at - sizes[0])
        return -1;
    const uint8_t *identification = extra + at;
    const uint8_t *setup_header = extra + at + sizes[0] + sizes[1];
    size_t setup_length = length - at - sizes[0] - sizes[1];
    // Identification is packet type 1, setup type 5, both followed by "vorbis".
    if (sizes[0] < 7 || identification[0] != 1 || memcmp(identification + 1, "vorbis", 6) != 0)
        return -1;
    if (setup_length < 7 || setup_header[0] != 5 || memcmp(setup_header + 1, "vorbis", 6) != 0)
        return -1;
    size_t from = writer->used;
    write_bytes(writer, identification, sizes[0]);
    end_csd(setup, writer, from);
    from = writer->used;
    write_bytes(writer, setup_header, setup_length);
    end_csd(setup, writer, from);
    return writer->failed ? -1 : 0;
}

// Opus: csd-0 the OpusHead, csd-1 the codec delay and csd-2 the seek pre-roll, both in ns as
// 64-bit native-order (little-endian on every Android ABI) integers. The decoder discards the
// delay at the stream's start (or a seek to 0) and the pre-roll after any other flush; its
// outputs keep their input's timestamp, so what the core places by timestamp stays in sync.
static int opus_setup(const uint8_t *extra, size_t length, int64_t codec_delay_us, Writer *writer, MediacodecSetup *setup)
{
    if (!extra || length < 19 || memcmp(extra, "OpusHead", 8) != 0)
        return -1;
    uint64_t delay_ns;
    if (codec_delay_us > 0)
        delay_ns = (uint64_t)codec_delay_us * 1000;
    else
        delay_ns = (uint64_t)(extra[10] | extra[11] << 8) * 1000000000ull / 48000;
    size_t from = writer->used;
    write_bytes(writer, extra, length);
    end_csd(setup, writer, from);
    from = writer->used;
    write_u64_little(writer, delay_ns);
    end_csd(setup, writer, from);
    // 80 ms: what the Opus specification asks a decoder to discard after a seek (RFC 7845 4.6),
    // and what WebM muxers write as SeekPreRoll.
    from = writer->used;
    write_u64_little(writer, 80000000ull);
    end_csd(setup, writer, from);
    return writer->failed ? -1 : 0;
}

static int starts_with(const char *codec, const char *prefix)
{
    return strncmp(codec, prefix, strlen(prefix)) == 0;
}

int mediacodec_setup(const char *codec, const uint8_t *extra, size_t extra_length, int64_t codec_delay_us, uint8_t *storage, size_t capacity,
                     MediacodecSetup *setup)
{
    memset(setup, 0, sizeof *setup);
    Writer writer = {storage, capacity, 0, 0};
    if (starts_with(codec, "avc1") || starts_with(codec, "avc3"))
        return avc_setup(extra, extra_length, &writer, setup);
    if (starts_with(codec, "hvc1") || starts_with(codec, "hev1"))
        return hevc_setup(extra, extra_length, &writer, setup);
    if (starts_with(codec, "av01")) {
        // The AV1CodecConfigurationRecord, marker and version 1 first (0x81); optional.
        if (!extra || extra_length == 0)
            return 0;
        if (extra_length < 4 || extra[0] != 0x81)
            return -1;
        write_bytes(&writer, extra, extra_length);
        end_csd(setup, &writer, 0);
        return writer.failed ? -1 : 0;
    }
    if (starts_with(codec, "vp09") || strcmp(codec, "vp9") == 0 || strcmp(codec, "vp9.0") == 0)
        return vp9_setup(extra, extra_length, &writer, setup);
    if (starts_with(codec, "vp8") || starts_with(codec, "vp08") || strcmp(codec, "mp3") == 0)
        return 0;
    if (starts_with(codec, "mp4a")) {
        MediacodecType type;
        if (mediacodec_type(codec, &type) < 0)
            return -1;
        if (strcmp(type.mime, "audio/mpeg") == 0)
            return 0;
        // AAC: the AudioSpecificConfig, at least object type and frequency index (2 bytes).
        if (!extra || extra_length < 2)
            return -1;
        write_bytes(&writer, extra, extra_length);
        end_csd(setup, &writer, 0);
        return writer.failed ? -1 : 0;
    }
    if (strcmp(codec, "opus") == 0)
        return opus_setup(extra, extra_length, codec_delay_us, &writer, setup);
    if (strcmp(codec, "vorbis") == 0)
        return vorbis_setup(extra, extra_length, &writer, setup);
    if (strcmp(codec, "flac") == 0) {
        if (!extra || extra_length < 4 || memcmp(extra, "fLaC", 4) != 0)
            return -1;
        write_bytes(&writer, extra, extra_length);
        end_csd(setup, &writer, 0);
        return writer.failed ? -1 : 0;
    }
    return -1;
}

// ---- samples -----------------------------------------------------------------------------------------

long mediacodec_annexb(const uint8_t *sample, size_t length, uint32_t nal_length_size, uint8_t *output, size_t capacity)
{
    if (nal_length_size != 1 && nal_length_size != 2 && nal_length_size != 4)
        return -1;
    size_t at = 0;
    size_t total = 0;
    while (at < length) {
        if (length - at < nal_length_size)
            return -1;
        size_t size = 0;
        for (uint32_t index = 0; index < nal_length_size; index++)
            size = size << 8 | sample[at + index];
        at += nal_length_size;
        if (size > length - at)
            return -1;
        if (size == 0)
            continue;
        if (output) {
            if (4 + size > capacity - total || total > capacity)
                return -1;
            memcpy(output + total, start_code, 4);
            memcpy(output + total + 4, sample + at, size);
        }
        total += 4 + size;
        at += size;
    }
    return (long)total;
}

// ---- pictures -----------------------------------------------------------------------------------------

int mediacodec_picture_from_color_format(int32_t color_format, uint32_t width, uint32_t height, uint32_t stride, uint32_t slice_height,
                                         MediacodecPicture *picture)
{
    memset(picture, 0, sizeof *picture);
    if (width == 0 || height == 0 || width > 16384 || height > 16384)
        return -1;
    // A codec that leaves them out (0) means the tight values.
    if (stride < width)
        stride = width;
    if (slice_height < height)
        slice_height = height;
    if (stride > 65536 || slice_height > 65536)
        return -1;
    picture->width = width;
    picture->height = height;
    picture->bytes_per_sample = 1;
    picture->planes[0].offset = 0;
    picture->planes[0].column_step = 1;
    picture->planes[0].row_step = (int32_t)stride;
    uint32_t luma_bytes = stride * slice_height;
    if (color_format == 19 || color_format == 20) {
        // COLOR_FormatYUV420Planar / PackedPlanar: Y, then U, then V, chroma rows half as long.
        uint32_t chroma_stride = (stride + 1) / 2;
        uint32_t chroma_rows = (slice_height + 1) / 2;
        picture->planes[1].offset = luma_bytes;
        picture->planes[1].column_step = 1;
        picture->planes[1].row_step = (int32_t)chroma_stride;
        picture->planes[2].offset = luma_bytes + chroma_stride * chroma_rows;
        picture->planes[2].column_step = 1;
        picture->planes[2].row_step = (int32_t)chroma_stride;
        return 0;
    }
    if (color_format == 21 || color_format == 39 || color_format == 0x7FA30C04) {
        // SemiPlanar (NV12), PackedSemiPlanar, and Qualcomm's linear NV12 with rows padded to
        // 128 and the luma plane to 32 rows (the format's stride and slice-height say so).
        picture->planes[1].offset = luma_bytes;
        picture->planes[1].column_step = 2;
        picture->planes[1].row_step = (int32_t)stride;
        picture->planes[2].offset = luma_bytes + 1;
        picture->planes[2].column_step = 2;
        picture->planes[2].row_step = (int32_t)stride;
        return 0;
    }
    return -1;
}

int mediacodec_picture_from_image(const uint8_t *image_data, size_t length, MediacodecPicture *picture)
{
    // MediaImage2: type, plane count, width, height, bit depth, bit depth allocated, then four
    // PlaneInfo {offset, column increment, row increment, horizontal and vertical subsampling},
    // all 32-bit in the device's byte order.
    memset(picture, 0, sizeof *picture);
    uint32_t words[26];
    if (!image_data || length < sizeof words)
        return -1;
    memcpy(words, image_data, sizeof words);
    if (words[0] != 1 || words[1] != 3)
        return -1;  // YUV in three planes only
    if (words[2] == 0 || words[3] == 0 || words[2] > 16384 || words[3] > 16384)
        return -1;
    if (words[5] != 8 && words[5] != 16)
        return -1;
    for (int plane = 0; plane < 3; plane++) {
        const uint32_t *info = &words[6 + plane * 5];
        int32_t column_step = (int32_t)info[1];
        int32_t row_step = (int32_t)info[2];
        uint32_t subsampling = plane == 0 ? 1 : 2;
        if (info[3] != subsampling || info[4] != subsampling)
            return -1;
        if (column_step < 1 || row_step < 1 || column_step > 16 || row_step > (1 << 18))
            return -1;
        picture->planes[plane].offset = info[0];
        picture->planes[plane].column_step = column_step;
        picture->planes[plane].row_step = row_step;
    }
    picture->width = words[2];
    picture->height = words[3];
    picture->bytes_per_sample = words[5] / 8;
    return 0;
}

int mediacodec_picture_to_bgra(const uint8_t *buffer, size_t length, const MediacodecPicture *picture, uint32_t crop_left,
                               uint32_t crop_top, uint32_t crop_width, uint32_t crop_height, int matrix, int full_range, uint8_t *bgra,
                               uint32_t bgra_stride)
{
    if (crop_width == 0 || crop_height == 0 || crop_left > picture->width || crop_width > picture->width - crop_left ||
        crop_top > picture->height || crop_height > picture->height - crop_top)
        return -1;
    if (bgra_stride < crop_width * 4)
        return -1;
    uint32_t sample_bytes = picture->bytes_per_sample;
    if (sample_bytes != 1 && sample_bytes != 2)
        return -1;
    // The furthest byte each plane is read at must lie inside the buffer.
    uint64_t last_x = crop_left + crop_width - 1;
    uint64_t last_y = crop_top + crop_height - 1;
    for (int plane = 0; plane < 3; plane++) {
        const MediacodecPlane *info = &picture->planes[plane];
        uint64_t x = plane == 0 ? last_x : last_x / 2;
        uint64_t y = plane == 0 ? last_y : last_y / 2;
        uint64_t end = (uint64_t)info->offset + y * (uint64_t)info->row_step + x * (uint64_t)info->column_step + sample_bytes;
        if (end > length)
            return -1;
    }
    // Y'CbCr -> R'G'B' from the matrix's Kr and Kb, in 16.16 fixed point. Limited range
    // stretches luma 16-235 and chroma 16-240 to the full 0-255.
    double red_weight = matrix == MEDIACODEC_MATRIX_BT709 ? 0.2126 : matrix == MEDIACODEC_MATRIX_BT2020 ? 0.2627 : 0.299;
    double blue_weight = matrix == MEDIACODEC_MATRIX_BT709 ? 0.0722 : matrix == MEDIACODEC_MATRIX_BT2020 ? 0.0593 : 0.114;
    double green_weight = 1.0 - red_weight - blue_weight;
    double luma_scale = full_range ? 1.0 : 255.0 / 219.0;
    double chroma_scale = full_range ? 1.0 : 255.0 / 224.0;
    int luma_offset = full_range ? 0 : 16;
    int32_t luma_factor = (int32_t)(luma_scale * 65536.0 + 0.5);
    int32_t red_from_cr = (int32_t)(2.0 * (1.0 - red_weight) * chroma_scale * 65536.0 + 0.5);
    int32_t blue_from_cb = (int32_t)(2.0 * (1.0 - blue_weight) * chroma_scale * 65536.0 + 0.5);
    int32_t green_from_cb = (int32_t)(2.0 * blue_weight * (1.0 - blue_weight) / green_weight * chroma_scale * 65536.0 + 0.5);
    int32_t green_from_cr = (int32_t)(2.0 * red_weight * (1.0 - red_weight) / green_weight * chroma_scale * 65536.0 + 0.5);
    // With 16-bit containers the value sits in the high bits (P010): its high byte is the 8-bit sample.
    uint32_t high = sample_bytes - 1;
    const MediacodecPlane *luma = &picture->planes[0];
    const MediacodecPlane *blue = &picture->planes[1];
    const MediacodecPlane *red = &picture->planes[2];
    for (uint32_t row = 0; row < crop_height; row++) {
        uint32_t y = crop_top + row;
        const uint8_t *luma_row = buffer + luma->offset + (size_t)y * (size_t)luma->row_step + high;
        const uint8_t *blue_row = buffer + blue->offset + (size_t)(y / 2) * (size_t)blue->row_step + high;
        const uint8_t *red_row = buffer + red->offset + (size_t)(y / 2) * (size_t)red->row_step + high;
        uint8_t *out = bgra + (size_t)row * bgra_stride;
        for (uint32_t column = 0; column < crop_width; column++) {
            uint32_t x = crop_left + column;
            int32_t luma_term = ((int32_t)luma_row[(size_t)x * (size_t)luma->column_step] - luma_offset) * luma_factor;
            int32_t cb = (int32_t)blue_row[(size_t)(x / 2) * (size_t)blue->column_step] - 128;
            int32_t cr = (int32_t)red_row[(size_t)(x / 2) * (size_t)red->column_step] - 128;
            int32_t r = (luma_term + red_from_cr * cr + 32768) >> 16;
            int32_t g = (luma_term - green_from_cb * cb - green_from_cr * cr + 32768) >> 16;
            int32_t b = (luma_term + blue_from_cb * cb + 32768) >> 16;
            out[column * 4 + 0] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
            out[column * 4 + 1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
            out[column * 4 + 2] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
            out[column * 4 + 3] = 255;
        }
    }
    return 0;
}

// ---- PCM -------------------------------------------------------------------------------------------

static float sample_value(const uint8_t *at, int encoding)
{
    if (encoding == MEDIACODEC_PCM_16BIT) {
        int16_t value = (int16_t)(at[0] | at[1] << 8);
        return (float)value / 32768.0f;
    }
    if (encoding == MEDIACODEC_PCM_8BIT)
        return ((float)at[0] - 128.0f) / 128.0f;
    if (encoding == MEDIACODEC_PCM_FLOAT) {
        float value;
        memcpy(&value, at, sizeof value);
        return value;
    }
    if (encoding == MEDIACODEC_PCM_24BIT_PACKED) {
        int32_t value = (int32_t)((uint32_t)at[0] << 8 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 24) >> 8;
        return (float)value / 8388608.0f;
    }
    int32_t value = (int32_t)((uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24);
    return (float)((double)value / 2147483648.0);
}

// Left and right weights per channel for the layouts Android's decoders emit, in its channel
// order: 3 FL FR FC, 4 FL FR BL BR, 5 FL FR FC BL BR, 6 5.1 (FL FR FC LFE BL BR), 8 7.1 (5.1
// then SL SR). Centre and surrounds at -3 dB, LFE left out. Other counts keep the front pair.
#define MINUS_3DB 0.70710678f
static const float downmix[9][8][2] = {
    [3] = {{1, 0}, {0, 1}, {MINUS_3DB, MINUS_3DB}},
    [4] = {{1, 0}, {0, 1}, {MINUS_3DB, 0}, {0, MINUS_3DB}},
    [5] = {{1, 0}, {0, 1}, {MINUS_3DB, MINUS_3DB}, {MINUS_3DB, 0}, {0, MINUS_3DB}},
    [6] = {{1, 0}, {0, 1}, {MINUS_3DB, MINUS_3DB}, {0, 0}, {MINUS_3DB, 0}, {0, MINUS_3DB}},
    [7] = {{1, 0}, {0, 1}},
    [8] = {{1, 0}, {0, 1}, {MINUS_3DB, MINUS_3DB}, {0, 0}, {MINUS_3DB, 0}, {0, MINUS_3DB}, {MINUS_3DB, 0}, {0, MINUS_3DB}},
};

long mediacodec_pcm_to_float(const uint8_t *bytes, size_t length, int encoding, uint32_t channels, float *output, size_t capacity_frames,
                             uint32_t *output_channels)
{
    size_t sample_bytes;
    if (encoding == MEDIACODEC_PCM_16BIT)
        sample_bytes = 2;
    else if (encoding == MEDIACODEC_PCM_8BIT)
        sample_bytes = 1;
    else if (encoding == MEDIACODEC_PCM_FLOAT || encoding == MEDIACODEC_PCM_32BIT)
        sample_bytes = 4;
    else if (encoding == MEDIACODEC_PCM_24BIT_PACKED)
        sample_bytes = 3;
    else
        return -1;
    if (channels == 0 || channels > 32)
        return -1;
    size_t frames = length / (sample_bytes * channels);
    if (frames > capacity_frames)
        frames = capacity_frames;
    if (channels <= 2) {
        *output_channels = channels;
        for (size_t index = 0; index < frames * channels; index++)
            output[index] = sample_value(bytes + index * sample_bytes, encoding);
        return (long)frames;
    }
    *output_channels = 2;
    // Weights per layout, scaled so the loudest a frame can sum to is full scale.
    float weights[32][2];
    memset(weights, 0, sizeof weights);
    if (channels <= 8) {
        for (uint32_t channel = 0; channel < channels; channel++) {
            weights[channel][0] = downmix[channels][channel][0];
            weights[channel][1] = downmix[channels][channel][1];
        }
    } else {
        weights[0][0] = 1;
        weights[1][1] = 1;
    }
    float left_sum = 0;
    for (uint32_t channel = 0; channel < channels; channel++)
        left_sum += weights[channel][0];
    float scale = left_sum > 0 ? 1.0f / left_sum : 1.0f;
    for (size_t frame = 0; frame < frames; frame++) {
        float left = 0;
        float right = 0;
        const uint8_t *at = bytes + frame * channels * sample_bytes;
        for (uint32_t channel = 0; channel < channels; channel++) {
            float value = sample_value(at + channel * sample_bytes, encoding);
            left += value * weights[channel][0];
            right += value * weights[channel][1];
        }
        output[frame * 2] = left * scale;
        output[frame * 2 + 1] = right * scale;
    }
    return (long)frames;
}
