// The primitives behind crypto.subtle (#148). See webcrypto.h for the surface.
//
// Written for correctness first and checked against published vectors (FIPS 180-4's examples,
// RFC 4231, the GCM spec's test cases) and against OpenSSL's output in tests/test_web_globals.c.
// The constants below were generated, not typed: SHA-2's from the cube and square roots of the
// first primes, the AES S-box from the GF(2^8) inverse and its affine map, and the P-256 domain
// parameters were checked on the curve with n*G = O before they went in.
//
// Sharp edges, said plainly:
//   - AES uses a byte S-box lookup, so its timing depends on the key and data through the cache;
//     GHASH is bit-serial (128 steps per block) and branch-free, but slow: about what a page's
//     few kilobytes need, not bulk encryption.
//   - P-256 scalar multiplication always performs the addition and selects the result with a
//     mask, but the point addition itself branches on the doubling and identity cases, so it is
//     not constant time. A browser handing keys to pages only it can read; this is the remaining
//     gap if that ever changes.
#include "webcrypto.h"

#include <string.h>

// ---- SHA-1, SHA-256, SHA-384, SHA-512 (FIPS 180-4) ---------------------------------------------

static const uint32_t sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};
static const uint32_t sha256_initial[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
};
static const uint64_t sha512_k[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};
static const uint64_t sha512_initial[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
    0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull,
};
static const uint64_t sha384_initial[8] = {
    0xcbbb9d5dc1059ed8ull, 0x629a292a367cd507ull, 0x9159015a3070dd17ull, 0x152fecd8f70e5939ull,
    0x67332667ffc00b31ull, 0x8eb44a8768581511ull, 0xdb0c2e0d64f98fa7ull, 0x47b5481dbefa4fa4ull,
};

static uint32_t rotate_right32(uint32_t value, int count)
{
    return (value >> count) | (value << (32 - count));
}

static uint32_t rotate_left32(uint32_t value, int count)
{
    return (value << count) | (value >> (32 - count));
}

static uint64_t rotate_right64(uint64_t value, int count)
{
    return (value >> count) | (value << (64 - count));
}

static uint32_t load32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

static uint64_t load64(const uint8_t *bytes)
{
    return (uint64_t)load32(bytes) << 32 | load32(bytes + 4);
}

static void store32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 24);
    bytes[1] = (uint8_t)(value >> 16);
    bytes[2] = (uint8_t)(value >> 8);
    bytes[3] = (uint8_t)value;
}

static void store64(uint8_t *bytes, uint64_t value)
{
    store32(bytes, (uint32_t)(value >> 32));
    store32(bytes + 4, (uint32_t)value);
}

size_t webcrypto_hash_bytes(WebCryptoHash hash)
{
    switch (hash) {
    case WEBCRYPTO_SHA1:
        return 20;
    case WEBCRYPTO_SHA256:
        return 32;
    case WEBCRYPTO_SHA384:
        return 48;
    case WEBCRYPTO_SHA512:
        return 64;
    }
    return 0;
}

size_t webcrypto_hash_block_bytes(WebCryptoHash hash)
{
    return hash == WEBCRYPTO_SHA384 || hash == WEBCRYPTO_SHA512 ? 128 : 64;
}

static void sha1_block(uint32_t *state, const uint8_t *block)
{
    uint32_t words[80];
    for (int index = 0; index < 16; index++)
        words[index] = load32(block + 4 * index);
    for (int index = 16; index < 80; index++)
        words[index] = rotate_left32(words[index - 3] ^ words[index - 8] ^ words[index - 14] ^ words[index - 16], 1);
    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];
    for (int index = 0; index < 80; index++) {
        uint32_t mixed;
        uint32_t constant;
        if (index < 20) {
            mixed = (b & c) | (~b & d);
            constant = 0x5a827999u;
        } else if (index < 40) {
            mixed = b ^ c ^ d;
            constant = 0x6ed9eba1u;
        } else if (index < 60) {
            mixed = (b & c) | (b & d) | (c & d);
            constant = 0x8f1bbcdcu;
        } else {
            mixed = b ^ c ^ d;
            constant = 0xca62c1d6u;
        }
        uint32_t next = rotate_left32(a, 5) + mixed + e + constant + words[index];
        e = d;
        d = c;
        c = rotate_left32(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static void sha256_block(uint32_t *state, const uint8_t *block)
{
    uint32_t words[64];
    for (int index = 0; index < 16; index++)
        words[index] = load32(block + 4 * index);
    for (int index = 16; index < 64; index++) {
        uint32_t s0 = rotate_right32(words[index - 15], 7) ^ rotate_right32(words[index - 15], 18) ^ (words[index - 15] >> 3);
        uint32_t s1 = rotate_right32(words[index - 2], 17) ^ rotate_right32(words[index - 2], 19) ^ (words[index - 2] >> 10);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }
    uint32_t work[8];
    memcpy(work, state, sizeof work);
    for (int index = 0; index < 64; index++) {
        uint32_t sum1 = rotate_right32(work[4], 6) ^ rotate_right32(work[4], 11) ^ rotate_right32(work[4], 25);
        uint32_t choose = (work[4] & work[5]) ^ (~work[4] & work[6]);
        uint32_t first = work[7] + sum1 + choose + sha256_k[index] + words[index];
        uint32_t sum0 = rotate_right32(work[0], 2) ^ rotate_right32(work[0], 13) ^ rotate_right32(work[0], 22);
        uint32_t majority = (work[0] & work[1]) ^ (work[0] & work[2]) ^ (work[1] & work[2]);
        uint32_t second = sum0 + majority;
        memmove(work + 1, work, 7 * sizeof work[0]);
        work[4] += first;
        work[0] = first + second;
    }
    for (int index = 0; index < 8; index++)
        state[index] += work[index];
}

static void sha512_block(uint64_t *state, const uint8_t *block)
{
    uint64_t words[80];
    for (int index = 0; index < 16; index++)
        words[index] = load64(block + 8 * index);
    for (int index = 16; index < 80; index++) {
        uint64_t s0 = rotate_right64(words[index - 15], 1) ^ rotate_right64(words[index - 15], 8) ^ (words[index - 15] >> 7);
        uint64_t s1 = rotate_right64(words[index - 2], 19) ^ rotate_right64(words[index - 2], 61) ^ (words[index - 2] >> 6);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }
    uint64_t work[8];
    memcpy(work, state, sizeof work);
    for (int index = 0; index < 80; index++) {
        uint64_t sum1 = rotate_right64(work[4], 14) ^ rotate_right64(work[4], 18) ^ rotate_right64(work[4], 41);
        uint64_t choose = (work[4] & work[5]) ^ (~work[4] & work[6]);
        uint64_t first = work[7] + sum1 + choose + sha512_k[index] + words[index];
        uint64_t sum0 = rotate_right64(work[0], 28) ^ rotate_right64(work[0], 34) ^ rotate_right64(work[0], 39);
        uint64_t majority = (work[0] & work[1]) ^ (work[0] & work[2]) ^ (work[1] & work[2]);
        uint64_t second = sum0 + majority;
        memmove(work + 1, work, 7 * sizeof work[0]);
        work[4] += first;
        work[0] = first + second;
    }
    for (int index = 0; index < 8; index++)
        state[index] += work[index];
}

static void hash_block(WebCryptoHashState *state, const uint8_t *block)
{
    switch (state->hash) {
    case WEBCRYPTO_SHA1:
        sha1_block(state->state32, block);
        break;
    case WEBCRYPTO_SHA256:
        sha256_block(state->state32, block);
        break;
    case WEBCRYPTO_SHA384:
    case WEBCRYPTO_SHA512:
        sha512_block(state->state64, block);
        break;
    }
}

void webcrypto_hash_begin(WebCryptoHashState *state, WebCryptoHash hash)
{
    static const uint32_t sha1_initial[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    memset(state, 0, sizeof *state);
    state->hash = hash;
    if (hash == WEBCRYPTO_SHA1)
        memcpy(state->state32, sha1_initial, sizeof sha1_initial);
    else if (hash == WEBCRYPTO_SHA256)
        memcpy(state->state32, sha256_initial, sizeof sha256_initial);
    else if (hash == WEBCRYPTO_SHA384)
        memcpy(state->state64, sha384_initial, sizeof sha384_initial);
    else
        memcpy(state->state64, sha512_initial, sizeof sha512_initial);
}

void webcrypto_hash_add(WebCryptoHashState *state, const uint8_t *data, size_t length)
{
    size_t block_bytes = webcrypto_hash_block_bytes(state->hash);
    uint64_t before = state->length_low;
    state->length_low += length;
    if (state->length_low < before)
        state->length_high++;
    while (length > 0) {
        size_t take = block_bytes - state->block_used;
        if (take > length)
            take = length;
        memcpy(state->block + state->block_used, data, take);
        state->block_used += take;
        data += take;
        length -= take;
        if (state->block_used == block_bytes) {
            hash_block(state, state->block);
            state->block_used = 0;
        }
    }
}

void webcrypto_hash_end(WebCryptoHashState *state, uint8_t *out)
{
    size_t block_bytes = webcrypto_hash_block_bytes(state->hash);
    // The length field is the message length in bits: 64 bits for SHA-1/256, 128 for SHA-384/512.
    size_t length_bytes = block_bytes == 128 ? 16 : 8;
    uint64_t bits_low = state->length_low << 3;
    uint64_t bits_high = state->length_high << 3 | state->length_low >> 61;
    state->block[state->block_used++] = 0x80;
    if (state->block_used > block_bytes - length_bytes) {
        memset(state->block + state->block_used, 0, block_bytes - state->block_used);
        hash_block(state, state->block);
        state->block_used = 0;
    }
    memset(state->block + state->block_used, 0, block_bytes - state->block_used);
    if (length_bytes == 16)
        store64(state->block + block_bytes - 16, bits_high);
    store64(state->block + block_bytes - 8, bits_low);
    hash_block(state, state->block);
    size_t out_bytes = webcrypto_hash_bytes(state->hash);
    if (state->hash == WEBCRYPTO_SHA1 || state->hash == WEBCRYPTO_SHA256) {
        for (size_t index = 0; index < out_bytes / 4; index++)
            store32(out + 4 * index, state->state32[index]);
    } else {
        for (size_t index = 0; index < out_bytes / 8; index++)
            store64(out + 8 * index, state->state64[index]);
    }
    memset(state, 0, sizeof *state);
}

void webcrypto_digest(WebCryptoHash hash, const uint8_t *data, size_t length, uint8_t *out)
{
    WebCryptoHashState state;
    webcrypto_hash_begin(&state, hash);
    webcrypto_hash_add(&state, data, length);
    webcrypto_hash_end(&state, out);
}

// ---- HMAC (RFC 2104) --------------------------------------------------------------------------

void webcrypto_hmac(WebCryptoHash hash, const uint8_t *key, size_t key_length, const uint8_t *data, size_t length, uint8_t *out)
{
    size_t block_bytes = webcrypto_hash_block_bytes(hash);
    size_t hash_bytes = webcrypto_hash_bytes(hash);
    uint8_t padded[WEBCRYPTO_BLOCK_MAXIMUM_BYTES];
    memset(padded, 0, sizeof padded);
    if (key_length > block_bytes)
        webcrypto_digest(hash, key, key_length, padded);
    else if (key_length > 0)
        memcpy(padded, key, key_length);
    uint8_t pad[WEBCRYPTO_BLOCK_MAXIMUM_BYTES];
    uint8_t inner[WEBCRYPTO_HASH_MAXIMUM_BYTES];
    WebCryptoHashState state;
    for (size_t index = 0; index < block_bytes; index++)
        pad[index] = padded[index] ^ 0x36;
    webcrypto_hash_begin(&state, hash);
    webcrypto_hash_add(&state, pad, block_bytes);
    webcrypto_hash_add(&state, data, length);
    webcrypto_hash_end(&state, inner);
    for (size_t index = 0; index < block_bytes; index++)
        pad[index] = padded[index] ^ 0x5c;
    webcrypto_hash_begin(&state, hash);
    webcrypto_hash_add(&state, pad, block_bytes);
    webcrypto_hash_add(&state, inner, hash_bytes);
    webcrypto_hash_end(&state, out);
    memset(padded, 0, sizeof padded);
    memset(pad, 0, sizeof pad);
}

// ---- AES (FIPS 197) and GCM (SP 800-38D) ------------------------------------------------------

static const uint8_t aes_sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

typedef struct {
    int rounds;
    uint8_t round_keys[240];
} AesKey;

static void aes_expand(AesKey *aes, const uint8_t *key, size_t key_length)
{
    int words = (int)(key_length / 4);
    aes->rounds = words + 6;
    int total = 4 * (aes->rounds + 1);
    memcpy(aes->round_keys, key, key_length);
    uint8_t round_constant = 1;
    for (int index = words; index < total; index++) {
        uint8_t temporary[4];
        memcpy(temporary, aes->round_keys + 4 * (index - 1), 4);
        if (index % words == 0) {
            uint8_t first = temporary[0];
            temporary[0] = (uint8_t)(aes_sbox[temporary[1]] ^ round_constant);
            temporary[1] = aes_sbox[temporary[2]];
            temporary[2] = aes_sbox[temporary[3]];
            temporary[3] = aes_sbox[first];
            round_constant = (uint8_t)(round_constant << 1 ^ (round_constant & 0x80 ? 0x1b : 0));
        } else if (words > 6 && index % words == 4) {
            for (int byte = 0; byte < 4; byte++)
                temporary[byte] = aes_sbox[temporary[byte]];
        }
        for (int byte = 0; byte < 4; byte++)
            aes->round_keys[4 * index + byte] = aes->round_keys[4 * (index - words) + byte] ^ temporary[byte];
    }
}

static uint8_t times_two(uint8_t value)
{
    return (uint8_t)(value << 1 ^ (value & 0x80 ? 0x1b : 0));
}

static void aes_encrypt_block(const AesKey *aes, const uint8_t *in, uint8_t *out)
{
    uint8_t state[16];
    for (int index = 0; index < 16; index++)
        state[index] = in[index] ^ aes->round_keys[index];
    for (int round = 1; round <= aes->rounds; round++) {
        // SubBytes and ShiftRows together: byte (row r, column c) comes from column c + r.
        uint8_t shifted[16];
        for (int column = 0; column < 4; column++) {
            for (int row = 0; row < 4; row++)
                shifted[4 * column + row] = aes_sbox[state[4 * ((column + row) % 4) + row]];
        }
        if (round != aes->rounds) {
            for (int column = 0; column < 4; column++) {
                uint8_t *word = shifted + 4 * column;
                uint8_t all = word[0] ^ word[1] ^ word[2] ^ word[3];
                uint8_t first = word[0];
                word[0] ^= all ^ times_two(word[0] ^ word[1]);
                word[1] ^= all ^ times_two(word[1] ^ word[2]);
                word[2] ^= all ^ times_two(word[2] ^ word[3]);
                word[3] ^= all ^ times_two(word[3] ^ first);
            }
        }
        for (int index = 0; index < 16; index++)
            state[index] = shifted[index] ^ aes->round_keys[16 * round + index];
    }
    memcpy(out, state, 16);
}

// GF(2^128) multiply in GCM's bit order (SP 800-38D, algorithm 1): x = x * y.
static void gcm_multiply(uint8_t *x, const uint8_t *y)
{
    uint64_t z_high = 0;
    uint64_t z_low = 0;
    uint64_t v_high = load64(y);
    uint64_t v_low = load64(y + 8);
    for (int bit = 0; bit < 128; bit++) {
        uint64_t take = (uint64_t)0 - ((x[bit / 8] >> (7 - bit % 8)) & 1);
        z_high ^= v_high & take;
        z_low ^= v_low & take;
        uint64_t reduce = (uint64_t)0 - (v_low & 1);
        v_low = v_low >> 1 | v_high << 63;
        v_high = v_high >> 1 ^ (0xe100000000000000ull & reduce);
    }
    store64(x, z_high);
    store64(x + 8, z_low);
}

static void ghash_add(uint8_t *tag, const uint8_t *h, const uint8_t *data, size_t length)
{
    while (length > 0) {
        size_t take = length < 16 ? length : 16;
        for (size_t index = 0; index < take; index++)
            tag[index] ^= data[index];
        gcm_multiply(tag, h);
        data += take;
        length -= take;
    }
}

static void gcm_counter_increment(uint8_t *counter)
{
    for (int index = 15; index >= 12; index--) {
        if (++counter[index] != 0)
            break;
    }
}

static void gcm_crypt(const AesKey *aes, const uint8_t *first_counter, const uint8_t *in, size_t length, uint8_t *out)
{
    uint8_t counter[16];
    uint8_t stream[16];
    memcpy(counter, first_counter, 16);
    for (size_t offset = 0; offset < length; offset += 16) {
        gcm_counter_increment(counter);
        aes_encrypt_block(aes, counter, stream);
        size_t take = length - offset < 16 ? length - offset : 16;
        for (size_t index = 0; index < take; index++)
            out[offset + index] = in[offset + index] ^ stream[index];
    }
}

// The tag over additional data and ciphertext; also returns J0 and H for the caller.
static void gcm_tag(const AesKey *aes, const uint8_t *iv, size_t iv_length, const uint8_t *additional, size_t additional_length,
                    const uint8_t *cipher, size_t length, uint8_t *j0, uint8_t *tag)
{
    uint8_t h[16];
    uint8_t zero[16];
    memset(zero, 0, sizeof zero);
    aes_encrypt_block(aes, zero, h);
    if (iv_length == 12) {
        memcpy(j0, iv, 12);
        j0[12] = 0;
        j0[13] = 0;
        j0[14] = 0;
        j0[15] = 1;
    } else {
        uint8_t lengths[16];
        memset(j0, 0, 16);
        ghash_add(j0, h, iv, iv_length);
        memset(lengths, 0, 8);
        store64(lengths + 8, (uint64_t)iv_length * 8);
        ghash_add(j0, h, lengths, 16);
    }
    uint8_t lengths[16];
    store64(lengths, (uint64_t)additional_length * 8);
    store64(lengths + 8, (uint64_t)length * 8);
    uint8_t sum[16];
    memset(sum, 0, sizeof sum);
    ghash_add(sum, h, additional, additional_length);
    ghash_add(sum, h, cipher, length);
    ghash_add(sum, h, lengths, 16);
    uint8_t mask[16];
    aes_encrypt_block(aes, j0, mask);
    for (int index = 0; index < 16; index++)
        tag[index] = sum[index] ^ mask[index];
}

int webcrypto_aes_gcm_encrypt(const uint8_t *key, size_t key_length, const uint8_t *iv, size_t iv_length, const uint8_t *additional,
                              size_t additional_length, const uint8_t *plain, size_t length, size_t tag_length, uint8_t *out)
{
    if ((key_length != 16 && key_length != 24 && key_length != 32) || iv_length == 0 || tag_length < 4 || tag_length > 16)
        return -1;
    AesKey aes;
    aes_expand(&aes, key, key_length);
    uint8_t j0[16];
    uint8_t tag[16];
    // J0 does not depend on the data; work it out first so the counter starts right.
    gcm_tag(&aes, iv, iv_length, NULL, 0, NULL, 0, j0, tag);
    gcm_crypt(&aes, j0, plain, length, out);
    gcm_tag(&aes, iv, iv_length, additional, additional_length, out, length, j0, tag);
    memcpy(out + length, tag, tag_length);
    memset(&aes, 0, sizeof aes);
    return 0;
}

int webcrypto_aes_gcm_decrypt(const uint8_t *key, size_t key_length, const uint8_t *iv, size_t iv_length, const uint8_t *additional,
                              size_t additional_length, const uint8_t *sealed, size_t sealed_length, size_t tag_length, uint8_t *out)
{
    if ((key_length != 16 && key_length != 24 && key_length != 32) || iv_length == 0 || tag_length < 4 || tag_length > 16 ||
        sealed_length < tag_length)
        return -1;
    size_t length = sealed_length - tag_length;
    AesKey aes;
    aes_expand(&aes, key, key_length);
    uint8_t j0[16];
    uint8_t tag[16];
    gcm_tag(&aes, iv, iv_length, additional, additional_length, sealed, length, j0, tag);
    uint8_t difference = 0;
    for (size_t index = 0; index < tag_length; index++)
        difference |= tag[index] ^ sealed[length + index];
    if (difference != 0) {
        memset(&aes, 0, sizeof aes);
        return -1;
    }
    gcm_crypt(&aes, j0, sealed, length, out);
    memset(&aes, 0, sizeof aes);
    return 0;
}

// ---- P-256 (SEC 2, FIPS 186-4 D.1.2.3) --------------------------------------------------------
//
// Field elements are 8 little-endian 32-bit limbs in Montgomery form (a * 2^256 mod p). p's low
// limb is 0xffffffff, so -p^-1 mod 2^32 is 1 and the reduction needs no multiply for it.

typedef struct {
    uint32_t limb[8];
} Field;

typedef struct {
    Field x;
    Field y;
    Field z;  // Jacobian: (X/Z^2, Y/Z^3); z == 0 is the identity
} Point;

static const Field field_prime = {{0xffffffffu, 0xffffffffu, 0xffffffffu, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000001u, 0xffffffffu}};
static const Field field_r_squared = {{0x00000003u, 0x00000000u, 0xffffffffu, 0xfffffffbu, 0xfffffffeu, 0xffffffffu, 0xfffffffdu, 0x00000004u}};
static const Field group_order = {{0xfc632551u, 0xf3b9cac2u, 0xa7179e84u, 0xbce6faadu, 0xffffffffu, 0xffffffffu, 0x00000000u, 0xffffffffu}};
static const uint8_t curve_b[32] = {0x5a, 0xc6, 0x35, 0xd8, 0xaa, 0x3a, 0x93, 0xe7, 0xb3, 0xeb, 0xbd, 0x55, 0x76, 0x98, 0x86, 0xbc,
                                    0x65, 0x1d, 0x06, 0xb0, 0xcc, 0x53, 0xb0, 0xf6, 0x3b, 0xce, 0x3c, 0x3e, 0x27, 0xd2, 0x60, 0x4b};
static const uint8_t generator[65] = {0x04, 0x6b, 0x17, 0xd1, 0xf2, 0xe1, 0x2c, 0x42, 0x47, 0xf8, 0xbc, 0xe6, 0xe5, 0x63, 0xa4, 0x40,
                                      0xf2, 0x77, 0x03, 0x7d, 0x81, 0x2d, 0xeb, 0x33, 0xa0, 0xf4, 0xa1, 0x39, 0x45, 0xd8, 0x98, 0xc2,
                                      0x96, 0x4f, 0xe3, 0x42, 0xe2, 0xfe, 0x1a, 0x7f, 0x9b, 0x8e, 0xe7, 0xeb, 0x4a, 0x7c, 0x0f, 0x9e,
                                      0x16, 0x2b, 0xce, 0x33, 0x57, 0x6b, 0x31, 0x5e, 0xce, 0xcb, 0xb6, 0x40, 0x68, 0x37, 0xbf, 0x51, 0xf5};

// a - b over 256 bits; returns the borrow (0 or 1).
static uint32_t subtract_256(uint32_t *result, const uint32_t *a, const uint32_t *b)
{
    uint64_t borrow = 0;
    for (int index = 0; index < 8; index++) {
        uint64_t difference = (uint64_t)a[index] - b[index] - borrow;
        result[index] = (uint32_t)difference;
        borrow = (difference >> 32) & 1;
    }
    return (uint32_t)borrow;
}

// a < b over 256 bits, both plain integers.
static int less_than_256(const uint32_t *a, const uint32_t *b)
{
    uint32_t scratch[8];
    return subtract_256(scratch, a, b) != 0;
}

static void field_add(Field *result, const Field *a, const Field *b)
{
    uint32_t sum[8];
    uint64_t carry = 0;
    for (int index = 0; index < 8; index++) {
        uint64_t total = (uint64_t)a->limb[index] + b->limb[index] + carry;
        sum[index] = (uint32_t)total;
        carry = total >> 32;
    }
    uint32_t reduced[8];
    uint32_t borrow = subtract_256(reduced, sum, field_prime.limb);
    // Keep the subtraction unless it borrowed and the sum had no carry out.
    uint32_t keep_sum = (uint32_t)0 - (borrow & (uint32_t)(carry ^ 1));
    for (int index = 0; index < 8; index++)
        result->limb[index] = (sum[index] & keep_sum) | (reduced[index] & ~keep_sum);
}

static void field_subtract(Field *result, const Field *a, const Field *b)
{
    uint32_t difference[8];
    uint32_t borrow = subtract_256(difference, a->limb, b->limb);
    uint32_t mask = (uint32_t)0 - borrow;
    uint64_t carry = 0;
    for (int index = 0; index < 8; index++) {
        uint64_t total = (uint64_t)difference[index] + (field_prime.limb[index] & mask) + carry;
        result->limb[index] = (uint32_t)total;
        carry = total >> 32;
    }
}

// Montgomery multiplication (CIOS): a * b / 2^256 mod p.
static void field_multiply(Field *result, const Field *a, const Field *b)
{
    uint32_t t[10];
    memset(t, 0, sizeof t);
    for (int i = 0; i < 8; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < 8; j++) {
            uint64_t product = (uint64_t)a->limb[j] * b->limb[i] + t[j] + carry;
            t[j] = (uint32_t)product;
            carry = product >> 32;
        }
        uint64_t top = (uint64_t)t[8] + carry;
        t[8] = (uint32_t)top;
        t[9] = (uint32_t)(top >> 32);
        uint32_t m = t[0];  // t[0] * (-p^-1 mod 2^32), and that inverse is 1
        carry = ((uint64_t)m * field_prime.limb[0] + t[0]) >> 32;
        for (int j = 1; j < 8; j++) {
            uint64_t product = (uint64_t)m * field_prime.limb[j] + t[j] + carry;
            t[j - 1] = (uint32_t)product;
            carry = product >> 32;
        }
        top = (uint64_t)t[8] + carry;
        t[7] = (uint32_t)top;
        t[8] = t[9] + (uint32_t)(top >> 32);
    }
    uint32_t reduced[8];
    uint32_t borrow = subtract_256(reduced, t, field_prime.limb);
    uint32_t keep_t = (uint32_t)0 - (borrow & (uint32_t)(t[8] ^ 1));
    for (int index = 0; index < 8; index++)
        result->limb[index] = (t[index] & keep_t) | (reduced[index] & ~keep_t);
}

static void field_from_bytes(Field *result, const uint8_t *bytes)
{
    Field plain;
    for (int index = 0; index < 8; index++)
        plain.limb[index] = load32(bytes + 4 * (7 - index));
    field_multiply(result, &plain, &field_r_squared);
}

static void field_to_bytes(uint8_t *bytes, const Field *value)
{
    Field one;
    memset(&one, 0, sizeof one);
    one.limb[0] = 1;
    Field plain;
    field_multiply(&plain, value, &one);
    for (int index = 0; index < 8; index++)
        store32(bytes + 4 * (7 - index), plain.limb[index]);
}

static int field_is_zero(const Field *value)
{
    uint32_t any = 0;
    for (int index = 0; index < 8; index++)
        any |= value->limb[index];
    return any == 0;
}

static int field_equal(const Field *a, const Field *b)
{
    uint32_t any = 0;
    for (int index = 0; index < 8; index++)
        any |= a->limb[index] ^ b->limb[index];
    return any == 0;
}

// a^(p-2): the inverse by Fermat. The exponent is public, so the branches on its bits are fine.
static void field_invert(Field *result, const Field *value)
{
    uint32_t exponent[8];
    memcpy(exponent, field_prime.limb, sizeof exponent);
    exponent[0] -= 2;
    Field accumulator;
    field_from_bytes(&accumulator, (const uint8_t[32]){[31] = 1});
    for (int bit = 255; bit >= 0; bit--) {
        field_multiply(&accumulator, &accumulator, &accumulator);
        if ((exponent[bit / 32] >> (bit % 32)) & 1)
            field_multiply(&accumulator, &accumulator, value);
    }
    *result = accumulator;
}

// dbl-2001-b for a = -3.
static void point_double(Point *result, const Point *point)
{
    if (field_is_zero(&point->z)) {
        *result = *point;
        return;
    }
    Field delta;
    Field gamma;
    Field beta;
    Field alpha;
    Field t1;
    Field t2;
    field_multiply(&delta, &point->z, &point->z);
    field_multiply(&gamma, &point->y, &point->y);
    field_multiply(&beta, &point->x, &gamma);
    field_subtract(&t1, &point->x, &delta);
    field_add(&t2, &point->x, &delta);
    field_multiply(&alpha, &t1, &t2);
    field_add(&t1, &alpha, &alpha);
    field_add(&alpha, &t1, &alpha);
    Point out;
    // Z3 = (Y + Z)^2 - gamma - delta
    field_add(&t1, &point->y, &point->z);
    field_multiply(&out.z, &t1, &t1);
    field_subtract(&out.z, &out.z, &gamma);
    field_subtract(&out.z, &out.z, &delta);
    // X3 = alpha^2 - 8 beta
    Field beta4;
    field_add(&beta4, &beta, &beta);
    field_add(&beta4, &beta4, &beta4);
    Field beta8;
    field_add(&beta8, &beta4, &beta4);
    field_multiply(&out.x, &alpha, &alpha);
    field_subtract(&out.x, &out.x, &beta8);
    // Y3 = alpha (4 beta - X3) - 8 gamma^2
    field_subtract(&t1, &beta4, &out.x);
    field_multiply(&out.y, &alpha, &t1);
    field_multiply(&t2, &gamma, &gamma);
    field_add(&t2, &t2, &t2);
    field_add(&t2, &t2, &t2);
    field_add(&t2, &t2, &t2);
    field_subtract(&out.y, &out.y, &t2);
    *result = out;
}

// add-2007-bl, with the cases it does not cover handled by branches (see the top of the file).
static void point_add(Point *result, const Point *a, const Point *b)
{
    if (field_is_zero(&a->z)) {
        *result = *b;
        return;
    }
    if (field_is_zero(&b->z)) {
        *result = *a;
        return;
    }
    Field z1z1;
    Field z2z2;
    Field u1;
    Field u2;
    Field s1;
    Field s2;
    Field t;
    field_multiply(&z1z1, &a->z, &a->z);
    field_multiply(&z2z2, &b->z, &b->z);
    field_multiply(&u1, &a->x, &z2z2);
    field_multiply(&u2, &b->x, &z1z1);
    field_multiply(&t, &b->z, &z2z2);
    field_multiply(&s1, &a->y, &t);
    field_multiply(&t, &a->z, &z1z1);
    field_multiply(&s2, &b->y, &t);
    Field h;
    Field r;
    field_subtract(&h, &u2, &u1);
    field_subtract(&r, &s2, &s1);
    if (field_is_zero(&h)) {
        if (field_is_zero(&r)) {
            point_double(result, a);
        } else {
            memset(result, 0, sizeof *result);
        }
        return;
    }
    field_add(&r, &r, &r);
    Field i;
    field_add(&i, &h, &h);
    field_multiply(&i, &i, &i);
    Field j;
    field_multiply(&j, &h, &i);
    Field v;
    field_multiply(&v, &u1, &i);
    Point out;
    field_multiply(&out.x, &r, &r);
    field_subtract(&out.x, &out.x, &j);
    field_subtract(&out.x, &out.x, &v);
    field_subtract(&out.x, &out.x, &v);
    field_subtract(&t, &v, &out.x);
    field_multiply(&out.y, &r, &t);
    field_multiply(&t, &s1, &j);
    field_add(&t, &t, &t);
    field_subtract(&out.y, &out.y, &t);
    field_add(&t, &a->z, &b->z);
    field_multiply(&t, &t, &t);
    field_subtract(&t, &t, &z1z1);
    field_subtract(&t, &t, &z2z2);
    field_multiply(&out.z, &t, &h);
    *result = out;
}

static void point_select(Point *result, const Point *candidate, uint32_t take)
{
    uint32_t mask = (uint32_t)0 - take;
    uint32_t *out = (uint32_t *)result;
    const uint32_t *in = (const uint32_t *)candidate;
    for (size_t index = 0; index < sizeof *result / sizeof(uint32_t); index++)
        out[index] = (out[index] & ~mask) | (in[index] & mask);
}

static void point_multiply(Point *result, const uint8_t scalar[32], const Point *point)
{
    Point accumulator;
    memset(&accumulator, 0, sizeof accumulator);
    for (int bit = 255; bit >= 0; bit--) {
        point_double(&accumulator, &accumulator);
        Point sum;
        point_add(&sum, &accumulator, point);
        point_select(&accumulator, &sum, (uint32_t)(scalar[31 - bit / 8] >> (bit % 8)) & 1);
    }
    *result = accumulator;
}

// Uncompressed point -> Jacobian with Z = 1; -1 when off the curve or not reduced.
static int point_from_bytes(Point *result, const uint8_t bytes[65])
{
    if (bytes[0] != 0x04)
        return -1;
    uint32_t x_plain[8];
    uint32_t y_plain[8];
    for (int index = 0; index < 8; index++) {
        x_plain[index] = load32(bytes + 1 + 4 * (7 - index));
        y_plain[index] = load32(bytes + 33 + 4 * (7 - index));
    }
    if (!less_than_256(x_plain, field_prime.limb) || !less_than_256(y_plain, field_prime.limb))
        return -1;
    field_from_bytes(&result->x, bytes + 1);
    field_from_bytes(&result->y, bytes + 33);
    field_from_bytes(&result->z, (const uint8_t[32]){[31] = 1});
    // y^2 = x^3 - 3x + b
    Field left;
    Field right;
    Field t;
    Field b;
    field_multiply(&left, &result->y, &result->y);
    field_multiply(&right, &result->x, &result->x);
    field_multiply(&right, &right, &result->x);
    field_add(&t, &result->x, &result->x);
    field_add(&t, &t, &result->x);
    field_subtract(&right, &right, &t);
    field_from_bytes(&b, curve_b);
    field_add(&right, &right, &b);
    return field_equal(&left, &right) ? 0 : -1;
}

static int point_to_bytes(uint8_t bytes[65], const Point *point)
{
    if (field_is_zero(&point->z))
        return -1;
    Field inverse;
    Field inverse2;
    Field coordinate;
    field_invert(&inverse, &point->z);
    field_multiply(&inverse2, &inverse, &inverse);
    bytes[0] = 0x04;
    field_multiply(&coordinate, &point->x, &inverse2);
    field_to_bytes(bytes + 1, &coordinate);
    field_multiply(&inverse2, &inverse2, &inverse);
    field_multiply(&coordinate, &point->y, &inverse2);
    field_to_bytes(bytes + 33, &coordinate);
    return 0;
}

int webcrypto_p256_check_private(const uint8_t private_key[32])
{
    uint32_t scalar[8];
    uint32_t any = 0;
    for (int index = 0; index < 8; index++) {
        scalar[index] = load32(private_key + 4 * (7 - index));
        any |= scalar[index];
    }
    return any != 0 && less_than_256(scalar, group_order.limb) ? 0 : -1;
}

int webcrypto_p256_check_public(const uint8_t point[65])
{
    Point decoded;
    return point_from_bytes(&decoded, point);
}

int webcrypto_p256_public_key(const uint8_t private_key[32], uint8_t public_out[65])
{
    if (webcrypto_p256_check_private(private_key) != 0)
        return -1;
    Point base;
    Point product;
    point_from_bytes(&base, generator);
    point_multiply(&product, private_key, &base);
    return point_to_bytes(public_out, &product);
}

int webcrypto_p256_ecdh(const uint8_t private_key[32], const uint8_t peer_public[65], uint8_t shared_x[32])
{
    if (webcrypto_p256_check_private(private_key) != 0)
        return -1;
    Point peer;
    if (point_from_bytes(&peer, peer_public) != 0)
        return -1;
    Point product;
    point_multiply(&product, private_key, &peer);
    uint8_t encoded[65];
    if (point_to_bytes(encoded, &product) != 0)
        return -1;
    memcpy(shared_x, encoded + 1, 32);
    return 0;
}
