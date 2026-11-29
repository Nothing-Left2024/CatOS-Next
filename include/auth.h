#ifndef AUTH_H
#define AUTH_H

#include <stdint.h>

/* Multi-user model with a persistent user database.
 *
 * Phase 4 introduced two hard-coded identities.  This version keeps the
 * account table in /etc/passwd (a simple `name:uid:hash:home` line format)
 * so users created with `useradd` survive a reboot, each with its own home
 * directory under /home/<name> (the user's local storage).
 *
 * Passwords are a teaching simplification: FNV-1a, no salt, no KDF.  Never
 * treat this as real security - the roadmap says so explicitly.
 */

#define UID_ROOT       0
#define AUTH_MAX_USERS 8
#define AUTH_NAME_MAX  16
#define AUTH_HOME_MAX  40
#define AUTH_PASS_MAX  24
#define AUDIT_MAX      32

#define AUTH_PASSWD_PATH "/etc/passwd"

/* Reset the in-memory table to the built-in defaults.  Called early in
 * kernel_main, before any filesystem exists. */
void     auth_init(void);
/* Load /etc/passwd once a volume is mounted.  Creates the file from the
 * defaults on first boot.  Safe to call more than once. */
void     auth_load(void);

int      auth_uid(void);
int      auth_gid(void);
const char *auth_name(void);
const char *auth_home(void);             /* current user's home directory */

/* Authenticate and switch identity.  Dropping or keeping the same privilege
 * needs no password; elevation requires a matching one.  0 = ok. */
int      auth_login(const char *user, const char *password);
/* root may become anyone; a normal user may only become itself. */
int      auth_su(const char *user);
void     auth_logout(void);

/* Is `path` a protected file the current uid may not read? */
int      auth_file_denied(const char *path);

/* ---- user database ------------------------------------------------ */
int      auth_user_count(void);
/* 0 = ok, fills the pointers (which point into the static table). */
int      auth_user_info(int idx, const char **name, int *uid, const char **home);
/* 0 = found. */
int      auth_lookup(const char *name, int *uid, const char **home);

/* root-only mutations.  0 = ok, -1 = denied/invalid/duplicate/full.
 * Both persist the table to /etc/passwd and create the home directory. */
int      auth_add_user(const char *name, const char *pw);
/* Removes the account; the home directory is left on disk on purpose. */
int      auth_del_user(const char *name);
/* root may change anyone's password; others only their own. */
int      auth_set_password(const char *name, const char *pw);

/* Write the table to /etc/passwd.  0 = ok. */
int      auth_save(void);

/* ---- audit ring ---------------------------------------------------- */
void     audit_log(const char *op, const char *detail);
int      audit_dump(void);               /* prints to VGA; returns entries */

#endif
