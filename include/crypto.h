#ifndef CRYPTO_H
#define CRYPTO_H

#include <stdint.h>

/* ---------------- SHA-256 ---------------- */
typedef struct {
    uint32_t h[8];
    uint8_t  block[64];
    uint32_t used;
    uint64_t total;              /* total bytes fed */
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const uint8_t *data, uint32_t len);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha256(const uint8_t *data, uint32_t len, uint8_t out[32]);

/* ---------------- HMAC-SHA256 / HKDF ---------------- */
void hmac_sha256(const uint8_t *key, uint32_t klen,
                 const uint8_t *msg, uint32_t mlen, uint8_t out[32]);
/* HKDF-Extract(salt, ikm) -> 32-byte PRK */
void hkdf_extract(const uint8_t *salt, uint32_t saltlen,
                  const uint8_t *ikm, uint32_t ikmlen, uint8_t prk[32]);
/* HKDF-Expand(prk, info, L) */
void hkdf_expand(const uint8_t *prk, const uint8_t *info, uint32_t infolen,
                 uint8_t *out, uint32_t L);

/* ---------------- ChaCha20-Poly1305 (IETF, 12-byte nonce) ---------------- */
/* Returns 0 on success, -1 on tag mismatch. */
int chacha20_poly1305_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                              const uint8_t *aad, uint32_t aadlen,
                              const uint8_t *plain, uint8_t *cipher,
                              uint32_t len, uint8_t tag[16]);
int chacha20_poly1305_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                              const uint8_t *aad, uint32_t aadlen,
                              const uint8_t *cipher, uint8_t *plain,
                              uint32_t len, const uint8_t tag[16]);

/* ---------------- CSPRNG ---------------- */
/* Fill buf with len cryptographically-useful bytes (Hash_DRBG-ish). */
void crypto_rng_bytes(uint8_t *buf, uint32_t len);
/* Mix additional entropy into the pool. */
void crypto_rng_reseed(const void *data, uint32_t len);


/* ---------------- X25519 (RFC 7748) ---------------- */
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/* ---------------- Big number (fixed 2048-bit) for RSA verify ----------------
 * A bignum is a little-endian uint32_t array of BN_WORDS (2048 bits). */
#define BN_WORDS 64
typedef struct { uint32_t w[BN_WORDS]; } bignum_t;
void bn_from_bytes(bignum_t *n, const uint8_t *b, uint32_t len);
uint32_t bn_modexp(bignum_t *result, const bignum_t *base, uint32_t exp,
                   const bignum_t *mod);   /* returns 0 on success */

/* ---------------- RSA PKCS#1 v1.5 verify (e=65537) ----------------
 * sig/em are modulus-sized (BN_WORDS*4) big-endian byte arrays. */
int rsa_verify_pkcs1v15(const uint8_t *n_bytes, uint32_t nlen,
                        const uint8_t *sig, uint32_t siglen,
                        const uint8_t *digest, uint32_t digestlen,
                        uint32_t digest_oid);
/* TLS 1.3 CertificateVerify: RSA-PSS-SHA256 (salt 32) over msg. */
int rsa_verify_pss_sha256(const uint8_t *n_bytes, uint32_t nlen,
                          const uint8_t *sig, uint32_t siglen,
                          const uint8_t *msg, uint32_t msglen);

/* ---------------- Base64 / PEM ---------------- */
int base64_decode(const char *in, int inlen, uint8_t *out, int outmax);
/* Extract the first PEM block body (base64) between BEGIN/END markers. */
int pem_decode(const char *pem, const char *label, uint8_t *out, int outmax);

/* ---------------- DER / X.509 minimal ---------------- */
typedef struct { const uint8_t *p; int len; } der_t;
/* Read a DER TLV: returns tag, sets *val/*vlen, advances *d past the TLV. */
int der_tlv(der_t *d, int *tag, const uint8_t **val, int *vlen);


/* ---------------- X.509 certificate (minimal) ---------------- */
typedef struct {
    uint8_t  n[BN_WORDS*4]; uint32_t nlen;   /* RSA modulus (big-endian) */
    uint32_t e;                              /* RSA exponent */
    uint32_t not_before, not_after;          /* Unix epoch (S2 rtc_epoch scale) */
    char     cn[64];                         /* subject CN */
    char     san[4][64];                     /* SAN dNSName entries (T5) */
    int      san_count;
    uint8_t  tbs_hash[32];                   /* SHA-256 of TBSCertificate */
    uint8_t  sig[BN_WORDS*4]; uint32_t siglen;
    int      sig_alg_sha256;
} x509_cert_t;
/* Parse one DER certificate.  Returns 0 on success, -1 on error. */
int x509_parse(const uint8_t *der, uint32_t derlen, x509_cert_t *out);
/* T5: verify hostname against SAN dNSName (wildcard) or CN fallback.
 * Returns 0 on match, -1 on mismatch. */
int x509_verify_host(const x509_cert_t *c, const char *host);
/* T5: check not_before <= now <= not_after (Unix epoch).  Returns 0 if valid. */
int x509_check_validity(const x509_cert_t *c, uint32_t now);

#endif
