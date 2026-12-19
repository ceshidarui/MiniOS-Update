#include "rsa.h"
#include "string.h"

/*
 * RSASSA-PKCS1-v1_5 with SHA-256, verification only.
 *
 * Montgomery multiplication (CIOS) over 32 bit limbs.  The public exponent is
 * tiny in practice (65537, so 17 squarings), but the code walks whatever
 * exponent the certificate carries.
 */

#define RSA_MAX_LIMBS 128u /* up to 4096 bit moduli */

static void limbs_from_bytes(uint32_t *out, uint32_t k, const uint8_t *in,
                             uint32_t len)
{
    uint32_t i;

    for (i = 0; i < k; i++) {
        out[i] = 0;
    }
    for (i = 0; i < len && i < k * 4u; i++) {
        uint32_t byte = in[len - 1 - i];
        uint32_t limb = i / 4u;
        uint32_t shift = (i % 4u) * 8u;

        out[limb] |= byte << shift;
    }
}

static void limbs_to_bytes(uint8_t *out, uint32_t len, const uint32_t *in,
                           uint32_t k)
{
    uint32_t i;

    for (i = 0; i < len; i++) {
        uint32_t limb = i / 4u;
        uint32_t shift = (i % 4u) * 8u;
        uint8_t byte = limb < k ? (uint8_t)((in[limb] >> shift) & 0xFFu) : 0;

        out[len - 1 - i] = byte;
    }
}

static int limbs_cmp(const uint32_t *a, const uint32_t *b, uint32_t k)
{
    uint32_t i = k;

    while (i > 0) {
        i--;
        if (a[i] != b[i]) {
            return a[i] > b[i] ? 1 : -1;
        }
    }
    return 0;
}

static void limbs_sub(uint32_t *a, const uint32_t *b, uint32_t k)
{
    uint32_t i;
    uint64_t borrow = 0;

    for (i = 0; i < k; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;

        a[i] = (uint32_t)d;
        borrow = (d >> 32) & 1u;
    }
}

/* v = 2v mod n */
static void dbl_mod(uint32_t *v, const uint32_t *n, uint32_t k)
{
    uint32_t carry = 0;
    uint32_t i;

    for (i = 0; i < k; i++) {
        uint32_t next = v[i] << 1;

        next |= carry;
        carry = v[i] >> 31;
        v[i] = next;
    }
    if (carry != 0 || limbs_cmp(v, n, k) >= 0) {
        limbs_sub(v, n, k);
    }
}

/* z = x * y * R^-1 mod n,  R = 2^(32k) */
static void mont_mul(uint32_t *z, const uint32_t *x, const uint32_t *y,
                     const uint32_t *n, uint32_t n0, uint32_t k)
{
    uint32_t t[RSA_MAX_LIMBS + 2];
    uint32_t i;
    uint32_t j;
    uint64_t c;

    for (i = 0; i <= k + 1; i++) {
        t[i] = 0;
    }

    for (i = 0; i < k; i++) {
        uint32_t m;

        c = 0;
        for (j = 0; j < k; j++) {
            c += (uint64_t)t[j] + (uint64_t)x[j] * y[i];
            t[j] = (uint32_t)c;
            c >>= 32;
        }
        c += t[k];
        t[k] = (uint32_t)c;
        c >>= 32;
        t[k + 1] = (uint32_t)c;

        m = (uint32_t)(t[0] * n0);
        c = (uint64_t)t[0] + (uint64_t)m * n[0];
        c >>= 32;
        for (j = 1; j < k; j++) {
            c += (uint64_t)t[j] + (uint64_t)m * n[j];
            t[j - 1] = (uint32_t)c;
            c >>= 32;
        }
        c += t[k];
        t[k - 1] = (uint32_t)c;
        c >>= 32;
        t[k] = t[k + 1] + (uint32_t)c;
    }

    /* final conditional subtraction */
    if (t[k] != 0 || limbs_cmp(t, n, k) >= 0) {
        limbs_sub(t, n, k);
    }
    for (i = 0; i < k; i++) {
        z[i] = t[i];
    }
}

/* -n^-1 mod 2^32 */
static uint32_t mont_n0(const uint32_t *n)
{
    uint32_t x = 1;
    uint32_t i;

    for (i = 0; i < 5; i++) {
        x = x * (2u - n[0] * x);
    }
    return (uint32_t)(0u - x);
}

int rsa_verify_sha256(const uint8_t *mod, uint32_t mod_len,
                      const uint8_t *exp, uint32_t exp_len,
                      const uint8_t *sig, uint32_t sig_len,
                      const uint8_t hash[32])
{
    static uint32_t n[RSA_MAX_LIMBS];
    static uint32_t e[RSA_MAX_LIMBS];
    static uint32_t s[RSA_MAX_LIMBS];
    static uint32_t r2[RSA_MAX_LIMBS];
    static uint32_t base[RSA_MAX_LIMBS];
    static uint32_t acc[RSA_MAX_LIMBS];
    static uint32_t tmp[RSA_MAX_LIMBS];
    static uint32_t one[RSA_MAX_LIMBS];
    static uint8_t em[4u * RSA_MAX_LIMBS];
    static const uint8_t digest_info[19] = {
        0x30, 0x31, 0x30, 0x0D, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
        0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20
    };
    uint32_t k;
    uint32_t i;
    uint32_t n0;
    uint32_t bits;
    uint32_t em_len;
    uint32_t pad;
    int started = 0;

    if (mod_len == 0 || mod_len > 4u * RSA_MAX_LIMBS || sig_len != mod_len ||
        exp_len == 0 || exp_len > 4u * RSA_MAX_LIMBS) {
        return -1;
    }
    k = mod_len / 4u;
    if (k * 4u != mod_len) {
        return -1;
    }

    limbs_from_bytes(n, k, mod, mod_len);
    limbs_from_bytes(e, k, exp, exp_len);
    limbs_from_bytes(s, k, sig, sig_len);
    if (limbs_cmp(s, n, k) >= 0) {
        return -1;
    }
    n0 = mont_n0(n);

    /* R = 2^(32k) mod n, then R2 = 2^(64k) mod n */
    for (i = 0; i < k; i++) {
        r2[i] = 0;
    }
    r2[0] = 1;
    for (i = 0; i < 32u * k; i++) {
        dbl_mod(r2, n, k);
    }
    for (i = 0; i < 32u * k; i++) {
        dbl_mod(r2, n, k);
    }

    for (i = 0; i < k; i++) {
        one[i] = 0;
        tmp[i] = 0;
    }
    tmp[0] = 1;
    mont_mul(one, tmp, r2, n, n0, k);   /* 1 * R2 * R^-1 = R = 1 in domain */
    mont_mul(base, s, r2, n, n0, k);    /* signature in Montgomery domain */

    for (i = 0; i < k; i++) {
        acc[i] = one[i];
    }

    bits = exp_len * 8u;
    for (i = 0; i < bits; i++) {
        uint32_t bit_index = bits - 1u - i;
        uint32_t byte = exp[exp_len - 1u - bit_index / 8u];
        uint32_t bit = (byte >> (bit_index % 8u)) & 1u;

        mont_mul(acc, acc, acc, n, n0, k);
        if (!started) {
            if (bit == 0) {
                continue;
            }
            started = 1;
        }
        if (bit != 0) {
            mont_mul(acc, acc, base, n, n0, k);
        }
    }

    for (i = 0; i < k; i++) {
        tmp[i] = 0;
    }
    tmp[0] = 1;
    mont_mul(acc, acc, tmp, n, n0, k);  /* leave Montgomery domain */

    em_len = mod_len;
    limbs_to_bytes(em, em_len, acc, k);

    /* EM = 0x00 || 0x01 || 0xFF... || 0x00 || DigestInfo || H */
    if (em_len < 3u + 51u) {
        return -1;
    }
    if (em[0] != 0x00 || em[1] != 0x01) {
        return -1;
    }
    pad = em_len - 3u - 51u;
    for (i = 0; i < pad; i++) {
        if (em[2 + i] != 0xFF) {
            return -1;
        }
    }
    if (em[2 + pad] != 0x00) {
        return -1;
    }
    if (memcmp(em + 3 + pad, digest_info, sizeof(digest_info)) != 0) {
        return -1;
    }
    if (memcmp(em + 3 + pad + sizeof(digest_info), hash, 32) != 0) {
        return -1;
    }
    return 0;
}
