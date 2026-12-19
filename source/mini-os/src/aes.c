#include "aes.h"

/*
 * AES-128 (encryption only; GCM never needs the inverse cipher) plus a
 * straightforward bit-serial GHASH.  Small and easy to audit: roughly 16
 * iterations per byte of payload, which is plenty for an updater that moves
 * a few kilobytes per boot.
 */

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16
};

static const uint8_t rcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

static uint8_t xtime(uint8_t v)
{
    return (uint8_t)((v << 1) ^ ((v & 0x80) ? 0x1B : 0x00));
}

void aes128_init(Aes128 *ctx, const uint8_t key[AES128_KEY_SIZE])
{
    uint8_t *rk = ctx->round_key;
    int i;
    uint8_t temp[4];

    for (i = 0; i < AES128_KEY_SIZE; i++) {
        rk[i] = key[i];
    }

    for (i = AES128_KEY_SIZE; i < 176; i += 4) {
        int k;
        uint8_t t;

        for (k = 0; k < 4; k++) {
            temp[k] = rk[i - 4 + k];
        }
        if (i % 16 == 0) {
            t = temp[0];
            temp[0] = (uint8_t)(sbox[temp[1]] ^ rcon[i / 16]);
            temp[1] = sbox[temp[2]];
            temp[2] = sbox[temp[3]];
            temp[3] = sbox[t];
        }
        for (k = 0; k < 4; k++) {
            rk[i + k] = (uint8_t)(rk[i - 16 + k] ^ temp[k]);
        }
    }
}

static void add_round_key(uint8_t state[16], const uint8_t *rk)
{
    int i;

    for (i = 0; i < 16; i++) {
        state[i] ^= rk[i];
    }
}

static void sub_bytes(uint8_t state[16])
{
    int i;

    for (i = 0; i < 16; i++) {
        state[i] = sbox[state[i]];
    }
}

/* State is column-major: byte r + 4*c. */
static void shift_rows(uint8_t s[16])
{
    uint8_t t;

    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
}

static void mix_columns(uint8_t s[16])
{
    int c;

    for (c = 0; c < 4; c++) {
        uint8_t *p = s + c * 4;
        uint8_t a0 = p[0];
        uint8_t a1 = p[1];
        uint8_t a2 = p[2];
        uint8_t a3 = p[3];
        uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);

        p[0] = (uint8_t)(a0 ^ all ^ xtime((uint8_t)(a0 ^ a1)));
        p[1] = (uint8_t)(a1 ^ all ^ xtime((uint8_t)(a1 ^ a2)));
        p[2] = (uint8_t)(a2 ^ all ^ xtime((uint8_t)(a2 ^ a3)));
        p[3] = (uint8_t)(a3 ^ all ^ xtime((uint8_t)(a3 ^ a0)));
    }
}

void aes128_encrypt_block(const Aes128 *ctx, const uint8_t in[AES_BLOCK_SIZE],
                          uint8_t out[AES_BLOCK_SIZE])
{
    uint8_t state[16];
    int i;
    int round;

    for (i = 0; i < 16; i++) {
        state[i] = in[i];
    }

    add_round_key(state, ctx->round_key);
    for (round = 1; round <= 10; round++) {
        sub_bytes(state);
        shift_rows(state);
        if (round != 10) {
            mix_columns(state);
        }
        add_round_key(state, ctx->round_key + round * 16);
    }
    for (i = 0; i < 16; i++) {
        out[i] = state[i];
    }
}

/* ------------------------------------------------------------------ *
 * GHASH over GF(2^128)
 * ------------------------------------------------------------------ */

static void gf_mul(uint8_t x[16], const uint8_t y[16])
{
    uint8_t z[16];
    uint8_t v[16];
    int i;
    int k;

    for (i = 0; i < 16; i++) {
        z[i] = 0;
        v[i] = y[i];
    }

    for (i = 0; i < 128; i++) {
        if (x[i >> 3] & (0x80 >> (i & 7))) {
            for (k = 0; k < 16; k++) {
                z[k] ^= v[k];
            }
        }

        {
            uint8_t lsb = (uint8_t)(v[15] & 0x01);

            for (k = 15; k > 0; k--) {
                v[k] = (uint8_t)((v[k] >> 1) | (v[k - 1] << 7));
            }
            v[0] >>= 1;
            if (lsb) {
                v[0] ^= 0xE1;
            }
        }
    }

    for (i = 0; i < 16; i++) {
        x[i] = z[i];
    }
}

static void ghash_init(uint8_t y[16])
{
    int i;

    for (i = 0; i < 16; i++) {
        y[i] = 0;
    }
}

static void ghash_block(uint8_t y[16], const uint8_t h[16], const uint8_t block[16])
{
    int i;

    for (i = 0; i < 16; i++) {
        y[i] ^= block[i];
    }
    gf_mul(y, h);
}

static void ghash_len(uint8_t y[16], const uint8_t h[16], uint64_t aad_bits,
                      uint64_t data_bits)
{
    uint8_t block[16];
    int i;

    for (i = 0; i < 8; i++) {
        block[i] = (uint8_t)(aad_bits >> (56 - 8 * i));
        block[8 + i] = (uint8_t)(data_bits >> (56 - 8 * i));
    }
    ghash_block(y, h, block);
}

static void ghash(const uint8_t h[16], const uint8_t *aad, uint32_t aad_len,
                  const uint8_t *data, uint32_t len, uint8_t out[16])
{
    uint8_t y[16];
    uint32_t i;

    ghash_init(y);

    for (i = 0; i + 16 <= aad_len; i += 16) {
        ghash_block(y, h, aad + i);
    }
    if (aad_len % 16) {
        uint8_t block[16];
        uint32_t k;

        for (k = 0; k < 16; k++) {
            block[k] = (i + k < aad_len) ? aad[i + k] : 0;
        }
        ghash_block(y, h, block);
    }

    for (i = 0; i + 16 <= len; i += 16) {
        ghash_block(y, h, data + i);
    }
    if (len % 16) {
        uint8_t block[16];
        uint32_t k;

        for (k = 0; k < 16; k++) {
            block[k] = (i + k < len) ? data[i + k] : 0;
        }
        ghash_block(y, h, block);
    }

    ghash_len(y, h, (uint64_t)aad_len * 8u, (uint64_t)len * 8u);
    for (i = 0; i < 16; i++) {
        out[i] = y[i];
    }
}

/* ------------------------------------------------------------------ *
 * GCM
 * ------------------------------------------------------------------ */

static void gcm_ctr(const uint8_t key[16], const uint8_t j0[16],
                    const uint8_t *in, uint32_t len, uint8_t *out)
{
    Aes128 ctx;
    uint8_t counter[16];
    uint8_t stream[16];
    uint32_t off = 0;
    uint32_t block = 2;

    aes128_init(&ctx, key);

    while (off < len) {
        uint32_t k;
        uint32_t n;

        for (k = 0; k < 12; k++) {
            counter[k] = j0[k];
        }
        counter[12] = (uint8_t)(block >> 24);
        counter[13] = (uint8_t)(block >> 16);
        counter[14] = (uint8_t)(block >> 8);
        counter[15] = (uint8_t)block;

        aes128_encrypt_block(&ctx, counter, stream);

        n = len - off;
        if (n > 16) {
            n = 16;
        }
        for (k = 0; k < n; k++) {
            out[off + k] = (uint8_t)(in[off + k] ^ stream[k]);
        }
        off += n;
        block++;
    }
}

static void gcm_setup(const uint8_t key[16], const uint8_t nonce[12],
                      uint8_t h[16], uint8_t j0[16])
{
    Aes128 ctx;
    uint8_t zero[16];
    int i;

    for (i = 0; i < 16; i++) {
        zero[i] = 0;
    }
    aes128_init(&ctx, key);
    aes128_encrypt_block(&ctx, zero, h);

    for (i = 0; i < 12; i++) {
        j0[i] = nonce[i];
    }
    j0[12] = 0;
    j0[13] = 0;
    j0[14] = 0;
    j0[15] = 1;
}

void aes128gcm_encrypt(const uint8_t key[AES128_KEY_SIZE],
                       const uint8_t nonce[AES_GCM_NONCE_SIZE],
                       const uint8_t *aad, uint32_t aad_len,
                       const uint8_t *in, uint32_t len,
                       uint8_t *out, uint8_t tag[AES_GCM_TAG_SIZE])
{
    uint8_t h[16];
    uint8_t j0[16];
    uint8_t y[16];
    Aes128 ctx;
    uint8_t ek[16];
    int i;

    gcm_setup(key, nonce, h, j0);
    gcm_ctr(key, j0, in, len, out);
    ghash(h, aad, aad_len, out, len, y);

    aes128_init(&ctx, key);
    aes128_encrypt_block(&ctx, j0, ek);
    for (i = 0; i < 16; i++) {
        tag[i] = (uint8_t)(y[i] ^ ek[i]);
    }
}

int aes128gcm_decrypt(const uint8_t key[AES128_KEY_SIZE],
                      const uint8_t nonce[AES_GCM_NONCE_SIZE],
                      const uint8_t *aad, uint32_t aad_len,
                      const uint8_t *in, uint32_t len,
                      uint8_t *out, const uint8_t tag[AES_GCM_TAG_SIZE])
{
    uint8_t h[16];
    uint8_t j0[16];
    uint8_t y[16];
    uint8_t expected[16];
    Aes128 ctx;
    uint8_t ek[16];
    int i;
    int diff = 0;

    gcm_setup(key, nonce, h, j0);
    ghash(h, aad, aad_len, in, len, y);

    aes128_init(&ctx, key);
    aes128_encrypt_block(&ctx, j0, ek);
    for (i = 0; i < 16; i++) {
        expected[i] = (uint8_t)(y[i] ^ ek[i]);
        diff |= expected[i] ^ tag[i];
    }
    if (diff != 0) {
        return -1;
    }
    gcm_ctr(key, j0, in, len, out);
    return 0;
}
