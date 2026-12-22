/* rsa.c - RSA PKCS#1 v1.5 signature verification (e=65537).
 * Verify em = sig^e mod n equals 0x00 01 FF..FF 00 || DigestInfo.
 * Only SHA-256 DigestInfo (Digest OID 2.16.840.1.101.3.4.2.1).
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
