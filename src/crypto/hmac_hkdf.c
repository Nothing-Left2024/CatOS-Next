/* hmac_hkdf.c - HMAC-SHA256 and HKDF-Extract/Expand (RFC 2104 / RFC 5869). */
#include "crypto.h"

#ifdef CRYPTO_HOST_TEST
#include <string.h>
#define cmemcpy memcpy
#define cmemset memset
#else
static void cmemcpy(void *d, const void *s, uint32_t n) {
    uint8_t *dd=(uint8_t*)d; const uint8_t *ss=(const uint8_t*)s;
    for (uint32_t i=0;i<n;i++) dd[i]=ss[i];
}
static void cmemset(void *d,int v,uint32_t n){uint8_t*dd=(uint8_t*)d;for(uint32_t i=0;i<n;i++)dd[i]=(uint8_t)v;}
#endif

void hmac_sha256(const uint8_t *key, uint32_t klen,
                 const uint8_t *msg, uint32_t mlen, uint8_t out[32]) {
    uint8_t k[64], ipad[64], opad[64];
    cmemset(k, 0, 64);
    if (klen > 64) { sha256(key, klen, k); }
    else cmemcpy(k, key, klen);
    for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
    sha256_ctx c;
    sha256_init(&c); sha256_update(&c, ipad, 64); sha256_update(&c, msg, mlen);
    uint8_t inner[32]; sha256_final(&c, inner);
    sha256_init(&c); sha256_update(&c, opad, 64); sha256_update(&c, inner, 32);
    sha256_final(&c, out);
}

void hkdf_extract(const uint8_t *salt, uint32_t saltlen,
                  const uint8_t *ikm, uint32_t ikmlen, uint8_t prk[32]) {
    uint8_t zeros[32]; cmemset(zeros, 0, 32);
    if (!salt || saltlen == 0) { salt = zeros; saltlen = 32; }
    hmac_sha256(salt, saltlen, ikm, ikmlen, prk);
}

void hkdf_expand(const uint8_t *prk, const uint8_t *info, uint32_t infolen,
                 uint8_t *out, uint32_t L) {
    uint8_t t[32];
    uint32_t tlen = 0;                 /* T(0) = empty string */
    uint32_t pos = 0;
    for (uint8_t i = 1; pos < L; i++) {
        uint32_t chunk = 32;
        if (L - pos < chunk) chunk = L - pos;
        /* T(i) = HMAC(PRK, T(i-1) || info || i)  -- HMAC, not bare SHA-256 */
        uint8_t msg[160];              /* 32 + info + 1; TLS HkdfLabel <= 130 */
        uint32_t mlen = 0;
        if (tlen) { cmemcpy(msg, t, tlen); mlen += tlen; }
        uint32_t inf = infolen;
        if (inf > 120) inf = 120;      /* keep within msg[160] */
        cmemcpy(msg + mlen, info, inf); mlen += inf;
        msg[mlen++] = i;
        hmac_sha256(prk, 32, msg, mlen, t);
        cmemcpy(out + pos, t, chunk);
        pos += chunk;
        tlen = 32;
    }
}
