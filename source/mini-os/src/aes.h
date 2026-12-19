#ifndef MINIOS_AES_H
#define MINIOS_AES_H

#include <stdint.h>

/* AES-128 capacity, one block and one GCM tag. */
#define AES_BLOCK_SIZE 16
#define AES128_KEY_SIZE 16
#define AES_GCM_TAG_SIZE 16
#define AES_GCM_NONCE_SIZE 12

typedef struct {
    uint8_t round_key[176];
} Aes128;

void aes128_init(Aes128 *ctx, const uint8_t key[AES128_KEY_SIZE]);
void aes128_encrypt_block(const Aes128 *ctx, const uint8_t in[AES_BLOCK_SIZE],
                          uint8_t out[AES_BLOCK_SIZE]);

/*
 * AES-128-GCM (TLS record protection).  `nonce` is 12 bytes, which is the
 * implicit part plus the explicit part of a TLS 1.2 GCM nonce.
 *
 * aes128gcm_encrypt() writes len bytes of ciphertext to out and the 16 byte
 * tag to tag.  aes128gcm_decrypt() returns 0 when the tag matches.
 */
void aes128gcm_encrypt(const uint8_t key[AES128_KEY_SIZE],
                       const uint8_t nonce[AES_GCM_NONCE_SIZE],
                       const uint8_t *aad, uint32_t aad_len,
                       const uint8_t *in, uint32_t len,
                       uint8_t *out, uint8_t tag[AES_GCM_TAG_SIZE]);

int aes128gcm_decrypt(const uint8_t key[AES128_KEY_SIZE],
                      const uint8_t nonce[AES_GCM_NONCE_SIZE],
                      const uint8_t *aad, uint32_t aad_len,
                      const uint8_t *in, uint32_t len,
                      uint8_t *out, const uint8_t tag[AES_GCM_TAG_SIZE]);

#endif
