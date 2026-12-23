#ifndef TLS_H
#define TLS_H

#include <stdint.h>
#include "crypto.h"

/* TLS 1.3 (RFC 8446) minimal client.  Record layer + key schedule (T1) and
 * handshake state machine (T2).  Only TLS_CHACHA20_POLY1305_SHA256 (0x1303). */

#define TLS_OK             0
#define TLS_ERR           (-1)
#define TLS_ERR_WANT_MORE (-2)
#define TLS_ERR_ALERT     (-3)
#define TLS_ERR_CERT      (-4)
#define TLS_ERR_VERIFY    (-5)
#define TLS_ERR_TIMEOUT   (-6)

#define TLS_REC_MAX 16384

typedef struct {
    uint8_t  c_hs_secret[32]; /* client_handshake_traffic_secret (RFC 8446) */
    uint8_t  s_hs_secret[32]; /* server_handshake_traffic_secret */
    uint8_t  c_hs_key[32];    /* client handshake traffic key */
    uint8_t  s_hs_key[32];    /* server handshake traffic key */
    uint8_t  c_hs_iv[12], s_hs_iv[12];
    uint8_t  c_ap_key[32], s_ap_key[32];
    uint8_t  c_ap_iv[12], s_ap_iv[12];
    uint64_t c_hs_seq, s_hs_seq, c_ap_seq, s_ap_seq;
    uint8_t  master[32];
    int      established;
} tls_keys_t;

/* HKDF-Expand-Label(secret, label(prefix w/o "tls13 "), context, L) */
void tls_hkdf_expand_label(const uint8_t secret[32], const char *label,
                           const uint8_t *context, uint32_t ctxlen,
                           uint8_t *out, uint32_t L);

/* derive_secret(secret, label, transcript_hash) */
void tls_derive_secret(const uint8_t secret[32], const char *label,
                       const uint8_t th[32], uint8_t out[32]);

/* Key schedule from ECDHE shared secret and handshake transcript hash.
 * early secret uses a zero PSK (no PSK mode). */
void tls_key_schedule(const uint8_t ecdhe[32], const uint8_t th[32],
                      tls_keys_t *keys);

/* Derive application traffic secrets after handshake (th = full handshake). */
void tls_application_secrets(tls_keys_t *keys, const uint8_t th[32]);

/* Encrypt a TLS 1.3 record in place: input plaintext -> output ciphertext.
 * content_type is the inner type (22 handshake / 23 app data / 21 alert).
 * Output frame: [type=23][legacy 0x0303][len] AEAD(plain||inner_type).
 * Returns total frame length, or <0 on error. */
int tls_seal_record(tls_keys_t *keys, int server_to_client,
                    const uint8_t *plain, uint32_t len, int inner_type,
                    uint8_t *out, uint32_t outmax);

/* Decrypt a TLS 1.3 record.  in points at the 5-byte record header.
 * Returns plaintext length, inner type via *inner_type, or <0 on error. */
int tls_open_record(tls_keys_t *keys, int server_to_client,
                    const uint8_t *rec, uint32_t reclen,
                    uint8_t *plain, uint32_t plainmax, int *inner_type);


/* ---- T2: TLS 1.3 client handshake ---- */
/* I/O abstraction so the state machine is host-testable with a mock server. */
typedef struct {
    int  (*send)(void *ud, const uint8_t *buf, int len);   /* all bytes or <0 */
    int  (*recv)(void *ud, uint8_t *buf, int max);         /* >0, 0=would-block, <0=closed */
    uint32_t (*now)(void *ud);                             /* ms tick */
    void *ud;
} tls_io_t;

/* Perform a full TLS 1.3 handshake over io.  On success keys->established=1
 * and keys holds application traffic keys.  peer_cert receives the parsed
 * server certificate (optional, pass 0).  Returns TLS_OK or a TLS_ERR_*. */
int tls_handshake(tls_io_t *io, const char *server_name,
                  tls_keys_t *keys, x509_cert_t *peer_cert);

/* Read one TLS record into buf (max), returning inner content length and
 * setting *inner_type.  Handles read-exact + multi-record reassembly. */
int tls_recv_record(tls_io_t *io, tls_keys_t *keys, int server_to_client,
                    uint8_t *buf, int max, int *inner_type);

#endif
