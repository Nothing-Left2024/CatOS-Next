/* chacha20.c - ChaCha20-Poly1305 AEAD (IETF, 12-byte nonce), RFC 8439.
 * Self-contained for the freestanding kernel; host-testable.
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

#define ROTL(v,n) (((v)<<(n))|((v)>>(32-(n))))
#define QR(a,b,c,d) do { \
    a+=b; d^=a; d=ROTL(d,16); c+=d; b^=c; b=ROTL(b,12); \
    a+=b; d^=a; d=ROTL(d,8);  c+=d; b^=c; b=ROTL(b,7);  \
} while(0)

static uint32_t ld32(const uint8_t *p) {
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static void st32(uint8_t *p, uint32_t v) {
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24);
}

/* ChaCha20 block function: key[32], nonce12, counter -> 64-byte keystream */
static void chacha_block(const uint8_t key[32], const uint8_t nonce[12],
                         uint32_t counter, uint8_t out[64]) {
    static const char sigma[] = "expand 32-byte k";
    uint32_t s[16];
    s[0]=ld32((const uint8_t*)sigma); s[1]=ld32((const uint8_t*)sigma+4);
    s[2]=ld32((const uint8_t*)sigma+8); s[3]=ld32((const uint8_t*)sigma+12);
    for (int i=0;i<8;i++) s[4+i]=ld32(key+i*4);
    s[12]=counter;
    for (int i=0;i<3;i++) s[13+i]=ld32(nonce+i*4);
    uint32_t x[16]; cmemcpy(x,s,64);
    for (int r=0;r<10;r++) {              /* 20 rounds = 10 double rounds */
        QR(x[0],x[4],x[8],x[12]); QR(x[1],x[5],x[9],x[13]);
        QR(x[2],x[6],x[10],x[14]); QR(x[3],x[7],x[11],x[15]);
        QR(x[0],x[5],x[10],x[15]); QR(x[1],x[6],x[11],x[12]);
        QR(x[2],x[7],x[8],x[13]); QR(x[3],x[4],x[9],x[14]);
    }
    for (int i=0;i<16;i++) st32(out+i*4, x[i]+s[i]);
}

static void chacha20_xor(const uint8_t key[32], const uint8_t nonce[12],
                         const uint8_t *in, uint8_t *out, uint32_t len) {
    uint8_t ks[64];
    uint32_t counter = 1;                 /* counter starts at 1 for IETF AEAD */
    while (len) {
        chacha_block(key, nonce, counter++, ks);
        uint32_t n = len < 64 ? len : 64;
        for (uint32_t i=0;i<n;i++) out[i] = in[i] ^ ks[i];
        in+=n; out+=n; len-=n;
    }
}

/* ---- Poly1305 (RFC 8439), poly1305-donna 32-bit style ---- */
typedef struct {
    uint32_t r[5];
    uint32_t s[4];
    uint32_t h[5];
    uint8_t  buf[16];
    uint32_t buflen;
} poly1305_ctx;

static void poly_init(poly1305_ctx *p, const uint8_t key[32]) {
    p->r[0] = ld32(key)    & 0x3ffffff;
    p->r[1] = (ld32(key+3) >> 2) & 0x3ffff03;
    p->r[2] = (ld32(key+6) >> 4) & 0x3ffc0ff;
    p->r[3] = (ld32(key+9) >> 6) & 0x3f03fff;
    p->r[4] = (ld32(key+12) >> 8) & 0x00fffff;
    p->s[0]=ld32(key+16); p->s[1]=ld32(key+20);
    p->s[2]=ld32(key+24); p->s[3]=ld32(key+28);
    for (int i=0;i<5;i++) p->h[i]=0;
    p->buflen=0;
}

/* h = (h + block) * r mod (2^130 - 5).  hibit is 1<<24 for a full final
 * block (the 2^128 bit), 0 for a padded partial block.  Following the
 * poly1305-donna 32-bit layout: block words add into h0..h3 at 32-bit, then
 * carry down; r limbs are 26-bit at offsets 0/3/6/9/12. */
static void poly_block(poly1305_ctx *p, const uint8_t block[16], uint32_t hibit) {
    uint32_t h0=p->h[0],h1=p->h[1],h2=p->h[2],h3=p->h[3],h4=p->h[4];
    /* 16-byte block -> 5 overlapping 26-bit limbs (base 2^26). */
    uint64_t t4;
    uint64_t t0 = (uint64_t)h0 + (uint64_t)(ld32(block)    & 0x3ffffff);
    uint64_t t1 = (uint64_t)h1 + (uint64_t)((ld32(block+3) >> 2) & 0x3ffffff);
    uint64_t t2 = (uint64_t)h2 + (uint64_t)((ld32(block+6) >> 4) & 0x3ffffff);
    uint64_t t3 = (uint64_t)h3 + (uint64_t)((ld32(block+9) >> 6) & 0x3ffffff);
    uint32_t c;
    h0=(uint32_t)t0&0x3ffffff; t1+=t0>>26;
    h1=(uint32_t)t1&0x3ffffff; t2+=t1>>26;
    h2=(uint32_t)t2&0x3ffffff; t3+=t2>>26;
    h3=(uint32_t)t3&0x3ffffff; t4=(uint64_t)h4 + (uint64_t)((ld32(block+12)>>8)&0x3ffffff) + (uint64_t)(t3>>26) + (uint64_t)hibit;
    h4=(uint32_t)t4;
    c=h4>>26; h4&=0x3ffffff; h0+=c*5;
    c=h0>>26; h0&=0x3ffffff; h1+=c;
    uint64_t d0=(uint64_t)h0*p->r[0]+(uint64_t)h1*p->r[4]*5+(uint64_t)h2*p->r[3]*5+(uint64_t)h3*p->r[2]*5+(uint64_t)h4*p->r[1]*5;
    uint64_t d1=(uint64_t)h0*p->r[1]+(uint64_t)h1*p->r[0]+(uint64_t)h2*p->r[4]*5+(uint64_t)h3*p->r[3]*5+(uint64_t)h4*p->r[2]*5;
    uint64_t d2=(uint64_t)h0*p->r[2]+(uint64_t)h1*p->r[1]+(uint64_t)h2*p->r[0]+(uint64_t)h3*p->r[4]*5+(uint64_t)h4*p->r[3]*5;
    uint64_t d3=(uint64_t)h0*p->r[3]+(uint64_t)h1*p->r[2]+(uint64_t)h2*p->r[1]+(uint64_t)h3*p->r[0]+(uint64_t)h4*p->r[4]*5;
    uint64_t d4=(uint64_t)h0*p->r[4]+(uint64_t)h1*p->r[3]+(uint64_t)h2*p->r[2]+(uint64_t)h3*p->r[1]+(uint64_t)h4*p->r[0];
    c=(uint32_t)(d0>>26); h0=(uint32_t)d0&0x3ffffff; d1+=c;
    c=(uint32_t)(d1>>26); h1=(uint32_t)d1&0x3ffffff; d2+=c;
    c=(uint32_t)(d2>>26); h2=(uint32_t)d2&0x3ffffff; d3+=c;
    c=(uint32_t)(d3>>26); h3=(uint32_t)d3&0x3ffffff; d4+=c;
    c=(uint32_t)(d4>>26); h4=(uint32_t)d4&0x3ffffff; h0+=c*5;
    c=h0>>26; h0&=0x3ffffff; h1+=c;
    p->h[0]=h0; p->h[1]=h1; p->h[2]=h2; p->h[3]=h3; p->h[4]=h4;
}

/* Stream bytes, but always keep the last 1..16 bytes buffered so final()
 * can apply the correct high bit.  This avoids a full-block boundary case. */
static void poly_update(poly1305_ctx *p, const uint8_t *m, uint32_t len) {
    while (p->buflen + len > 16) {
        uint32_t n = 16 - p->buflen;
        cmemcpy(p->buf + p->buflen, m, n);
        poly_block(p, p->buf, 1<<24);
        m += n; len -= n; p->buflen = 0;
    }
    cmemcpy(p->buf + p->buflen, m, len);
    p->buflen += len;
}

static void poly_final(poly1305_ctx *p, uint8_t tag[16]) {
    if (p->buflen == 0) {
        /* empty message: nothing to absorb */
    } else if (p->buflen == 16) {
        poly_block(p, p->buf, 1<<24);       /* exact full block */
    } else {
        uint8_t block[16];
        cmemset(block, 0, 16);
        cmemcpy(block, p->buf, p->buflen);
        block[p->buflen] = 1;               /* 2^128 bit */
        poly_block(p, block, 0);
    }
    uint32_t h0=p->h[0],h1=p->h[1],h2=p->h[2],h3=p->h[3],h4=p->h[4];
    uint32_t c = h1>>26; h1&=0x3ffffff; h2+=c;
    c=h2>>26; h2&=0x3ffffff; h3+=c;
    c=h3>>26; h3&=0x3ffffff; h4+=c;
    c=h4>>26; h4&=0x3ffffff; h0+=c*5;
    c=h0>>26; h0&=0x3ffffff; h1+=c;
    uint32_t f0 = h0        | (h1 << 26);
    uint32_t f1 = (h1 >> 6) | (h2 << 20);
    uint32_t f2 = (h2 >> 12)| (h3 << 14);
    uint32_t f3 = (h3 >> 18)| (h4 << 8);
    uint64_t g0=(uint64_t)f0 + p->s[0];
    uint64_t g1=(uint64_t)f1 + p->s[1] + (g0>>32);
    uint64_t g2=(uint64_t)f2 + p->s[2] + (g1>>32);
    uint64_t g3=(uint64_t)f3 + p->s[3] + (g2>>32);
    st32(tag,   (uint32_t)g0);
    st32(tag+4, (uint32_t)g1);
    st32(tag+8, (uint32_t)g2);
    st32(tag+12,(uint32_t)g3);
}

/* AEAD: derive one-time poly key from counter=0 block */
static void aead_poly(const uint8_t key[32], const uint8_t nonce[12],
                      const uint8_t *aad, uint32_t aadlen,
                      const uint8_t *cipher, uint32_t clen, uint8_t tag[16]) {
    uint8_t polykey[64]; chacha_block(key,nonce,0,polykey);
    poly1305_ctx p; poly_init(&p, polykey);
    static const uint8_t zpad[16] = {0};
    poly_update(&p, aad, aadlen);
    uint32_t apad = (16 - (aadlen & 15)) & 15;
    if (apad) poly_update(&p, zpad, apad);
    poly_update(&p, cipher, clen);
    uint32_t cpad = (16 - (clen & 15)) & 15;
    if (cpad) poly_update(&p, zpad, cpad);
    uint8_t lens[16];
    /* RFC 8439: 64-bit LE aad length then 64-bit LE cipher length. */
    st32(lens,(uint32_t)aadlen); st32(lens+4,0);
    st32(lens+8,(uint32_t)clen); st32(lens+12,0);
    poly_update(&p, lens, 16);
    poly_final(&p, tag);
    cmemset(polykey,0,64);
}

int chacha20_poly1305_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                              const uint8_t *aad, uint32_t aadlen,
                              const uint8_t *plain, uint8_t *cipher,
                              uint32_t len, uint8_t tag[16]) {
    chacha20_xor(key,nonce,plain,cipher,len);
    aead_poly(key,nonce,aad,aadlen,cipher,len,tag);
    return 0;
}

int chacha20_poly1305_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                              const uint8_t *aad, uint32_t aadlen,
                              const uint8_t *cipher, uint8_t *plain,
                              uint32_t len, const uint8_t tag[16]) {
    uint8_t expect[16];
    aead_poly(key,nonce,aad,aadlen,cipher,len,expect);
    uint8_t diff=0; for(int i=0;i<16;i++) diff|=expect[i]^tag[i];
    if (diff) return -1;
    chacha20_xor(key,nonce,cipher,plain,len);
    return 0;
}
