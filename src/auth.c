/* auth.c - multi-user table (/etc/passwd), login, permissions, audit ring.
 *
 * Home directories double as each account's local storage: /home/<name>.
 * The table is 8 entries max, which is plenty for a teaching system and
 * keeps every structure static (no allocation on the login path).
 */
#include "auth.h"
#include "vga.h"
#include "fs.h"

typedef struct {
    char     name[AUTH_NAME_MAX];
    int      uid;
    uint32_t hash;                  /* FNV-1a of the teaching password */
    char     home[AUTH_HOME_MAX];
} auth_user_t;

static auth_user_t db[AUTH_MAX_USERS];
static int         db_count;
static int         cur_uid = UID_ROOT;
static int         loaded;

typedef struct {
    const char *op;
    char        detail[48];
    int         uid;
} audit_t;
static audit_t audit_ring[AUDIT_MAX];
static int     audit_head;

/* ---------------- small helpers ---------------- */
static int slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static void copy_(char *d, const char *s, int max) {
    int i = 0;
    if (s) while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static int scmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    if (!s) return h;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static uint32_t parse_hex(const char *s) {
    uint32_t v = 0;
    while (*s) { int d = hexval(*s++); if (d < 0) break; v = (v << 4) | (uint32_t)d; }
    return v;
}
/* append an 8-digit hex number; returns new offset */
static int append_hex(char *d, int cap, int o, uint32_t v) {
    static const char *hx = "0123456789abcdef";
    for (int i = 28; i >= 0 && o < cap - 1; i -= 4) d[o++] = hx[(v >> i) & 0xF];
    d[o] = 0;
    return o;
}
static int append_dec(char *d, int cap, int o, int v) {
    char b[12]; int n = 0;
    if (v <= 0) b[n++] = '0';
    while (v > 0) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0 && o < cap - 1) d[o++] = b[--n];
    d[o] = 0;
    return o;
}
static int append_str(char *d, int cap, int o, const char *s) {
    while (s && *s && o < cap - 1) d[o++] = *s++;
    d[o] = 0;
    return o;
}

/* Usernames: letters, digits, underscore; must start with a letter. */
static int name_ok(const char *n) {
    if (!n || !*n) return 0;
    if (!((n[0] >= 'a' && n[0] <= 'z') || (n[0] >= 'A' && n[0] <= 'Z'))) return 0;
    for (int i = 0; n[i]; i++) {
        char c = n[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_';
        if (!ok) return 0;
        if (i >= AUTH_NAME_MAX - 1) return 0;
    }
    return 1;
}

static int find_user(const char *name) {
    for (int i = 0; i < db_count; i++)
        if (!scmp(db[i].name, name)) return i;
    return -1;
}

/* ---------------- defaults / persistence ---------------- */
static void add_default(const char *name, int uid, const char *pw, const char *home) {
    auth_user_t *u = &db[db_count++];
    copy_(u->name, name, AUTH_NAME_MAX);
    u->uid = uid;
    u->hash = fnv1a(pw);
    copy_(u->home, home, AUTH_HOME_MAX);
}

void auth_init(void) {
    db_count = 0;
    loaded = 0;
    cur_uid = UID_ROOT;              /* boot as root: auto-install needs it */
    audit_head = 0;
    for (int i = 0; i < AUDIT_MAX; i++) {
        audit_ring[i].op = 0;
        audit_ring[i].detail[0] = 0;
        audit_ring[i].uid = UID_ROOT;
    }
    /* Built-in accounts, also the fallback when /etc/passwd is unreadable.
     * root/root and user/user are documented teaching passwords. */
    add_default("root", UID_ROOT, "root", "/root");
    add_default("user", 1,        "user", "/home/user");
    audit_log("boot", "auth init");
}

int auth_save(void) {
    static char buf[1024];
    if (!fs_fs_ready()) return -1;
    fs_mkdir("/etc");

    int o = 0;
    for (int i = 0; i < db_count && o < (int)sizeof(buf) - 96; i++) {
        o = append_str(buf, sizeof(buf), o, db[i].name);
        o = append_str(buf, sizeof(buf), o, ":");
        o = append_dec(buf, sizeof(buf), o, db[i].uid);
        o = append_str(buf, sizeof(buf), o, ":");
        o = append_hex(buf, sizeof(buf), o, db[i].hash);
        o = append_str(buf, sizeof(buf), o, ":");
        o = append_str(buf, sizeof(buf), o, db[i].home);
        o = append_str(buf, sizeof(buf), o, "\n");
    }
    return fs_write_raw(AUTH_PASSWD_PATH, buf, (uint32_t)o);
}

void auth_load(void) {
    static char buf[1200];
    if (loaded || !fs_fs_ready()) return;
    loaded = 1;

    int n = fs_read_text(AUTH_PASSWD_PATH, buf, (int)sizeof(buf) - 1);
    if (n <= 0) {
        /* First boot on this volume: materialise the defaults. */
        fs_mkdir("/root");
        fs_mkdir("/home/user");
        auth_save();
        return;
    }
    buf[n] = 0;

    int count = 0;
    auth_user_t tmp[AUTH_MAX_USERS];
    char *p = buf;
    while (*p && count < AUTH_MAX_USERS) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p == '\n') { *p = 0; p++; }
        if (!*line || *line == '#') continue;

        /* name:uid:hash:home */
        char *c1 = line;
        char *c2 = c1; while (*c2 && *c2 != ':') c2++;
        if (!*c2) continue;
        *c2++ = 0;
        char *c3 = c2; while (*c3 && *c3 != ':') c3++;
        if (!*c3) continue;
        *c3++ = 0;
        char *c4 = c3; while (*c4 && *c4 != ':') c4++;
        if (!*c4) continue;
        *c4++ = 0;

        if (!name_ok(c1)) continue;
        auth_user_t *u = &tmp[count];
        copy_(u->name, c1, AUTH_NAME_MAX);
        /* decimal uid */
        int uid = 0;
        for (char *q = c2; *q; q++) {
            if (*q < '0' || *q > '9') { uid = -1; break; }
            uid = uid * 10 + (*q - '0');
        }
        if (uid < 0) continue;
        u->uid = uid;
        u->hash = parse_hex(c3);
        copy_(u->home, c4, AUTH_HOME_MAX);
        if (!u->home[0]) {
            copy_(u->home, "/home/", AUTH_HOME_MAX);
            int hl = slen(u->home);
            copy_(u->home + hl, u->name, AUTH_HOME_MAX - hl);
        }
        count++;
    }

    if (count > 0) {
        for (int i = 0; i < count; i++) db[i] = tmp[i];
        db_count = count;
    }
}

int auth_uid(void) { return cur_uid; }
int auth_gid(void) { return cur_uid; }

const char *auth_name(void) {
    for (int i = 0; i < db_count; i++)
        if (db[i].uid == cur_uid) return db[i].name;
    return cur_uid == UID_ROOT ? "root" : "user";
}

const char *auth_home(void) {
    for (int i = 0; i < db_count; i++)
        if (db[i].uid == cur_uid) return db[i].home;
    return "/";
}

int auth_user_count(void) { return db_count; }

int auth_user_info(int idx, const char **name, int *uid, const char **home) {
    if (idx < 0 || idx >= db_count) return -1;
    if (name) *name = db[idx].name;
    if (uid)  *uid = db[idx].uid;
    if (home) *home = db[idx].home;
    return 0;
}

int auth_lookup(const char *name, int *uid, const char **home) {
    int i = find_user(name);
    if (i < 0) return -1;
    if (uid)  *uid = db[i].uid;
    if (home) *home = db[i].home;
    return 0;
}

/* ---------------- identity changes ---------------- */
static void enter_home(void) {
    /* Each account lands in its own directory: that is the "local storage"
     * the shell exposes after login.  Failure (missing dir) is harmless. */
    const char *h = auth_home();
    if (h && h[0]) fs_chdir(h);
}

int auth_login(const char *user, const char *password) {
    int i = find_user(user);
    if (i < 0) return -1;

    /* Elevation (or switching sideways to a higher uid) needs the password.
     * Dropping privileges never does. */
    if (db[i].uid < cur_uid || db[i].uid == UID_ROOT) {
        if (fnv1a(password ? password : "") != db[i].hash) return -1;
    }
    cur_uid = db[i].uid;
    audit_log("login", db[i].name);
    enter_home();
    return 0;
}

int auth_su(const char *user) {
    if (cur_uid != UID_ROOT) {
        /* A normal user may only "su" to itself (no password needed). */
        const char *me = auth_name();
        if (scmp(user, me) != 0) return -1;
    }
    return auth_login(user, "");
}

void auth_logout(void) {
    cur_uid = UID_ROOT;
    audit_log("logout", "back to root");
    enter_home();
}

int auth_add_user(const char *name, const char *pw) {
    if (cur_uid != UID_ROOT) return -1;
    if (!name_ok(name)) return -1;
    if (auth_user_count() >= AUTH_MAX_USERS) return -1;
    if (find_user(name) >= 0) return -1;

    int uid = 2;
    for (int i = 0; i < db_count; i++) if (db[i].uid >= uid) uid = db[i].uid + 1;

    auth_user_t *u = &db[db_count++];
    copy_(u->name, name, AUTH_NAME_MAX);
    u->uid = uid;
    u->hash = fnv1a(pw ? pw : "");
    copy_(u->home, "/home/", AUTH_HOME_MAX);
    {
        int hl = slen(u->home);
        copy_(u->home + hl, name, AUTH_HOME_MAX - hl);
    }

    /* Create the private storage directory. */
    if (fs_fs_ready()) {
        fs_mkdir("/home");
        fs_mkdir(u->home);
    }
    auth_save();
    audit_log("useradd", name);
    return 0;
}

int auth_del_user(const char *name) {
    if (cur_uid != UID_ROOT) return -1;
    int i = find_user(name);
    if (i < 0) return -1;
    /* System accounts and the caller itself are protected. */
    if (db[i].uid == UID_ROOT || db[i].uid == 1) return -1;
    if (db[i].uid == cur_uid) return -1;

    for (int k = i; k < db_count - 1; k++) db[k] = db[k + 1];
    db_count--;
    auth_save();
    audit_log("userdel", name);
    return 0;
}

int auth_set_password(const char *name, const char *pw) {
    int i = find_user(name);
    if (i < 0) return -1;
    if (cur_uid != UID_ROOT && db[i].uid != cur_uid) return -1;
    if (slen(pw ? pw : "") >= AUTH_PASS_MAX) return -1;
    db[i].hash = fnv1a(pw ? pw : "");
    auth_save();
    audit_log("passwd", name);
    return 0;
}

int auth_file_denied(const char *path) {
    if (!path || cur_uid == UID_ROOT) return 0;
    /* The account database and its shadow are root-only. */
    const char *guard[] = { "/etc/passwd", "/etc/shadow" };
    for (int g = 0; g < 2; g++) {
        const char *p = guard[g];
        int i = 0;
        while (p[i] && path[i] == p[i]) i++;
        if (!p[i]) return 1;
    }
    return 0;
}

/* ---------------- audit ---------------- */
void audit_log(const char *op, const char *detail) {
    audit_t *a = &audit_ring[audit_head];
    a->op = op;
    copy_(a->detail, detail ? detail : "", sizeof(a->detail));
    a->uid = cur_uid;
    audit_head = (audit_head + 1) % AUDIT_MAX;
}

static void put_dec(int v) {
    char b[12]; int n = 0;
    if (v <= 0) b[n++] = '0';
    while (v > 0) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) vga_putc(b[--n]);
}

int audit_dump(void) {
    vga_write("audit log (newest first):\n");
    int n = 0;
    for (int i = 0; i < AUDIT_MAX; i++) {
        int idx = (audit_head - 1 - i + AUDIT_MAX) % AUDIT_MAX;
        audit_t *a = &audit_ring[idx];
        if (!a->op) continue;
        const char *who = "user";
        for (int k = 0; k < db_count; k++)
            if (db[k].uid == a->uid) { who = db[k].name; break; }
        vga_write("  ");
        vga_write(who);
        vga_write(" (");
        put_dec(a->uid);
        vga_write(")  ");
        vga_write(a->op);
        if (a->detail[0]) { vga_write("  "); vga_write(a->detail); }
        vga_write("\n");
        n++;
    }
    return n;
}
