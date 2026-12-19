#ifndef MINIOS_RSA_H
#define MINIOS_RSA_H

#include <stdint.h>

/* RSASSA-PKCS1-v1_5 SHA-256 verification. Returns 0 when the signature is
   valid. mod/exp/sig are big-endian byte strings as found in DER. */
int rsa_verify_sha256(const uint8_t *mod, uint32_t mod_len,
                      const uint8_t *exp, uint32_t exp_len,
                      const uint8_t *sig, uint32_t sig_len,
                      const uint8_t hash[32]);

#endif
