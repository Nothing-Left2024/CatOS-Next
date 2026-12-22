/* x25519.c - Curve25519 scalar multiplication (RFC 7748).
 * Field elements: 16 limbs radix 2^16 (i64).  Every operation fully carries
 * via car25519 so limbs stay canonical [0,0xffff], avoiding accumulation
 * overflow on i386 (no __int128).  Host-testable with -DCRYPTO_HOST_TEST.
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

typedef int64_t i64;
typedef i64 gf[16];

/* Full carry into canonical radix-2^16 limbs.  Input limbs can be negative
 * or up to ~2^32.  Reduce mod 2^255-19 (2^256 == 38). */
static void car(gf o) {
    i64 c;
    for (int pass=0;pass<3;pass++) {
        for (int i=0;i<15;i++) { c=o[i]>>16; o[i+1]+=c; o[i]&=0xffff; }
        /* limb15 covers bits 240..255: 2^255 == 19, so fold at bit 15. */
        c=o[15]>>15; o[15]&=0x7fff; o[0]+=19*c;
    }
}
static void fadd(gf r, const gf a, const gf b) {
    for(int i=0;i<16;i++) r[i]=a[i]+b[i]; car(r);
}
static void fsub(gf r, const gf a, const gf b) {
    for(int i=0;i<16;i++) r[i]=a[i]-b[i]; car(r);
}
static void fmul(gf r, const gf a, const gf b) {
    i64 t[31]; cmemset(t,0,sizeof(t));
    for(int i=0;i<16;i++) for(int j=0;j<16;j++) t[i+j]+=a[i]*b[j];
    for(int i=16;i<31;i++) t[i-16]+=38*t[i];
    car(t);
    for(int i=0;i<16;i++) r[i]=t[i];
}
static void fsqr(gf r, const gf a) { fmul(r,a,a); }
static void finv(gf r, const gf a) {
    static const uint8_t e[32] = {
        0xeb,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
        0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x7f
    };
    gf c; cmemset(c,0,sizeof(c)); c[0]=1;
    for(int b=254;b>=0;b--) { fsqr(c,c); if((e[b>>3]>>(b&7))&1) fmul(c,c,a); }
    cmemcpy(r,c,sizeof(gf));
}
static void cswap(gf p, gf q, int b) {
    i64 m = -(i64)b;
    for(int i=0;i<16;i++) { i64 t=m&(p[i]^q[i]); p[i]^=t; q[i]^=t; }
}
static void pack(uint8_t *o, const gf a) {
    gf t; cmemcpy(t,a,sizeof(gf)); car(t);
    /* conditional subtract p (2^255-19) if t >= p */
    gf m;
    m[0]=t[0]-0xffed;
    for(int i=1;i<15;i++){ m[i]=t[i]-0xffff-((m[i-1]>>16)&1); m[i-1]&=0xffff; }
    m[15]=t[15]-0x7fff-((m[14]>>16)&1);
    /* if m[15] high bit not set, t >= p so t-p (m) is valid -> use m */
    int swap_to_m = (((m[15]>>16)&1) == 0) ? 1 : 0;
    cswap(t,m,swap_to_m);
    for(int i=0;i<16;i++){ o[2*i]=(uint8_t)t[i]; o[2*i+1]=(uint8_t)(t[i]>>8); }
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
    uint8_t s[32]; cmemcpy(s,scalar,32);
    s[0]&=248; s[31]&=127; s[31]|=64;
    gf x,x2,z2,x3,z3,A,AA,B,BB,E,C,D,DA,CB,t;
    static const gf a24 = {121665};
    cmemset(x,0,sizeof(x));
    for(int i=0;i<16;i++) x[i]=(i64)point[2*i]|((i64)point[2*i+1]<<8);
    x[15]&=0x7fff; car(x);
    cmemset(x2,0,sizeof(x2)); x2[0]=1;
    cmemset(z2,0,sizeof(z2));
    cmemcpy(x3,x,sizeof(gf));
    cmemset(z3,0,sizeof(z3)); z3[0]=1;
    int swap=0;
    for(int pos=254;pos>=0;pos--) {
        int bit=(s[pos>>3]>>(pos&7))&1;
        swap^=bit; cswap(x2,x3,swap); cswap(z2,z3,swap); swap=bit;
        fadd(A,x2,z2); fsqr(AA,A);
        fsub(B,x2,z2); fsqr(BB,B);
        fsub(E,AA,BB);
        fadd(C,x3,z3); fsub(D,x3,z3);
        fmul(DA,D,A); fmul(CB,C,B);
        fadd(x3,DA,CB); fsqr(x3,x3);
        fsub(t,DA,CB); fsqr(t,t); fmul(z3,x,t);
        fmul(x2,AA,BB);
        fmul(t,E,a24); fadd(t,AA,t); fmul(z2,E,t);   /* E*(AA + 121665*E) */
    }
    cswap(x2,x3,swap); cswap(z2,z3,swap);
    finv(t,z2); fmul(x2,x2,t);
    pack(out,x2);
}

void x25519_base(uint8_t out[32], const uint8_t scalar[32]) {
    static const uint8_t base[32]={9,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
                                   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
    x25519(out,scalar,base);
}
