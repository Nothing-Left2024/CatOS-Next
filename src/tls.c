/* tls.c - TLS 1.3 (RFC 8446) key schedule + record layer (T1).
 * Freestanding kernel; host-testable with -DCRYPTO_HOST_TEST.
 */
#include "tls.h"
#include "rtc.h"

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
    cmemcpy(keys->c_hs_secret, c_hs, 32);
    cmemcpy(keys->s_hs_secret, s_hs, 32);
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

/* ==================== T2: TLS 1.3 client handshake ==================== */

static int io_read_exact(tls_io_t *io, uint8_t *buf, int len, int timeout_ms) {
    uint32_t t0=io->now?io->now(io->ud):0;
    int got=0;
    while (got<len) {
        int n=io->recv(io->ud, buf+got, len-got);
        if (n>0) { got+=n; continue; }
        if (n<0) return TLS_ERR;
        if (io->now && (int)(io->now(io->ud)-t0)>timeout_ms) return TLS_ERR_TIMEOUT;
    }
    return got;
}

static void hs_hdr(uint8_t *out, int type, int len) {
    out[0]=(uint8_t)type;
    out[1]=(uint8_t)(len>>16); out[2]=(uint8_t)(len>>8); out[3]=(uint8_t)len;
}

static int ext_put(uint8_t *b, int p, uint16_t type, const uint8_t *data, int dlen) {
    b[p++]=(uint8_t)(type>>8); b[p++]=(uint8_t)type;
    b[p++]=(uint8_t)(dlen>>8); b[p++]=(uint8_t)dlen;
    cmemcpy(b+p,data,dlen); return p+dlen;
}

static const uint8_t *find_ext(const uint8_t *body, int len, uint16_t want, int *outlen) {
    int p=0;
    while (p+4<=len) {
        uint16_t type=(uint16_t)((body[p]<<8)|body[p+1]);
        int elen=(body[p+2]<<8)|body[p+3]; p+=4;
        if (p+elen>len) return 0;
        if (type==want) { *outlen=elen; return body+p; }
        p+=elen;
    }
    return 0;
}

typedef struct { sha256_ctx ctx; } transcript_t;
static void tr_init(transcript_t *t){ sha256_init(&t->ctx); }
static void tr_add(transcript_t *t, const uint8_t *msg, int len){ sha256_update(&t->ctx,msg,len); }
static void tr_get(transcript_t *t, uint8_t out[32]){
    sha256_ctx c; cmemcpy(&c,&t->ctx,sizeof(c)); sha256_final(&c,out);
}

int tls_recv_record(tls_io_t *io, tls_keys_t *keys, int server_to_client,
                    uint8_t *buf, int max, int *inner_type) {
    for (;;) {
        uint8_t hdr[5];
        if (io_read_exact(io,hdr,5,10000)<0) return TLS_ERR_TIMEOUT;
        /* TLS 1.3 middlebox compatibility mode (RFC 8446 D.4): a plaintext
         * ChangeCipherSpec (type 20, len 1, body 0x01) may be interleaved
         * right after ServerHello.  Skip it: it does not belong to the
         * handshake transcript and does not advance record sequence numbers. */
        if (hdr[0] == 20) {
            int clen = (hdr[3]<<8)|hdr[4];
            if (clen < 1 || clen > 64) return TLS_ERR;
            static uint8_t ccs[64];
            if (io_read_exact(io,ccs,clen,10000)<0) return TLS_ERR_TIMEOUT;
            continue;
        }
        int rlen=(hdr[3]<<8)|hdr[4];
        if (rlen<1 || rlen>TLS_REC_MAX+17) return TLS_ERR;
        static uint8_t rec[TLS_REC_MAX+22];
        cmemcpy(rec,hdr,5);
        if (io_read_exact(io,rec+5,rlen,10000)<0) return TLS_ERR_TIMEOUT;
        return tls_open_record(keys,server_to_client,rec,5+rlen,buf,max,inner_type);
    }
}

int tls_handshake(tls_io_t *io, const char *server_name,
                  tls_keys_t *keys, x509_cert_t *peer_cert) {
    static uint8_t ch[512], hs[512], rec[600], sh[512], msg[TLS_REC_MAX+32], cert_der[8192];
    static uint8_t tmp[256], sni[220], list[224], ks[38], sa[6], pm[2];
    static uint8_t finmsg[40], frec[TLS_REC_MAX+32], cv_msg[160];
    uint8_t sv[3], sg[4], client_random[32], priv[32], pub[32];
    crypto_rng_bytes(client_random,32);
    crypto_rng_bytes(priv,32);
    x25519_base(pub,priv);

    int q=0;
    ch[q++]=0x03; ch[q++]=0x03;
    cmemcpy(ch+q,client_random,32); q+=32;
    ch[q++]=0;
    ch[q++]=0; ch[q++]=2; ch[q++]=0x13; ch[q++]=0x03;
    ch[q++]=1; ch[q++]=0;
    int ext=0;
    if (server_name) {
        int sl=0; while(server_name[sl] && sl<200) sl++;
        int sp=0;
        sni[sp++]=0; sni[sp++]=0; sni[sp++]=(uint8_t)sl; cmemcpy(sni+sp,server_name,sl); sp+=sl; /* NameType + HostName len(2B) */
        int lp=0;
        list[lp++]=(uint8_t)(sp>>8); list[lp++]=(uint8_t)sp;  /* ServerNameList len 2B */
        cmemcpy(list+lp,sni,sp); lp+=sp;
        ext=ext_put(tmp,ext,0x0000,list,lp);
    }
    sv[0]=2;sv[1]=3;sv[2]=4; ext=ext_put(tmp,ext,0x002b,sv,3);
    sg[0]=0;sg[1]=2;sg[2]=0;sg[3]=0x1d; ext=ext_put(tmp,ext,0x000a,sg,4);
    ks[0]=0;ks[1]=36;ks[2]=0;ks[3]=0x1d;ks[4]=0;ks[5]=32;  /* client_shares_len=36 */
    cmemcpy(ks+6,pub,32); ext=ext_put(tmp,ext,0x0033,ks,38);
    sa[0]=0;sa[1]=4;sa[2]=0x08;sa[3]=0x04;sa[4]=0x04;sa[5]=0x03;
    ext=ext_put(tmp,ext,0x000d,sa,6);
    pm[0]=1;pm[1]=1; ext=ext_put(tmp,ext,0x002d,pm,2);
    ch[q++]=(uint8_t)(ext>>8); ch[q++]=(uint8_t)ext;   /* extension_length is 2 bytes */
    cmemcpy(ch+q,tmp,ext); q+=ext;
    int hlen=q;
    hs[0]=0x01; hs[1]=(uint8_t)(hlen>>16); hs[2]=(uint8_t)(hlen>>8); hs[3]=(uint8_t)hlen;
    cmemcpy(hs+4,ch,hlen);

    transcript_t tr; tr_init(&tr);
    tr_add(&tr,hs,4+hlen);

    int total=4+hlen;
    rec[0]=0x16; rec[1]=0x03; rec[2]=0x01;
    rec[3]=(uint8_t)(total>>8); rec[4]=(uint8_t)total;
    cmemcpy(rec+5,hs,total);
    if (io->send(io->ud,rec,5+total)<0) return TLS_ERR;

    /* ServerHello is PLAINTEXT (record type 22, legacy version) - read raw. */
    int it=22;
    uint8_t shhdr[5];
    if (io_read_exact(io,shhdr,5,10000)<0) return TLS_ERR_TIMEOUT;
    if (shhdr[0]!=0x16) return TLS_ERR;
    int shrl=(shhdr[3]<<8)|shhdr[4];
    if (shrl<4||shrl>(int)sizeof(sh)) return TLS_ERR;
    if (io_read_exact(io,sh,shrl,10000)<0) return TLS_ERR_TIMEOUT;
    int shlen=shrl;
    if (shlen<4||sh[0]!=0x02) return TLS_ERR;
    int shmsglen=(sh[1]<<16)|(sh[2]<<8)|sh[3];
    if (shmsglen>shlen-4) return TLS_ERR;
    const uint8_t *shbody=sh+4;
    int sidlen=shbody[34];
    int sp=34+1+sidlen+2+1;
    const uint8_t *shks=0; int shkslen=0;
    int elen=(shbody[sp]<<8)|shbody[sp+1]; sp+=2;
    const uint8_t *ex=shbody+sp;
    shks=find_ext(ex,elen,0x0033,&shkslen);
    int svl=0; const uint8_t *sv2=find_ext(ex,elen,0x002b,&svl);
    if (!sv2||svl<2||sv2[svl-1]!=0x04) return TLS_ERR;
    if (!shks||shkslen<36) return TLS_ERR;
    const uint8_t *peer_pub=shks+4;
    uint8_t ecdhe[32]; x25519(ecdhe,priv,peer_pub);
    tr_add(&tr,sh,4+shmsglen);

    uint8_t th[32]; tr_get(&tr,th);
    tls_key_schedule(ecdhe,th,keys);

    int cert_len=0, cv_len=0, sfin_len=0;
    uint16_t cv_alg=0;
    uint8_t th_cv[32], th_sfin[32], sfin_verify[32];
    static uint8_t cv_sig[512];
    for (;;) {
        int ml=tls_recv_record(io,keys,1,msg,sizeof(msg),&it);
        if (ml<0) return ml;
        if (it==21) return TLS_ERR_ALERT;
        int off=0;
        while (off+4<=ml) {
            int mtype=msg[off];
            int mlen=(msg[off+1]<<16)|(msg[off+2]<<8)|msg[off+3];
            if (off+4+mlen>ml) break;
            const uint8_t *mb=msg+off+4;
            if (mtype==0x0b && mlen>=7) {          /* Certificate */
                int cp=4;
                int tot=(mb[1]<<16)|(mb[2]<<8)|mb[3];
                int e=cp+tot;
                if (e<=mlen && cp+3<=e) {
                    int cl=(mb[cp]<<16)|(mb[cp+1]<<8)|mb[cp+2]; cp+=3;
                    if (cl<(int)sizeof(cert_der) && cp+cl<=e) {
                        cmemcpy(cert_der,mb+cp,cl); cert_len=cl;
                    }
                }
            } else if (mtype==0x0f && mlen>=4) {   /* CertificateVerify */
                tr_get(&tr,th_cv);   /* transcript through Certificate */
                cv_alg=(uint16_t)((mb[0]<<8)|mb[1]);
                int sl=(mb[2]<<8)|mb[3];
                if (sl>0 && sl<=(int)sizeof(cv_sig) && 4+sl<=mlen) {
                    cmemcpy(cv_sig,mb+4,sl); cv_len=sl;
                }
            } else if (mtype==0x14 && mlen>=32) {  /* server Finished */
                tr_get(&tr,th_sfin); /* transcript through CertificateVerify */
                cmemcpy(sfin_verify,mb,32); sfin_len=mlen;
            }
            tr_add(&tr,msg+off,4+mlen);
            off+=4+mlen;
            if (mtype==0x14) goto hs_done;
        }
    }
hs_done:
    if (!cert_len||!cv_len||!sfin_len) return TLS_ERR;
    x509_cert_t cert;
    if (x509_parse(cert_der,cert_len,&cert)<0) return TLS_ERR_CERT;
    /* T5: enforce hostname (SAN/CN) and validity window. */
    if (server_name && x509_verify_host(&cert,server_name)<0) return TLS_ERR_CERT;
    if (x509_check_validity(&cert,rtc_epoch())<0) return TLS_ERR_CERT;

    /* RFC 8446 4.4.3: verify CertificateVerify signature over
     * 64*0x20 || "TLS 1.3, server CertificateVerify" || 0x00 || th_cv. */
    {
        static uint8_t cv_content[64+33+1+32];
        cmemset(cv_content,0x20,64);
        const char *ctx="TLS 1.3, server CertificateVerify";
        int cl=0; while(ctx[cl]){cv_content[64+cl]=(uint8_t)ctx[cl];cl++;}
        cv_content[64+cl]=0;
        cmemcpy(cv_content+64+cl+1,th_cv,32);
        int clen=64+cl+1+32;
        int ok=-1;
        if (cv_alg==0x0804)   /* rsa_pss_rsae_sha256 */
            ok=rsa_verify_pss_sha256(cert.n,cert.nlen,cv_sig,(uint32_t)cv_len,
                                     cv_content,(uint32_t)clen);
        else if (cv_alg==0x0401) { /* rsa_pkcs1_sha256 (legacy servers) */
            uint8_t dig[32]; sha256(cv_content,(uint32_t)clen,dig);
            ok=rsa_verify_pkcs1v15(cert.n,cert.nlen,cv_sig,(uint32_t)cv_len,dig,32,0);
        }
        if (ok<0) return TLS_ERR_CERT;
    }

    /* RFC 8446 4.4.4: verify server Finished MAC = HMAC(finished_key, th_sfin)
     * where finished_key = HKDF-Expand-Label(s_hs_secret, "finished", "", 32). */
    {
        uint8_t sfin_key[32], expect[32];
        tls_hkdf_expand_label(keys->s_hs_secret,"finished",0,0,sfin_key,32);
        hmac_sha256(sfin_key,32,th_sfin,32,expect);
        for (int i=0;i<32;i++) if (expect[i]!=sfin_verify[i]) return TLS_ERR_VERIFY;
    }

    /* Client Finished: HMAC over transcript through server Finished. */
    uint8_t fin_secret[32], verify[32], th_full[32];
    tls_hkdf_expand_label(keys->c_hs_secret,"finished",0,0,fin_secret,32);
    tr_get(&tr,th_full);
    hmac_sha256(fin_secret,32,th_full,32,verify);
    hs_hdr(finmsg,0x14,32); cmemcpy(finmsg+4,verify,32);
    /* The full handshake message (4-byte header + 32-byte verify_data) is the
     * record plaintext; AEAD appends inner content type 22 (handshake). */
    int fn=tls_seal_record(keys,0,finmsg,36,22,frec,sizeof(frec));
    if (fn<0) return TLS_ERR;
    if (io->send(io->ud,frec,fn)<0) return TLS_ERR;

    /* RFC 8446 7.1: application traffic secrets use the transcript hash
     * through server Finished (th_full), NOT including client Finished. */
    tls_application_secrets(keys,th_full);
    if (peer_cert) cmemcpy(peer_cert,&cert,sizeof(cert));
    return TLS_OK;
}
