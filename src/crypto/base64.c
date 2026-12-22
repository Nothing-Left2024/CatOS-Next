/* base64.c - Base64 decode + PEM block extraction (RFC 4648). */
#include "crypto.h"

static int b64val(char c) {
    if (c>='A'&&c<='Z') return c-'A';
    if (c>='a'&&c<='z') return c-'a'+26;
    if (c>='0'&&c<='9') return c-'0'+52;
    if (c=='+') return 62;
    if (c=='/') return 63;
    return -1;
}

int base64_decode(const char *in, int inlen, uint8_t *out, int outmax) {
    int acc=0, bits=0, o=0;
    for (int i=0;i<inlen;i++) {
        char c=in[i];
        if (c=='=') break;
        int v=b64val(c);
        if (v<0) continue;             /* skip whitespace / newlines */
        acc=(acc<<6)|v; bits+=6;
        if (bits>=8) {
            bits-=8;
            if (o<outmax) out[o]=(uint8_t)(acc>>bits);
            o++;
            acc &= (1<<bits)-1;
        }
    }
    return o;
}

/* Extract the first PEM block with the given label (e.g. "CERTIFICATE").
 * Returns decoded byte count, or -1 if not found. */
int pem_decode(const char *pem, const char *label, uint8_t *out, int outmax) {
    /* build "-----BEGIN <label>-----" dynamically */
    char marker[80];
    int m=0;
    const char *pb="-----BEGIN ";
    for (int i=0; pb[i]; i++) marker[m++]=pb[i];
    for (int i=0; label[i]; i++) marker[m++]=label[i];
    const char *sb="-----";
    for (int i=0; sb[i]; i++) marker[m++]=sb[i];
    marker[m]=0;
    const char *p = pem;
    while (*p) {
        /* find the BEGIN marker (search line by line) */
        const char *bpos=0;
        for (const char *q=p; *q; q++) {
            int k=0;
            while (k<m && q[k] && q[k]==marker[k]) k++;
            if (k==m) { bpos=q; break; }
        }
        if (!bpos) return -1;
        const char *body=bpos+m;
        /* skip to end of marker line */
        while (*body && *body!='\n') body++;
        if (*body) body++;
        /* find END marker */
        char emark[80]; int e=0;
        const char *pe="-----END ";
        for (int i=0; pe[i]; i++) emark[e++]=pe[i];
        for (int i=0; label[i]; i++) emark[e++]=label[i];
        for (int i=0; sb[i]; i++) emark[e++]=sb[i];
        emark[e]=0;
        const char *epos=0;
        for (const char *q=body; *q; q++) {
            int k=0;
            while (k<e && q[k] && q[k]==emark[k]) k++;
            if (k==e) { epos=q; break; }
        }
        if (!epos) return -1;
        return base64_decode(body, (int)(epos-body), out, outmax);
    }
    return -1;
}
