/* bignum.c - Fixed 2048-bit big integers for RSA signature verification.
 * Little-endian uint32 limbs, schoolbook multiply + binary long-division mod.
 * Correctness-first (RSA verify happens once per TLS handshake).
 * No large stack arrays (kernel has no __chkstk_ms): work buffers are static.
 */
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

/* Big-endian bytes -> little-endian limb array (BN_WORDS). */
void bn_from_bytes(bignum_t *n, const uint8_t *b, uint32_t len) {
    cmemset(n->w, 0, sizeof(n->w));
    if (len > BN_WORDS*4) { b += len - BN_WORDS*4; len = BN_WORDS*4; }
    for (uint32_t i=0;i<len;i++) {
        uint32_t byte = b[len-1-i];
        n->w[i/4] |= byte << ((i%4)*8);
    }
}

static int bn_bits_n(const uint32_t *w, int n) {
    for (int i=n-1;i>=0;i--)
        if (w[i]) {
            uint32_t v=w[i]; int b=0;
            while (v) { v>>=1; b++; }
            return i*32+b;
        }
    return 0;
}
static int bn_bits(const uint32_t *w) { return bn_bits_n(w, BN_WORDS); }

/* r = a * b (2N limbs).  Work in static scratch. */
static void bn_mul(uint32_t *r, const uint32_t *a, const uint32_t *b) {
    /* schoolbook with per-row carry: r[i+j] stays 32-bit, carry is 64-bit */
    cmemset(r,0,sizeof(uint32_t)*(BN_WORDS*2));
    for (int i=0;i<BN_WORDS;i++) {
        uint64_t carry=0;
        for (int j=0;j<BN_WORDS;j++) {
            uint64_t cur=(uint64_t)r[i+j] + (uint64_t)a[i]*b[j] + carry;
            r[i+j]=(uint32_t)cur;
            carry=cur>>32;
        }
        int k=i+BN_WORDS;
        while (carry && k<BN_WORDS*2) {
            uint64_t cur=(uint64_t)r[k]+carry;
            r[k]=(uint32_t)cur; carry=cur>>32; k++;
        }
    }
}

/* r = a mod m, using binary long division.  a has 2N limbs. */
static void bn_mod(uint32_t *r, const uint32_t *a, const uint32_t *m) {
    static uint32_t src[BN_WORDS*2], rem[BN_WORDS*2], mod[BN_WORDS*2];
    cmemcpy(src,a,sizeof(uint32_t)*BN_WORDS*2);
    cmemset(rem,0,sizeof(rem));
    cmemcpy(mod,m,sizeof(uint32_t)*BN_WORDS);
    cmemset(mod+BN_WORDS,0,sizeof(uint32_t)*BN_WORDS);
    int mbits=bn_bits(mod);
    if (mbits<=0) { cmemset(r,0,sizeof(uint32_t)*BN_WORDS); return; }
    int abits=bn_bits_n(src, BN_WORDS*2);
    for (int bit=abits-1;bit>=0;bit--) {
        /* rem <<= 1 */
        int carryin = (src[bit/32]>>(bit%32))&1;
        for (int i=0;i<BN_WORDS*2;i++) {
            uint32_t v=rem[i];
            rem[i]=(v<<1)|carryin;
            carryin=(v>>31)&1;
        }
        /* if rem >= mod: rem -= mod  (equal counts as >=, so start ge=1) */
        int ge=1;
        for (int i=BN_WORDS*2-1;i>=0;i--) {
            if (rem[i]>mod[i]) { ge=1; break; }
            if (rem[i]<mod[i]) { ge=0; break; }
        }
        if (ge) {
            uint32_t borrow=0;
            for (int i=0;i<BN_WORDS*2;i++) {
                uint64_t sub=(uint64_t)mod[i]+borrow;
                uint64_t rv=rem[i];
                if (rv<sub) { rem[i]=(uint32_t)((rv+(1ULL<<32))-sub); borrow=1; }
                else { rem[i]=(uint32_t)(rv-sub); borrow=0; }
            }
        }
    }
    cmemcpy(r,rem,sizeof(uint32_t)*BN_WORDS);
}

/* result = base^exp mod mod  (exp is a small uint32, e.g. 65537) */
uint32_t bn_modexp(bignum_t *result, const bignum_t *base, uint32_t exp,
                   const bignum_t *mod) {
    static uint32_t prod[BN_WORDS*2];
    static uint32_t acc[BN_WORDS], b[BN_WORDS];
    cmemcpy(b,base->w,sizeof(uint32_t)*BN_WORDS);
    cmemset(acc,0,sizeof(acc)); acc[0]=1;
    uint32_t e=exp;
    while (e) {
        if (e&1) {
            bn_mul(prod,acc,b);
            bn_mod(acc,prod,mod->w);
        }
        e>>=1;
        if (e) {
            bn_mul(prod,b,b);
            bn_mod(b,prod,mod->w);
        }
    }
    cmemcpy(result->w,acc,sizeof(uint32_t)*BN_WORDS);
    return 0;
}
