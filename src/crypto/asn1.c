/* asn1.c - Minimal DER TLV parser for X.509 certificates. */
#include "crypto.h"

/* Read one DER TLV from *d.  Returns the tag byte, sets *val/*vlen to the
 * content, and advances *d past the whole TLV.  Returns -1 on error.
 * Supports short and long form lengths (up to 4 length bytes). */
int der_tlv(der_t *d, int *tag, const uint8_t **val, int *vlen) {
    if (!d || !d->p || d->len < 2) return -1;
    const uint8_t *p = d->p;
    int avail = d->len;
    int t = p[0];
    int idx = 1;
    uint32_t len;
    if (p[1] & 0x80) {
        int n = p[1] & 0x7f;
        if (n == 0 || n > 4 || avail < 2 + n) return -1;
        len = 0;
        for (int i=0;i<n;i++) len = (len<<8) | p[2+i];
        idx = 2 + n;
    } else {
        len = p[1];
        idx = 2;
    }
    if (avail < idx || len > (uint32_t)(avail - idx)) return -1;
    if (tag) *tag = t;
    if (val) *val = p + idx;
    if (vlen) *vlen = (int)len;
    d->p = p + idx + len;
    d->len = avail - idx - (int)len;
    return t;
}
