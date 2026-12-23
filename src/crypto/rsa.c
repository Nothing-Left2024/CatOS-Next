/* rsa.c - RSA PKCS#1 v1.5 and RSA-PSS signature verification (e=65537).
 * v1.5: em = sig^e mod n == 0x00 01 FF..FF 00 || SHA-256 DigestInfo.
 * PSS:  EMSA-PSS-VERIFY (RFC 8017 §9.1.2), SHA-256 / MGF1-SHA256,
 *       used by TLS 1.3 CertificateVerify (rsa_pss_rsae_sha256).
 */
#include "crypto.h"

/* DER DigestInfo prefix for SHA-256:
 * SEQUENCE { SEQUENCE { OID 2.16.840.1.101.3.4.2.1, NULL }, OCTET STRING */
static const uint8_t sha256_prefix[] = {
    0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x01,
    0x05,0x00,0x04,0x20
};
#define SHA256_PREFIX_LEN 19

/* cmp_em: constant-time-ish compare of expected DigestInfo + digest at em. */
static int check_pkcs1(const uint8_t *em, uint32_t emlen,
                        const uint8_t *digest, uint32_t digestlen) {
    if (emlen < SHA256_PREFIX_LEN + digestlen + 11) return -1;
    if (em[0]!=0x00 || em[1]!=0x01) return -1;
    /* skip FF padding */
    uint32_t i=2;
    while (i<emlen && em[i]==0xff) i++;
    if (i<11 || em[i]!=0x00) return -1;
    i++;
    /* DigestInfo prefix */
    if (emlen - i < SHA256_PREFIX_LEN + digestlen) return -1;
    for (uint32_t k=0;k<SHA256_PREFIX_LEN;k++)
        if (em[i+k]!=sha256_prefix[k]) return -1;
    i+=SHA256_PREFIX_LEN;
    for (uint32_t k=0;k<digestlen;k++)
        if (em[i+k]!=digest[k]) return -1;
    return 0;
}

int rsa_verify_pkcs1v15(const uint8_t *n_bytes, uint32_t nlen,
                        const uint8_t *sig, uint32_t siglen,
                        const uint8_t *digest, uint32_t digestlen,
                        uint32_t digest_oid) {
    (void)digest_oid;   /* only SHA-256 supported */
    if (digestlen != 32 || siglen != nlen || nlen > BN_WORDS*4) return -1;
    bignum_t nb, sb, res;
    bn_from_bytes(&nb, n_bytes, nlen);
    bn_from_bytes(&sb, sig, siglen);
    bn_modexp(&res, &sb, 65537, &nb);
    /* res.w is LE limbs -> convert to BE em of length nlen */
    static uint8_t em[BN_WORDS*4];
    for (uint32_t i=0;i<nlen;i++) {
        uint32_t limb = res.w[i/4];
        em[nlen-1-i] = (uint8_t)(limb >> ((i%4)*8));
    }
    return check_pkcs1(em, nlen, digest, digestlen);
}

/* MGF1(seed, maskLen) with SHA-256, XORed directly into db[]. */
static void mgf1_sha256_xor(const uint8_t *seed, uint32_t seedlen,
                            uint8_t *db, uint32_t dblen) {
    uint8_t buf[64 + 4];  /* SHA-256 seed (32) + 4-byte counter; room to spare */
    for (uint32_t i = 0; i < seedlen; i++) buf[i] = seed[i];
    uint32_t done = 0, counter = 0;
    while (done < dblen) {
        buf[seedlen]   = (uint8_t)(counter >> 24);
        buf[seedlen+1] = (uint8_t)(counter >> 16);
        buf[seedlen+2] = (uint8_t)(counter >> 8);
        buf[seedlen+3] = (uint8_t)counter;
        uint8_t h[32];
        sha256(buf, seedlen + 4, h);
        for (uint32_t j = 0; j < 32 && done < dblen; j++, done++)
            db[done] ^= h[j];
        counter++;
    }
}

/* rsa_verify_pss_sha256: EMSA-PSS-VERIFY with SHA-256, salt length 32.
 * msg/msglen is the full signed content (TLS 1.3 already includes the
 * 0x20*64 || context || 0x00 prefix and transcript hash). */
int rsa_verify_pss_sha256(const uint8_t *n_bytes, uint32_t nlen,
                          const uint8_t *sig, uint32_t siglen,
                          const uint8_t *msg, uint32_t msglen) {
    if (!n_bytes || !sig || !msg || siglen != nlen || nlen < 64 || nlen > BN_WORDS*4)
        return -1;
    bignum_t nb, sb, res;
    bn_from_bytes(&nb, n_bytes, nlen);
    bn_from_bytes(&sb, sig, siglen);
    if (bn_modexp(&res, &sb, 65537, &nb) != 0) return -1;

    static uint8_t em[BN_WORDS*4];
    for (uint32_t i = 0; i < nlen; i++) {
        uint32_t limb = res.w[i/4];
        em[nlen-1-i] = (uint8_t)(limb >> ((i%4)*8));
    }
    /* emBits = modBits - 1; for a normal RSA modulus modBits = nlen*8,
     * so emBits = nlen*8 - 1 and emLen = nlen.  Leftmost 1 bit must be 0. */
    if (em[0] & 0x80) return -1;
    if (em[nlen-1] != 0xbc) return -1;

    uint32_t hlen = 32, slen = 32;
    if (nlen < hlen + slen + 2) return -1;
    uint32_t dblen = nlen - hlen - 1;
    const uint8_t *H = em + dblen;
    static uint8_t db[BN_WORDS*4];
    for (uint32_t i = 0; i < dblen; i++) db[i] = em[i];
    mgf1_sha256_xor(H, hlen, db, dblen);
    db[0] &= 0x7f;   /* clear leftmost 1 bit (8*emLen - emBits = 1) */
    uint32_t pslen = dblen - slen - 1;
    for (uint32_t i = 0; i < pslen; i++) if (db[i] != 0) return -1;
    if (db[pslen] != 0x01) return -1;
    const uint8_t *salt = db + pslen + 1;

    uint8_t mhash[32];
    sha256(msg, msglen, mhash);
    static uint8_t mprime[8 + 32 + 32];
    for (int i = 0; i < 8; i++) mprime[i] = 0;
    for (int i = 0; i < 32; i++) mprime[8+i] = mhash[i];
    for (int i = 0; i < 32; i++) mprime[8+32+i] = salt[i];
    uint8_t hprime[32];
    sha256(mprime, 8 + 32 + 32, hprime);
    for (int i = 0; i < 32; i++) if (hprime[i] != H[i]) return -1;
    return 0;
}
