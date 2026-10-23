// Shared between media.c and the two demuxers; not for the rest of the core.
#ifndef BROWSER_MEDIA_INTERNAL_H
#define BROWSER_MEDIA_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "media.h"

long media_mp4_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                    const MediaDemuxSink *sink);
void media_mp4_reset(MediaDemuxer *demuxer);
long media_webm_feed(MediaDemuxer *demuxer, const uint8_t *bytes, size_t length, uint64_t base_offset, int end_of_input,
                     const MediaDemuxSink *sink);
void media_webm_reset(MediaDemuxer *demuxer);
void media_webm_free(MediaDemuxer *demuxer);

// Codec strings from configuration records (both containers carry the same records).
void media_codec_avc_string(char *output, size_t capacity, const char *prefix, const uint8_t *avcc, size_t length);
void media_codec_hevc_string(char *output, size_t capacity, const char *prefix, const uint8_t *hvcc, size_t length);
void media_codec_av1_string(char *output, size_t capacity, const uint8_t *av1c, size_t length);
// The AudioSpecificConfig's audio object type (2 for AAC-LC), 0 when it is too short.
int media_aac_object_type(const uint8_t *config, size_t length);

#endif
