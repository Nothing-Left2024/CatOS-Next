#ifndef AUTH_H
#define AUTH_H

#include <stdint.h>

/* Phase 4: minimal multi-user / privilege model.
 *
 * Two identities: root (uid 0) and user (uid 1).  The system boots as root
 * for compatibility with the existing auto-install / auto-mount flow;
 * `login user` drops privileges.  Sensitive shell commands (format, install,
 * mount N, kill other pids, reading /etc/shadow) check auth_is_root().
 *
 * Passwords are a teaching simplification: a fixed hash (FNV-1a) stored in
 * a side-car file, no real cryptography.  Audit is an in-memory ring buffer
 * that can be dumped with `audit`.
 */

#define UID_ROOT 0
#define UID_USER 1
#define AUDIT_MAX 32
#define AUTH_NAME_MAX 16

void     auth_init(void);
int      auth_uid(void);
int      auth_gid(void);
const char *auth_name(void);

/* Authenticate and switch identity.  password may be "" for root->user
 * (dropping privileges never needs a password).  0 = ok, -1 = denied. */
int      auth_login(const char *user, const char *password);
/* Switch to another uid without a password only when already root. */
int      auth_su(const char *user);
void     auth_logout(void);              /* back to root (teaching shortcut) */

/* Is `path` a protected file the current uid may not read? */
int      auth_file_denied(const char *path);

/* audit ring */
void     audit_log(const char *op, const char *detail);
int      audit_dump(void);               /* prints to VGA; returns entry count */

#endif
