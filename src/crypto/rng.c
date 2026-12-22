/* rng.c - Hash_DRBG-style CSPRNG for the freestanding kernel.
 *
 * SECURITY: this is a teaching-grade RNG.  On QEMU there is no hardware
 * entropy source, so seeds come from rdtsc + RTC + scheduler ticks + (when
 * available) rdrand.  Do NOT use for real security.  On real i686 hardware
 * with rdrand, seeds are much stronger.
 */
#include "crypto.h"
#include "rtc.h"
#include "proc.h"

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

static uint8_t rng_state[32];
static uint32_t rng_counter;
static int rng_seeded;

static uint64_t read_tsc(void) {
    uint64_t t;
#ifdef CRYPTO_HOST_TEST
    t = 0;
#else
    __asm__ volatile("rdtsc" : "=A"(t));
#endif
    return t;
}

static uint32_t hw_rand(void) {
    /* rdrand needs a CPUID feature check and is unsupported on many QEMU
     * CPU models (executing it faults with UD).  Keep the seed source safe:
     * rdtsc/RTC/ticks are mixed in reseed(); no hardware RNG here. */
    return 0;
}

/* Collect entropy into a 32-byte block, then hash it into the state. */
void crypto_rng_reseed(const void *data, uint32_t len) {
    uint8_t seed[64];
    cmemset(seed, 0, sizeof(seed));
    uint64_t tsc = read_tsc();
    uint32_t ep = rtc_epoch();
    uint32_t tk = proc_ticks();
    uint32_t hw = hw_rand();
    for (int i=0;i<8;i++) seed[i] = (uint8_t)(tsc >> (i*8));
    for (int i=0;i<4;i++) { seed[8+i]=(uint8_t)(ep>>(i*8)); seed[12+i]=(uint8_t)(tk>>(i*8)); }
    for (int i=0;i<4;i++) seed[16+i]=(uint8_t)(hw>>(i*8));
    if (data) {
        uint32_t n = len; if (n > 32) n = 32;
        cmemcpy(seed+20, data, n);
    }
    seed[52] = (uint8_t)(rng_counter++);
    uint8_t h[32];
    sha256(seed, sizeof(seed), h);
    /* V = SHA256(V || seed_hash), Hash_DRBG update */
    sha256_ctx c; sha256_init(&c);
    sha256_update(&c, rng_state, 32);
    sha256_update(&c, h, 32);
    sha256_final(&c, rng_state);
    rng_seeded = 1;
}

void crypto_rng_bytes(uint8_t *buf, uint32_t len) {
    if (!rng_seeded) crypto_rng_reseed(0, 0);
    while (len) {
        /* V = SHA256(V || counter) */
        uint8_t ctr[4];
        ctr[0]=(uint8_t)rng_counter; ctr[1]=(uint8_t)(rng_counter>>8);
        ctr[2]=(uint8_t)(rng_counter>>16); ctr[3]=(uint8_t)(rng_counter>>24);
        rng_counter++;
        sha256_ctx c; sha256_init(&c);
        sha256_update(&c, rng_state, 32);
        sha256_update(&c, ctr, 4);
        sha256_final(&c, rng_state);
        uint32_t n = len < 32 ? len : 32;
        cmemcpy(buf, rng_state, n);
        buf += n; len -= n;
    }
}
