#ifndef LYN_CRYPTO_H
#define LYN_CRYPTO_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LYN_PBKDF2_DEFAULT_ITERS 600000

/* SHA-256 */
void lyn_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void lyn_sha256_hex(const uint8_t *data, size_t len, char out[65]);

/* SHA-512 */
void lyn_sha512(const uint8_t *data, size_t len, uint8_t out[64]);

/* HMAC-SHA256 */
void lyn_hmac_sha256(const uint8_t *key, size_t key_len,
                     const uint8_t *data, size_t data_len,
                     uint8_t out[32]);
void lyn_hmac_sha256_hex(const uint8_t *key, size_t key_len,
                         const uint8_t *data, size_t data_len,
                         char out[65]);

/* PBKDF2-HMAC-SHA256 */
void lyn_pbkdf2_sha256(const uint8_t *password, size_t pass_len,
                       const uint8_t *salt, size_t salt_len,
                       uint32_t iterations, uint8_t *dk, size_t dk_len);

/* CSPRNG & Constant-time equality */
void  lyn_random_bytes(uint8_t *buf, size_t len);
char *lyn_random_hex(size_t nbytes);
char *lyn_random_b64url(size_t nbytes);
bool  lyn_ct_equal(const void *a, size_t alen, const void *b, size_t blen);

/* Encoding */
char   *lyn_hex_encode(const uint8_t *in, size_t len);
bool    lyn_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len);
char   *lyn_b64_encode(const uint8_t *in, size_t len, bool url_safe);
uint8_t *lyn_b64_decode(const char *in, size_t *out_len);

/* Password hashing (H-15 PBKDF2-600k + H-16 dummy verify) */
char *lyn_password_hash(const char *password);
char *lyn_password_hash_iters(const char *password, uint32_t iters);
bool  lyn_password_verify(const char *password, const char *stored_hash);
bool  lyn_password_needs_rehash(const char *stored_hash);
void  lyn_password_dummy_verify(const char *password);

/* RFC 8032 Ed25519 */
void lyn_ed25519_keypair_from_seed(const uint8_t seed[32], uint8_t pk[32], uint8_t sk[64]);
void lyn_ed25519_keygen(uint8_t pk[32], uint8_t sk[64]);
void lyn_ed25519_sign(const uint8_t *msg, size_t msg_len,
                      const uint8_t sk[64], uint8_t sig[64]);
bool lyn_ed25519_verify(const uint8_t *msg, size_t msg_len,
                        const uint8_t pk[32], const uint8_t sig[64]);

#ifdef __cplusplus
}
#endif

#endif /* LYN_CRYPTO_H */
