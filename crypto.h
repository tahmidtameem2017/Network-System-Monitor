#ifndef CRYPTO_H
#define CRYPTO_H

#include <stddef.h>
#include <sodium.h>

#define SEAL_OVERHEAD  crypto_box_SEALBYTES   /* 48 bytes */

int  crypto_setup(void);

int  crypto_seal(const unsigned char *plaintext, size_t plaintext_len,
                 unsigned char *out, size_t out_capacity,
                 const unsigned char recipient_pk[crypto_box_PUBLICKEYBYTES]);

long crypto_open(const unsigned char *ciphertext, size_t ciphertext_len,
                 unsigned char *out, size_t out_capacity,
                 const unsigned char recipient_pk[crypto_box_PUBLICKEYBYTES],
                 const unsigned char recipient_sk[crypto_box_SECRETKEYBYTES]);

#endif

