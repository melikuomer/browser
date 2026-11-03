// The primitives behind crypto.subtle (#148): SHA-1/256/384/512, HMAC, AES-GCM and ECDH on
// P-256, in plain C so every skin (Android, Windows, Linux, macOS) runs the same code with no
// system library. Pure functions over byte buffers; the Web Cryptography API's algorithm
// normalization, key objects and promises are src/js/webcrypto.js, and the natives that join
// the two are in js_web.c.
#ifndef WEBCRYPTO_H
#define WEBCRYPTO_H

#include <stddef.h>
#include <stdint.h>

typedef enum { WEBCRYPTO_SHA1, WEBCRYPTO_SHA256, WEBCRYPTO_SHA384, WEBCRYPTO_SHA512 } WebCryptoHash;

#define WEBCRYPTO_HASH_MAXIMUM_BYTES 64
#define WEBCRYPTO_BLOCK_MAXIMUM_BYTES 128

typedef struct {
    WebCryptoHash hash;
    uint64_t length_low;   // message bytes so far (SHA-512's 128-bit length: the high half is
    uint64_t length_high;  // only reached past 2^64 bytes, kept for exactness)
    uint32_t state32[8];
    uint64_t state64[8];
    uint8_t block[WEBCRYPTO_BLOCK_MAXIMUM_BYTES];
    size_t block_used;
} WebCryptoHashState;

size_t webcrypto_hash_bytes(WebCryptoHash hash);
size_t webcrypto_hash_block_bytes(WebCryptoHash hash);
void webcrypto_hash_begin(WebCryptoHashState *state, WebCryptoHash hash);
void webcrypto_hash_add(WebCryptoHashState *state, const uint8_t *data, size_t length);
void webcrypto_hash_end(WebCryptoHashState *state, uint8_t *out);
void webcrypto_digest(WebCryptoHash hash, const uint8_t *data, size_t length, uint8_t *out);

// HMAC (RFC 2104) with any key length; out gets webcrypto_hash_bytes(hash) bytes.
void webcrypto_hmac(WebCryptoHash hash, const uint8_t *key, size_t key_length, const uint8_t *data, size_t length, uint8_t *out);

// AES-GCM (NIST SP 800-38D). key_length 16, 24 or 32; any IV length (12 is the fast path the
// standard recommends; others go through GHASH as it says); tag_length 4..16 bytes.
// Encrypt writes length bytes of ciphertext to out and the tag after them. Decrypt takes the
// ciphertext with its tag at the end and returns -1, writing nothing useful, when the tag does
// not match.
int webcrypto_aes_gcm_encrypt(const uint8_t *key, size_t key_length, const uint8_t *iv, size_t iv_length, const uint8_t *additional,
                              size_t additional_length, const uint8_t *plain, size_t length, size_t tag_length, uint8_t *out);
int webcrypto_aes_gcm_decrypt(const uint8_t *key, size_t key_length, const uint8_t *iv, size_t iv_length, const uint8_t *additional,
                              size_t additional_length, const uint8_t *sealed, size_t sealed_length, size_t tag_length, uint8_t *out);

// P-256 (secp256r1). Private keys are 32 big-endian bytes in [1, n-1]; public keys are the
// uncompressed SEC 1 point, 0x04 || X || Y, 65 bytes.
// Returns 0 when private_key is a valid scalar and public_out was written.
int webcrypto_p256_public_key(const uint8_t private_key[32], uint8_t public_out[65]);
// Returns 0 when point is on the curve (and not the identity).
int webcrypto_p256_check_public(const uint8_t point[65]);
// ECDH: the shared point's X coordinate. Returns -1 for a bad scalar or point, or an identity
// result.
int webcrypto_p256_ecdh(const uint8_t private_key[32], const uint8_t peer_public[65], uint8_t shared_x[32]);
// Returns 0 when bytes is a valid private scalar.
int webcrypto_p256_check_private(const uint8_t private_key[32]);

#endif
