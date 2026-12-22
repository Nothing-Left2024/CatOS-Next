/* tls.c - TLS 1.3 (RFC 8446) key schedule + record layer (T1).
 * Freestanding kernel; host-testable with -DCRYPTO_HOST_TEST.
 */
#include "tls.h"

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

/* Static scratch buffers: the kernel has no __chkstk_ms stack-probe helper,
 * so large stack arrays (16 KiB TLS records) must be static.  The record
 * layer is not reentrant. */
static uint8_t tls_scratch_pt[TLS_REC_MAX + 1];
static uint8_t tls_scratch_tmp[TLS_REC_MAX + 1];

/* HKDF-Expand-Label(secret, label, context, L):
 *   struct { uint16 length; opaque label<7..255>; opaque context<0..255>; }
 *   label = "tls13 " + label */
void tls_hkdf_expand_label(const uint8_t secret[32], const char *label,
                           const uint8_t *context, uint32_t ctxlen,
                           uint8_t *out, uint32_t L) {
    uint8_t full[128];
    uint32_t fl = 0;
    const char pre[] = "tls13 ";
    for (uint32_t i=0; pre[i]; i++) full[fl++] = (uint8_t)pre[i];
    for (uint32_t i=0; label[i]; i++) full[fl++] = (uint8_t)label[i];
    uint32_t lablen = fl;
    uint32_t ctx = ctxlen; if (ctx > 64) ctx = 64;
    for (uint32_t i=0;i<ctx;i++) full[fl++] = context ? context[i] : 0;
    uint8_t hkdfinfo[132];
    hkdfinfo[0] = (uint8_t)(L >> 8);
    hkdfinfo[1] = (uint8_t)L;
    hkdfinfo[2] = (uint8_t)lablen;
    cmemcpy(hkdfinfo+3, full, lablen);
    hkdfinfo[3+lablen] = (uint8_t)ctx;
    cmemcpy(hkdfinfo+4+lablen, full+lablen, ctx);
    hkdf_expand(secret, hkdfinfo, 4+lablen+ctx, out, L);
}

void tls_derive_secret(const uint8_t secret[32], const char *label,
                       const uint8_t th[32], uint8_t out[32]) {
    uint8_t zerohash[32];
    if (!th) { sha256((const uint8_t*)"", 0, zerohash); th = zerohash; }
    tls_hkdf_expand_label(secret, label, th, 32, out, 32);
}

void tls_key_schedule(const uint8_t ecdhe[32], const uint8_t th[32],
                      tls_keys_t *keys) {
    uint8_t zero[32]; cmemset(zero,0,32);
    uint8_t early[32], derived[32], hs_secret[32];
    /* early_secret = HKDF-Extract(0, 0)  (no PSK) */
    hkdf_extract(zero, 32, zero, 32, early);
    /* derived = Derive-Secret(early_secret, "derived", "") */
    tls_derive_secret(early, "derived", 0, derived);
    /* handshake_secret = HKDF-Extract(derived, ECDHE) */
    hkdf_extract(derived, 32, ecdhe, 32, hs_secret);
    /* c_hs / s_hs traffic secrets */
    uint8_t c_hs[32], s_hs[32];
    tls_derive_secret(hs_secret, "c hs traffic", th, c_hs);
    tls_derive_secret(hs_secret, "s hs traffic", th, s_hs);
    tls_hkdf_expand_label(c_hs, "key", 0, 0, keys->c_hs_key, 32);
    tls_hkdf_expand_label(s_hs, "key", 0, 0, keys->s_hs_key, 32);
    tls_hkdf_expand_label(c_hs, "iv", 0, 0, keys->c_hs_iv, 12);
    tls_hkdf_expand_label(s_hs, "iv", 0, 0, keys->s_hs_iv, 12);
    /* master_secret = HKDF-Extract(Derive-Secret(hs,"derived",""), 0) */
    uint8_t hs_derived[32];
    tls_derive_secret(hs_secret, "derived", 0, hs_derived);
    hkdf_extract(hs_derived, 32, zero, 32, keys->master);
    keys->c_hs_seq = 0; keys->s_hs_seq = 0;
    keys->c_ap_seq = 0; keys->s_ap_seq = 0;
    keys->established = 0;
    cmemset(keys->c_ap_key,0,32); cmemset(keys->s_ap_key,0,32);
    cmemset(keys->c_ap_iv,0,12); cmemset(keys->s_ap_iv,0,12);
}

void tls_application_secrets(tls_keys_t *keys, const uint8_t th[32]) {
    uint8_t c_ap[32], s_ap[32];
    tls_derive_secret(keys->master, "c ap traffic", th, c_ap);
    tls_derive_secret(keys->master, "s ap traffic", th, s_ap);
    tls_hkdf_expand_label(c_ap, "key", 0, 0, keys->c_ap_key, 32);
    tls_hkdf_expand_label(s_ap, "key", 0, 0, keys->s_ap_key, 32);
    tls_hkdf_expand_label(c_ap, "iv", 0, 0, keys->c_ap_iv, 12);
    tls_hkdf_expand_label(s_ap, "iv", 0, 0, keys->s_ap_iv, 12);
    keys->c_ap_seq = 0; keys->s_ap_seq = 0;
    keys->established = 1;
}

/* record nonce = iv XOR seq (12 bytes) */
static void record_nonce(const uint8_t iv[12], uint64_t seq, uint8_t nonce[12]) {
    for (int i=0;i<12;i++) nonce[i] = iv[i];
    for (int i=0;i<8;i++) nonce[11-i] ^= (uint8_t)(seq >> (i*8));
}

/* Pick the active key/iv/seq for a direction. */
static void pick_key(tls_keys_t *k, int server_to_client, int sending,
                     const uint8_t **key, const uint8_t **iv, uint64_t **seq) {
    if (k->established) {
        if (server_to_client) { *key=k->s_ap_key; *iv=k->s_ap_iv; *seq=&k->s_ap_seq; }
        else                  { *key=k->c_ap_key; *iv=k->c_ap_iv; *seq=&k->c_ap_seq; }
    } else {
        if (server_to_client) { *key=k->s_hs_key; *iv=k->s_hs_iv; *seq=&k->s_hs_seq; }
        else                  { *key=k->c_hs_key; *iv=k->c_hs_iv; *seq=&k->c_hs_seq; }
    }
    (void)sending;
}

int tls_seal_record(tls_keys_t *keys, int server_to_client,
                    const uint8_t *plain, uint32_t len, int inner_type,
                    uint8_t *out, uint32_t outmax) {
    const uint8_t *key, *iv; uint64_t *seqp;
    pick_key(keys, server_to_client, 1, &key, &iv, &seqp);
    uint64_t seq = (*seqp)++;
    if (len > TLS_REC_MAX) return TLS_ERR;
    uint32_t total = len + 1 + 16;
    if (outmax < total + 5) return TLS_ERR;
    uint8_t *pt = tls_scratch_pt;
    cmemcpy(pt, plain, len);
    pt[len] = (uint8_t)inner_type;
    uint8_t nonce[12]; record_nonce(iv, seq, nonce);
    uint8_t aad2[5] = { 0x17, 0x03, 0x03, (uint8_t)(total>>8), (uint8_t)total };
    uint8_t tag[16];
    chacha20_poly1305_encrypt(key, nonce, aad2, 5, pt, out+5, len+1, tag);
    out[0]=0x17; out[1]=0x03; out[2]=0x03;
    out[3]=(uint8_t)(total>>8); out[4]=(uint8_t)total;
    cmemcpy(out+5+len+1, tag, 16);
    return (int)(total+5);
}

int tls_open_record(tls_keys_t *keys, int server_to_client,
                    const uint8_t *rec, uint32_t reclen,
                    uint8_t *plain, uint32_t plainmax, int *inner_type) {
    if (reclen < 5) return TLS_ERR_WANT_MORE;
    uint32_t rlen = ((uint32_t)rec[3]<<8) | rec[4];
    if (rlen > TLS_REC_MAX + 17 || reclen < 5 + rlen) return TLS_ERR_WANT_MORE;
    const uint8_t *key, *iv; uint64_t *seqp;
    pick_key(keys, server_to_client, 0, &key, &iv, &seqp);
    uint64_t seq = (*seqp)++;
    uint8_t nonce[12]; record_nonce(iv, seq, nonce);
    uint8_t aad2[5] = { rec[0], rec[1], rec[2], rec[3], rec[4] };
    uint32_t ctlen = rlen - 16;
    if (ctlen > TLS_REC_MAX+1) return TLS_ERR;
    uint8_t tag[16]; cmemcpy(tag, rec+5+ctlen, 16);
    uint8_t *tmp = tls_scratch_tmp;
    if (chacha20_poly1305_decrypt(key, nonce, aad2, 5, rec+5, tmp, ctlen, tag))
        return TLS_ERR_VERIFY;
    if (ctlen < 1) return TLS_ERR;
    *inner_type = tmp[ctlen-1];
    uint32_t plen = ctlen - 1;
    if (plen > plainmax) return TLS_ERR;
    cmemcpy(plain, tmp, plen);
    return (int)plen;
}
