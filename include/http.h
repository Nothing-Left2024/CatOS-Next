/* http.h - HTTP/1.1 response helpers (T4).
 * Freestanding kernel; host-testable with -DCRYPTO_HOST_TEST.
 * All functions work on a raw HTTP response buffer (headers + body).
 */
#ifndef CATOS_HTTP_H
#define CATOS_HTTP_H

#include <stdint.h>

/* Parse the 3-digit status code from the status line.
 * Returns 0..999 on success, -1 if the buffer is not an HTTP response. */
int http_status(const uint8_t *resp, int len);

/* Find a header value (case-insensitive name).  Returns a pointer into resp
 * and sets *vlen; returns 0 if not found.  Leading OWS is skipped. */
const uint8_t *http_header(const uint8_t *resp, int len,
                           const char *name, int *vlen);

/* Locate the start of the body (after the blank CRLFCRLF / LFLF line).
 * Returns body offset, or -1 if no header terminator found. */
int http_body_offset(const uint8_t *resp, int len);

/* Decode an HTTP response body into out:
 *   - Transfer-Encoding: chunked  -> de-chunk
 *   - otherwise                   -> copy raw body
 * Returns decoded byte count, or -1 on error / buffer too small. */
int http_decode_body(const uint8_t *resp, int len, uint8_t *out, int outmax);

/* Extract a redirect Location header (3xx).  Handles absolute URLs and
 * relative paths; writes a normalized target path into out (starting '/').
 * Returns 0 on success (a Location was found), -1 otherwise. */
int http_redirect_path(const uint8_t *resp, int len, char *out, int outmax);

#endif
