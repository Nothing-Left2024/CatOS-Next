/* sha256.c - SHA-256, self-contained for the freestanding kernel.
 * Host-testable: compile with -DCRYPTO_HOST_TEST to use libc helpers.
 */
#include "crypto.h"

#ifdef CRYPTO_HOST_TEST
#include <string.h>
#define cmemcpy memcpy
#define cmemset memset
#else
static void cmemcpy(void *d, const void *s, uint32_t n) {
    uint8_t *dd = (uint8_t *)d; const uint8_t *ss = (const uint8_t *)s;
    for (uint32_t i = 0; i < n; i++) dd[i] = ss[i];
}
static void cmemset(void *d, int v, uint32_t n) {
    uint8_t *dd = (uint8_t *)d;
    for (uint32_t i = 0; i < n; i++) dd[i] = (uint8_t)v;
}
#endif

static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

#define ROR(x,n) (((x)>>(n))|((x)<<(32-(n))))
#define CH(x,y,z)  (((x)&(y))^(~(x)&(z)))
#define MAJ(x,y,z) (((x)&(y))^((x)&(z))^((y)&(z)))
#define BSIG0(x) (ROR(x,2)^ROR(x,13)^ROR(x,22))
#define BSIG1(x) (ROR(x,6)^ROR(x,11)^ROR(x,25))
#define SSIG0(x) (ROR(x,7)^ROR(x,18)^((x)>>3))
#define SSIG1(x) (ROR(x,17)^ROR(x,19)^((x)>>10))

void sha256_init(sha256_ctx *c) {
    c->h[0]=0x6a09e667; c->h[1]=0xbb67ae85; c->h[2]=0x3c6ef372; c->h[3]=0xa54ff53a;
    c->h[4]=0x510e527f; c->h[5]=0x9b05688c; c->h[6]=0x1f83d9ab; c->h[7]=0x5be0cd19;
    c->used = 0; c->total = 0;
}

static void sha256_block(sha256_ctx *c, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)block[i*4]<<24)|((uint32_t)block[i*4+1]<<16)|
               ((uint32_t)block[i*4+2]<<8)|(uint32_t)block[i*4+3];
    for (int i = 16; i < 64; i++)
        w[i] = SSIG1(w[i-2]) + w[i-7] + SSIG0(w[i-15]) + w[i-16];
    uint32_t a=c->h[0],b=c->h[1],cc=c->h[2],d=c->h[3],
             e=c->h[4],f=c->h[5],g=c->h[6],h=c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + BSIG1(e) + CH(e,f,g) + K[i] + w[i];
        uint32_t t2 = BSIG0(a) + MAJ(a,b,cc);
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=d;
    c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h;
}

void sha256_update(sha256_ctx *c, const uint8_t *data, uint32_t len) {
    c->total += len;
    if (c->used) {
        uint32_t need = 64 - c->used;
        uint32_t take = need < len ? need : len;
        cmemcpy(c->block + c->used, data, take);
        c->used += take; data += take; len -= take;
        if (c->used == 64) { sha256_block(c, c->block); c->used = 0; }
    }
    while (len >= 64) { sha256_block(c, data); data += 64; len -= 64; }
    if (len) { cmemcpy(c->block, data, len); c->used = len; }
}

void sha256_final(sha256_ctx *c, uint8_t out[32]) {
    uint64_t bits = c->total * 8;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->used != 56) sha256_update(c, &zero, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - i*8));
    /* append length without re-counting into total */
    for (int i = 0; i < 8; i++) c->block[c->used + i] = lenb[i];
    sha256_block(c, c->block);
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(c->h[i]>>24);
        out[i*4+1] = (uint8_t)(c->h[i]>>16);
        out[i*4+2] = (uint8_t)(c->h[i]>>8);
        out[i*4+3] = (uint8_t)(c->h[i]);
    }
}

void sha256(const uint8_t *data, uint32_t len, uint8_t out[32]) {
    sha256_ctx c; sha256_init(&c); sha256_update(&c, data, len); sha256_final(&c, out);
}
