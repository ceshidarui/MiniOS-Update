#ifndef MINIOS_P256_H
#define MINIOS_P256_H

#include <stdint.h>

/*
 * NIST P-256 (secp256r1) with just what a TLS 1.2 ECDHE-ECDSA handshake
 * needs: ECDH shared secret, ECDSA signature verification, and key
 * generation.  Public keys are the uncompressed 64 byte form X||Y.
 */

/* Fill priv with 32 bytes from a SHA-256 based DRBG. */
void p256_generate_private(uint8_t priv[32]);

/* 0 on success. Writes X||Y. */
int p256_public_key(const uint8_t priv[32], uint8_t out_xy[64]);

/* Shared secret X coordinate. 0 on success. */
int p256_ecdh(const uint8_t priv[32], const uint8_t peer_xy[64],
              uint8_t out_x[32]);

/* 1 when the signature over hash verifies, 0 otherwise. */
int p256_ecdsa_verify(const uint8_t pub_xy[64], const uint8_t hash[32],
                      const uint8_t r[32], const uint8_t s[32]);

/* 1 when the point is a valid curve point. */
int p256_point_valid(const uint8_t xy[64]);

#endif
