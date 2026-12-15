#include "crypto.h"

int crypto_setup(void)
{
    int rc = sodium_init();
    if (rc < 0) return -1;
    return 0;
}

int crypto_seal(const unsigned char *plaintext, size_t plaintext_len,
                unsigned char *out, size_t out_capacity,
                const unsigned char recipient_pk[crypto_box_PUBLICKEYBYTES])
{
    size_t needed = plaintext_len + crypto_box_SEALBYTES;
    if (out_capacity < needed) return -1;

    int rc = crypto_box_seal(out, plaintext, plaintext_len, recipient_pk);
    if (rc != 0) return -1;
    return 0;
}

long crypto_open(const unsigned char *ciphertext, size_t ciphertext_len,
                 unsigned char *out, size_t out_capacity,
                 const unsigned char recipient_pk[crypto_box_PUBLICKEYBYTES],
                 const unsigned char recipient_sk[crypto_box_SECRETKEYBYTES])
{
    if (ciphertext_len < crypto_box_SEALBYTES) return -1;

    size_t plaintext_len = ciphertext_len - crypto_box_SEALBYTES;
    if (out_capacity < plaintext_len) return -1;

    int rc = crypto_box_seal_open(out, ciphertext, ciphertext_len,
                                  recipient_pk, recipient_sk);
    if (rc != 0) return -1;
    return (long)plaintext_len;
}

