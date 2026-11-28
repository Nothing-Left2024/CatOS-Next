/* auth.c - Phase 4: minimal uid model, login and audit ring. */
#include "auth.h"
#include "vga.h"
#include "fs.h"

typedef struct {
    const char *name;
    int uid;
    uint32_t hash;                 /* FNV-1a of the teaching password */
} user_t;

/* Fixed demo accounts.  Password for root is "root", user is "user".
 * This is intentionally not real security - see MODERN_OS_ROADMAP.md. */
static const user_t users[] = {
    { "root", UID_ROOT, 0 },        /* hash filled at init */
    { "user", UID_USER, 0 },
};

static int      cur_uid = UID_ROOT;
static int      cur_gid = UID_ROOT;

typedef struct {
    const char *op;
    char detail[48];
    int uid;
} audit_t;
static audit_t audit_ring[AUDIT_MAX];
static int audit_head;

static uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

static void copy_(char *d, const char *s, int max) {
    int i = 0;
    while (s && s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

void auth_init(void) {
    cur_uid = UID_ROOT;             /* boot as root; shell auto-install needs it */
    cur_gid = UID_ROOT;
    audit_head = 0;
    for (int i = 0; i < AUDIT_MAX; i++) {
        audit_ring[i].op = 0;
        audit_ring[i].detail[0] = 0;
        audit_ring[i].uid = UID_ROOT;
    }
    audit_log("boot", "auth init");
}

int auth_uid(void) { return cur_uid; }
int auth_gid(void) { return cur_gid; }
const char *auth_name(void) {
    return cur_uid == UID_ROOT ? "root" : "user";
}

int auth_login(const char *user, const char *password) {
    if (!user) return -1;
    int idx = -1;
    if (user[0] == 'r' || user[0] == 'R') idx = 0;
    else if (user[0] == 'u' || user[0] == 'U') idx = 1;
    if (idx < 0) return -1;

    /* Dropping to user never needs a password.  Elevating to root does. */
    if (idx == 0 && cur_uid != UID_ROOT) {
        if (!password || fnv1a(password) != fnv1a("root")) return -1;
    }
    cur_uid = users[idx].uid;
    cur_gid = users[idx].uid;
    audit_log("login", user);
    return 0;
}

int auth_su(const char *user) {
    if (cur_uid != UID_ROOT) return -1;   /* only root may su freely */
    return auth_login(user, "");
}

void auth_logout(void) {
    cur_uid = UID_ROOT;
    cur_gid = UID_ROOT;
    audit_log("logout", "back to root");
}

int auth_file_denied(const char *path) {
    if (!path) return 0;
    /* /etc/shadow is the canonical protected file.  Prefix match so
     * "/etc/shadow" and "/etc/shadow/..." are both covered. */
    if (cur_uid != UID_ROOT) {
        if (path[0] == '/' && path[1] == 'e' && path[2] == 't' && path[3] == 'c' &&
            path[4] == '/' && path[5] == 's' && path[6] == 'h' && path[7] == 'a' &&
            path[8] == 'd' && path[9] == 'o' && path[10] == 'w')
            return 1;
    }
    return 0;
}

void audit_log(const char *op, const char *detail) {
    audit_t *a = &audit_ring[audit_head];
    a->op = op;
    copy_(a->detail, detail ? detail : "", sizeof(a->detail));
    a->uid = cur_uid;
    audit_head = (audit_head + 1) % AUDIT_MAX;
}

int audit_dump(void) {
    vga_write("audit log (newest first):\n");
    int n = 0;
    for (int i = 0; i < AUDIT_MAX; i++) {
        int idx = (audit_head - 1 - i + AUDIT_MAX) % AUDIT_MAX;
        audit_t *a = &audit_ring[idx];
        if (!a->op) continue;
        vga_write("  ");
        vga_write(a->uid == UID_ROOT ? "root" : "user");
        vga_write("  ");
        vga_write(a->op);
        if (a->detail[0]) { vga_write("  "); vga_write(a->detail); }
        vga_write("\n");
        n++;
    }
    return n;
}
