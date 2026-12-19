#include "p256.h"
#include "sha256.h"

/*
 * P-256 arithmetic in Montgomery form with 8 x 32-bit limbs (little endian
 * word order).  Multiplications use a schoolbook product followed by a
 * Montgomery reduction, which is slower than CIOS but much easier to check
 * by hand, and this code runs a handful of times per boot.
 */

static const uint32_t mod_p[8] = {
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
};
static const uint32_t mod_n[8] = {
    0xFC632551u, 0xF3B9CAC2u, 0xA7179E84u, 0xBCE6FAADu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu
};
static const uint32_t rr_p[8] = {
    0x00000001u, 0x00000000u, 0x00000000u, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFEu, 0x00000000u
};
static const uint32_t rr2_p[8] = {
    0x00000003u, 0x00000000u, 0xFFFFFFFFu, 0xFFFFFFFBu,
    0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFDu, 0x00000004u
};
static const uint32_t rr_n[8] = {
    0x039CDAAFu, 0x0C46353Du, 0x58E8617Bu, 0x43190552u,
    0x00000000u, 0x00000000u, 0xFFFFFFFFu, 0x00000000u
};
static const uint32_t rr2_n[8] = {
    0xBE79EEA2u, 0x83244C95u, 0x49BD6FA6u, 0x4699799Cu,
    0x2B6BEC59u, 0x2845B239u, 0xF3D95620u, 0x66E12D94u
};
static const uint32_t curve_gx[8] = {
    0xD898C296u, 0xF4A13945u, 0x2DEB33A0u, 0x77037D81u,
    0x63A440F2u, 0xF8BCE6E5u, 0xE12C4247u, 0x6B17D1F2u
};
static const uint32_t curve_gy[8] = {
    0x37BF51F5u, 0xCBB64068u, 0x6B315ECEu, 0x2BCE3357u,
    0x7C0F9E16u, 0x8EE7EB4Au, 0xFE1A7F9Bu, 0x4FE342E2u
};
static const uint32_t curve_b[8] = {
    0x27D2604Bu, 0x3BCE3C3Eu, 0xCC53B0F6u, 0x651D06B0u,
    0x769886BCu, 0xB3EBBD55u, 0xAA3A93E7u, 0x5AC635D8u
};

typedef struct {
    const uint32_t *m;
    uint32_t n0;
    const uint32_t *rr;
} Modulus;

static const Modulus MOD_P = {mod_p, 0x00000001u, rr_p};
static const Modulus MOD_N = {mod_n, 0xEE00BC4Fu, rr_n};

/* ------------------------------------------------------------------ *
 * big number helpers
 * ------------------------------------------------------------------ */

static void bn_zero(uint32_t *a)
{
    int i;

    for (i = 0; i < 8; i++) {
        a[i] = 0;
    }
}

static void bn_copy(uint32_t *dst, const uint32_t *src)
{
    int i;

    for (i = 0; i < 8; i++) {
        dst[i] = src[i];
    }
}

static int bn_is_zero(const uint32_t *a)
{
    uint32_t acc = 0;
    int i;

    for (i = 0; i < 8; i++) {
        acc |= a[i];
    }
    return acc == 0;
}

static int bn_cmp(const uint32_t *a, const uint32_t *b)
{
    int i;

    for (i = 7; i >= 0; i--) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

static uint32_t bn_add(uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    uint64_t carry = 0;
    int i;

    for (i = 0; i < 8; i++) {
        uint64_t sum = (uint64_t)a[i] + b[i] + carry;

        out[i] = (uint32_t)sum;
        carry = sum >> 32;
    }
    return (uint32_t)carry;
}

static uint32_t bn_sub(uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    uint64_t borrow = 0;
    int i;

    for (i = 0; i < 8; i++) {
        uint64_t diff = (uint64_t)a[i] - b[i] - borrow;

        out[i] = (uint32_t)diff;
        borrow = (diff >> 63) & 1u;
    }
    return (uint32_t)borrow;
}

static void mod_add(const Modulus *mod, const uint32_t *a, const uint32_t *b,
                    uint32_t *out)
{
    uint32_t tmp[8];
    uint32_t carry = bn_add(tmp, a, b);

    if (carry || bn_cmp(tmp, mod->m) >= 0) {
        bn_sub(tmp, tmp, mod->m);
    }
    bn_copy(out, tmp);
}

static void mod_sub(const Modulus *mod, const uint32_t *a, const uint32_t *b,
                    uint32_t *out)
{
    uint32_t tmp[8];

    if (bn_cmp(a, b) >= 0) {
        bn_sub(tmp, a, b);
    } else {
        uint32_t t[8];

        bn_sub(t, a, b); /* wraps: a - b + 2^256 */
        bn_add(tmp, t, mod->m);
    }
    bn_copy(out, tmp);
}

/* Montgomery reduction of a 16 limb value, result in the low 8 limbs. */
static void mont_reduce(const Modulus *mod, uint32_t *t, uint32_t *out)
{
    int i;

    for (i = 0; i < 8; i++) {
        uint32_t u = t[i] * mod->n0;
        uint64_t carry = 0;
        int j;
        int k;

        for (j = 0; j < 8; j++) {
            uint64_t sum = (uint64_t)u * mod->m[j] + t[i + j] + carry;

            t[i + j] = (uint32_t)sum;
            carry = sum >> 32;
        }
        k = i + 8;
        while (carry && k < 17) {
            uint64_t sum = (uint64_t)t[k] + carry;

            t[k] = (uint32_t)sum;
            carry = sum >> 32;
            k++;
        }
    }

    /*
     * The reduced value can need one more than 8 limbs (it is < 2m, and m is
     * close to 2^256).  Fold that carry back with 2^256 = m + (2^256 - m).
     */
    if (t[16] != 0) {
        uint32_t zero[8];
        uint32_t neg_m[8];
        uint32_t sum[8];
        uint32_t carry;

        bn_zero(zero);
        bn_sub(neg_m, zero, mod->m);      /* 2^256 - m */
        carry = bn_add(sum, t + 8, neg_m);
        if (carry || bn_cmp(sum, mod->m) >= 0) {
            bn_sub(sum, sum, mod->m);
        }
        bn_copy(out, sum);
        return;
    }

    bn_copy(out, t + 8);
    if (bn_cmp(out, mod->m) >= 0) {
        bn_sub(out, out, mod->m);
    }
}

static void mont_mul(const Modulus *mod, const uint32_t *a, const uint32_t *b,
                     uint32_t *out)
{
    uint32_t t[17];
    uint64_t carry = 0;
    int i;
    int j;

    for (i = 0; i < 17; i++) {
        t[i] = 0;
    }

    for (i = 0; i < 8; i++) {
        int k;

        carry = 0;
        for (j = 0; j < 8; j++) {
            uint64_t sum = (uint64_t)a[i] * b[j] + t[i + j] + carry;

            t[i + j] = (uint32_t)sum;
            carry = sum >> 32;
        }
        /* Add the outgoing carry; t[i + 8] may already hold a value. */
        k = i + 8;
        while (carry && k < 17) {
            uint64_t sum = (uint64_t)t[k] + carry;

            t[k] = (uint32_t)sum;
            carry = sum >> 32;
            k++;
        }
    }

    mont_reduce(mod, t, out);
}

static void mont_sqr(const Modulus *mod, const uint32_t *a, uint32_t *out)
{
    mont_mul(mod, a, a, out);
}

static void mont_from_bn(const Modulus *mod, const uint32_t *a, uint32_t *out)
{
    const uint32_t *r2 = (mod->m == mod_p) ? rr2_p : rr2_n;

    mont_mul(mod, a, r2, out);
}

static void mont_to_bn(const Modulus *mod, const uint32_t *a, uint32_t *out)
{
    uint32_t one[8];

    bn_zero(one);
    one[0] = 1;
    mont_mul(mod, a, one, out);
}

static void mont_one(const Modulus *mod, uint32_t *out)
{
    const uint32_t *r = (mod->m == mod_p) ? rr_p : rr_n;

    bn_copy(out, r);
}

/* base ^ exp, exponent as 32 big-endian bytes. */
static void mont_pow(const Modulus *mod, const uint32_t *base,
                     const uint8_t exp[32], uint32_t *out)
{
    uint32_t acc[8];
    uint32_t sq[8];
    int i;

    mont_one(mod, acc);
    bn_copy(sq, base);

    for (i = 0; i < 256; i++) {
        int bit = (exp[i >> 3] >> (7 - (i & 7))) & 1;

        mont_sqr(mod, acc, acc);
        if (bit) {
            mont_mul(mod, acc, sq, acc);
        }
    }
    bn_copy(out, acc);
}

/* Inverse of a (Montgomery domain) via a^(m-2). */
static void mont_inv(const Modulus *mod, const uint32_t *a, uint32_t *out)
{
    uint8_t exp[32];
    uint32_t two[8];
    uint32_t m_minus_2[8];
    int i;

    bn_zero(two);
    two[0] = 2;
    bn_sub(m_minus_2, mod->m, two);

    for (i = 0; i < 8; i++) {
        uint32_t word = m_minus_2[7 - i];

        exp[i * 4] = (uint8_t)(word >> 24);
        exp[i * 4 + 1] = (uint8_t)(word >> 16);
        exp[i * 4 + 2] = (uint8_t)(word >> 8);
        exp[i * 4 + 3] = (uint8_t)word;
    }
    mont_pow(mod, a, exp, out);
}

static void bn_from_bytes(uint32_t *out, const uint8_t bytes[32])
{
    int i;

    for (i = 0; i < 8; i++) {
        const uint8_t *p = bytes + (7 - i) * 4;

        out[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                 ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    }
}

static void bn_to_bytes(const uint32_t *a, uint8_t out[32])
{
    int i;

    for (i = 0; i < 8; i++) {
        uint32_t word = a[7 - i];
        uint8_t *p = out + i * 4;

        p[0] = (uint8_t)(word >> 24);
        p[1] = (uint8_t)(word >> 16);
        p[2] = (uint8_t)(word >> 8);
        p[3] = (uint8_t)word;
    }
}

/* ------------------------------------------------------------------ *
 * curve points (Jacobian, Montgomery domain)
 * ------------------------------------------------------------------ */

typedef struct {
    uint32_t x[8];
    uint32_t y[8];
    uint32_t z[8];
} Point;

static int point_is_infinity(const Point *p)
{
    return bn_is_zero(p->z);
}

static void point_double(Point *p)
{
    uint32_t delta[8];
    uint32_t gamma[8];
    uint32_t beta[8];
    uint32_t alpha[8];
    uint32_t t1[8];
    uint32_t t2[8];
    uint32_t three[8];
    uint32_t four[8];
    uint32_t eight[8];
    uint32_t x3[8];
    uint32_t y3[8];
    uint32_t z3[8];
    uint32_t small[8];

    if (point_is_infinity(p)) {
        return;
    }

    /* small constants in Montgomery form */
    bn_zero(small);
    small[0] = 3;
    mont_from_bn(&MOD_P, small, three);
    bn_zero(small);
    small[0] = 4;
    mont_from_bn(&MOD_P, small, four);
    bn_zero(small);
    small[0] = 8;
    mont_from_bn(&MOD_P, small, eight);

    mont_sqr(&MOD_P, p->z, delta);              /* delta = Z^2 */
    mont_sqr(&MOD_P, p->y, gamma);              /* gamma = Y^2 */
    mont_mul(&MOD_P, p->x, gamma, beta);        /* beta  = X*gamma */

    mod_sub(&MOD_P, p->x, delta, t1);           /* X - delta */
    mod_add(&MOD_P, p->x, delta, t2);           /* X + delta */
    mont_mul(&MOD_P, t1, t2, alpha);
    mont_mul(&MOD_P, alpha, three, alpha);      /* alpha = 3(X-d)(X+d) */

    mont_sqr(&MOD_P, alpha, x3);                /* alpha^2 */
    mont_mul(&MOD_P, beta, eight, t1);          /* 8 beta */
    mod_sub(&MOD_P, x3, t1, x3);                /* X3 */

    mod_add(&MOD_P, p->y, p->z, t1);            /* Y + Z */
    mont_sqr(&MOD_P, t1, z3);
    mod_sub(&MOD_P, z3, gamma, z3);
    mod_sub(&MOD_P, z3, delta, z3);             /* Z3 */

    mont_mul(&MOD_P, beta, four, t1);           /* 4 beta */
    mod_sub(&MOD_P, t1, x3, t1);                /* 4 beta - X3 */
    mont_mul(&MOD_P, alpha, t1, y3);

    mont_sqr(&MOD_P, gamma, t2);                /* gamma^2 */
    mont_mul(&MOD_P, t2, eight, t2);            /* 8 gamma^2 */
    mod_sub(&MOD_P, y3, t2, y3);                /* Y3 */

    bn_copy(p->x, x3);
    bn_copy(p->y, y3);
    bn_copy(p->z, z3);
}

static void point_add(Point *r, const Point *a, const Point *b)
{
    uint32_t z1z1[8];
    uint32_t z2z2[8];
    uint32_t u1[8];
    uint32_t u2[8];
    uint32_t s1[8];
    uint32_t s2[8];
    uint32_t h[8];
    uint32_t rr[8];
    uint32_t hh[8];
    uint32_t hhh[8];
    uint32_t v[8];
    uint32_t t[8];
    uint32_t x3[8];
    uint32_t y3[8];
    uint32_t z3[8];
    Point tmp;

    if (point_is_infinity(a)) {
        *r = *b;
        return;
    }
    if (point_is_infinity(b)) {
        *r = *a;
        return;
    }

    mont_sqr(&MOD_P, a->z, z1z1);
    mont_sqr(&MOD_P, b->z, z2z2);
    mont_mul(&MOD_P, a->x, z2z2, u1);
    mont_mul(&MOD_P, b->x, z1z1, u2);
    mont_mul(&MOD_P, a->y, b->z, t);
    mont_mul(&MOD_P, t, z2z2, s1);
    mont_mul(&MOD_P, b->y, a->z, t);
    mont_mul(&MOD_P, t, z1z1, s2);

    mod_sub(&MOD_P, u2, u1, h);
    mod_sub(&MOD_P, s2, s1, rr);

    if (bn_is_zero(h)) {
        if (bn_is_zero(rr)) {
            tmp = *a;
            point_double(&tmp);
            *r = tmp;
        } else {
            bn_zero(r->x);
            bn_zero(r->y);
            bn_zero(r->z);
        }
        return;
    }

    mont_sqr(&MOD_P, h, hh);
    mont_mul(&MOD_P, h, hh, hhh);
    mont_mul(&MOD_P, u1, hh, v);

    mont_sqr(&MOD_P, rr, x3);
    mod_sub(&MOD_P, x3, hhh, x3);
    mod_sub(&MOD_P, x3, v, x3);
    mod_sub(&MOD_P, x3, v, x3);

    mod_sub(&MOD_P, v, x3, t);
    mont_mul(&MOD_P, rr, t, y3);
    mont_mul(&MOD_P, s1, hhh, t);
    mod_sub(&MOD_P, y3, t, y3);

    mont_mul(&MOD_P, a->z, b->z, t);
    mont_mul(&MOD_P, t, h, z3);

    bn_copy(r->x, x3);
    bn_copy(r->y, y3);
    bn_copy(r->z, z3);
}

static void point_to_affine(const Point *p, uint32_t *x, uint32_t *y)
{
    uint32_t zinv[8];
    uint32_t zinv2[8];

    mont_inv(&MOD_P, p->z, zinv);
    mont_sqr(&MOD_P, zinv, zinv2);
    mont_mul(&MOD_P, p->x, zinv2, x);
    mont_mul(&MOD_P, zinv2, zinv, zinv2);
    mont_mul(&MOD_P, p->y, zinv2, y);
}

/* k * p, k is 32 big-endian bytes. */
static void point_mul(Point *out, const Point *p, const uint8_t k[32])
{
    Point acc;
    Point base;
    int i;

    bn_zero(acc.x);
    bn_zero(acc.y);
    bn_zero(acc.z);
    base = *p;

    for (i = 0; i < 256; i++) {
        int bit = (k[i >> 3] >> (7 - (i & 7))) & 1;

        point_double(&acc);
        if (bit) {
            Point sum;

            point_add(&sum, &acc, &base);
            acc = sum;
        }
    }
    *out = acc;
}

static void point_from_xy(Point *p, const uint32_t *x, const uint32_t *y)
{
    bn_copy(p->x, x);
    bn_copy(p->y, y);
    mont_one(&MOD_P, p->z);
}

/* ------------------------------------------------------------------ *
 * public API
 * ------------------------------------------------------------------ */

static void load_generator(Point *g)
{
    uint32_t x[8];
    uint32_t y[8];

    mont_from_bn(&MOD_P, curve_gx, x);
    mont_from_bn(&MOD_P, curve_gy, y);
    point_from_xy(g, x, y);
}

int p256_point_valid(const uint8_t xy[64])
{
    uint32_t x[8];
    uint32_t y[8];
    uint32_t mx[8];
    uint32_t my[8];
    uint32_t lhs[8];
    uint32_t rhs[8];
    uint32_t t[8];
    uint32_t three[8];
    uint32_t small[8];
    uint32_t b[8];

    bn_from_bytes(x, xy);
    bn_from_bytes(y, xy + 32);
    if (bn_cmp(x, mod_p) >= 0 || bn_cmp(y, mod_p) >= 0) {
        return 0;
    }

    mont_from_bn(&MOD_P, x, mx);
    mont_from_bn(&MOD_P, y, my);

    mont_sqr(&MOD_P, my, lhs);              /* y^2 */
    mont_sqr(&MOD_P, mx, rhs);
    mont_mul(&MOD_P, rhs, mx, rhs);         /* x^3 */

    bn_zero(small);
    small[0] = 3;
    mont_from_bn(&MOD_P, small, three);
    mont_mul(&MOD_P, mx, three, t);         /* 3x */
    mod_sub(&MOD_P, rhs, t, rhs);           /* x^3 - 3x */

    mont_from_bn(&MOD_P, curve_b, b);
    mod_add(&MOD_P, rhs, b, rhs);           /* + b */

    return bn_cmp(lhs, rhs) == 0;
}

int p256_public_key(const uint8_t priv[32], uint8_t out_xy[64])
{
    Point g;
    Point q;
    uint32_t x[8];
    uint32_t y[8];
    uint32_t check[8];

    bn_from_bytes(check, priv);
    if (bn_is_zero(check) || bn_cmp(check, mod_n) >= 0) {
        return -1;
    }

    load_generator(&g);
    point_mul(&q, &g, priv);
    if (point_is_infinity(&q)) {
        return -1;
    }
    point_to_affine(&q, x, y);
    mont_to_bn(&MOD_P, x, x);
    mont_to_bn(&MOD_P, y, y);
    bn_to_bytes(x, out_xy);
    bn_to_bytes(y, out_xy + 32);
    return 0;
}

int p256_ecdh(const uint8_t priv[32], const uint8_t peer_xy[64],
              uint8_t out_x[32])
{
    Point q;
    Point shared;
    uint32_t x[8];
    uint32_t y[8];
    uint32_t check[8];

    bn_from_bytes(check, priv);
    if (bn_is_zero(check) || bn_cmp(check, mod_n) >= 0) {
        return -1;
    }
    if (!p256_point_valid(peer_xy)) {
        return -1;
    }

    bn_from_bytes(x, peer_xy);
    bn_from_bytes(y, peer_xy + 32);
    mont_from_bn(&MOD_P, x, x);
    mont_from_bn(&MOD_P, y, y);
    point_from_xy(&q, x, y);

    point_mul(&shared, &q, priv);
    if (point_is_infinity(&shared)) {
        return -1;
    }
    point_to_affine(&shared, x, y);
    mont_to_bn(&MOD_P, x, x);
    bn_to_bytes(x, out_x);
    return 0;
}

int p256_ecdsa_verify(const uint8_t pub_xy[64], const uint8_t hash[32],
                      const uint8_t r_in[32], const uint8_t s_in[32])
{
    uint32_t r[8];
    uint32_t r_plain[8];
    uint32_t s[8];
    uint32_t e[8];
    uint32_t w[8];
    uint32_t u1[8];
    uint32_t u2[8];
    Point g;
    Point q;
    Point p1;
    Point p2;
    Point sum;
    uint32_t x[8];
    uint32_t y[8];
    uint32_t qx[8];
    uint32_t qy[8];

    bn_from_bytes(r, r_in);
    bn_from_bytes(s, s_in);
    if (bn_is_zero(r) || bn_is_zero(s)) {
        return 0;
    }
    if (bn_cmp(r, mod_n) >= 0 || bn_cmp(s, mod_n) >= 0) {
        return 0;
    }
    if (!p256_point_valid(pub_xy)) {
        return 0;
    }

    /* e = hash mod n */
    bn_from_bytes(e, hash);
    if (bn_cmp(e, mod_n) >= 0) {
        bn_sub(e, e, mod_n);
    }

    bn_copy(r_plain, r);

    /* w = s^-1 mod n */
    mont_from_bn(&MOD_N, s, s);
    mont_inv(&MOD_N, s, w);

    /* u1 = e*w mod n, u2 = r*w mod n (both in Montgomery domain) */
    mont_from_bn(&MOD_N, e, e);
    mont_mul(&MOD_N, e, w, u1);
    mont_from_bn(&MOD_N, r, r);
    mont_mul(&MOD_N, r, w, u2);

    {
        uint8_t u1_bytes[32];
        uint8_t u2_bytes[32];
        uint32_t plain[8];

        mont_to_bn(&MOD_N, u1, plain);
        bn_to_bytes(plain, u1_bytes);
        mont_to_bn(&MOD_N, u2, plain);
        bn_to_bytes(plain, u2_bytes);

        load_generator(&g);

        bn_from_bytes(qx, pub_xy);
        bn_from_bytes(qy, pub_xy + 32);
        mont_from_bn(&MOD_P, qx, qx);
        mont_from_bn(&MOD_P, qy, qy);
        point_from_xy(&q, qx, qy);

        point_mul(&p1, &g, u1_bytes);
        point_mul(&p2, &q, u2_bytes);
        point_add(&sum, &p1, &p2);
        if (point_is_infinity(&sum)) {
            return 0;
        }
        point_to_affine(&sum, x, y);
        mont_to_bn(&MOD_P, x, x);

        /* accept both v == r and v == r + n (v is x mod n) */
        if (bn_cmp(x, mod_n) >= 0) {
            bn_sub(x, x, mod_n);
        }
        return bn_cmp(x, r_plain) == 0;
    }
}

void p256_generate_private(uint8_t priv[32])
{
    uint8_t seed[32];
    uint8_t digest[32];
    Sha256 ctx;
    uint32_t counter;
    int i;

    /* PIT jitter is enough: this is a per-connection ephemeral scalar. */
    for (i = 0; i < 32; i++) {
#ifdef P256_HOST_TEST
        seed[i] = (uint8_t)(i * 53 + 11);
#else
        uint8_t value;

        __asm__ volatile("inb $0x40, %0" : "=a"(value));
        seed[i] = value;
#endif
    }
    sha256(seed, sizeof(seed), digest);

    for (counter = 0; counter < 64; counter++) {
        uint32_t value[8];

        sha256_init(&ctx);
        sha256_update(&ctx, digest, 32);
        sha256_update(&ctx, &counter, sizeof(counter));
        sha256_final(&ctx, digest);

        bn_from_bytes(value, digest);
        if (!bn_is_zero(value) && bn_cmp(value, mod_n) < 0) {
            for (i = 0; i < 32; i++) {
                priv[i] = digest[i];
            }
            return;
        }
    }

    for (i = 0; i < 32; i++) {
        priv[i] = 0;
    }
    priv[31] = 1;
}
