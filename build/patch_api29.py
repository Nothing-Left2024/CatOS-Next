"""patch_api29.py - add the fs calls the Win95 terminal needs (append-only ABI)."""
import os, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)

def patch(path, subs):
    s = open(path, encoding='utf-8').read()
    for a, b in subs:
        n = s.count(a)
        if n != 1:
            print('FAIL', path, 'count=%d' % n, repr(a[:78]))
            sys.exit(1)
        s = s.replace(a, b)
    open(path, 'w', encoding='utf-8', newline='\n').write(s)
    print('OK  ', path, len(subs), 'edits')

# silence the "/* within comment" warning caused by writing /dev/* in prose
patch('include/devfs.h', [
 ('src/fs.c routes /dev/* lookups here before touching',
  'src/fs.c routes paths below /dev here before touching'),
])

TAIL_H = """    void     (*cde_list_scroll)(int id, int top);
} catos_api_t;"""
TAIL_H_NEW = """    void     (*cde_list_scroll)(int id, int top);

    /* ---- API 2.9: filesystem operations for the desktop terminal ---- */
    int      (*fs_rm)(const char *path, int recursive);
    int      (*fs_cp)(const char *src, const char *dst);
    void     (*fs_statfs)(uint32_t *total_kb, uint32_t *free_kb);
    void     (*fs_pwd)(char *out, int max);
} catos_api_t;"""
patch('include/ce.h', [(TAIL_H, TAIL_H_NEW)])
patch('extapp/ce_abi.h', [(TAIL_H, TAIL_H_NEW)])

patch('src/ce.c', [
("""static void api_list_scroll(int id, int top) { cde_list_scroll(id, top); }""",
 """static void api_list_scroll(int id, int top) { cde_list_scroll(id, top); }

/* ---- API 2.9: filesystem operations for the desktop terminal ---- */
static int  api_fs_rm(const char *p, int recursive) { return fs_remove(p, recursive); }
static int  api_fs_cp(const char *s, const char *d) { return fs_copy(s, d); }
static void api_fs_statfs(uint32_t *t, uint32_t *f) { fs_statfs(t, f, 0); }
static void api_fs_pwd(char *out, int max) { fs_pwd(out, max); }"""),
("""    api_focus_widget, api_list_scroll
};""",
 """    api_focus_widget, api_list_scroll,
    /* API 2.9 */
    api_fs_rm, api_fs_cp, api_fs_statfs, api_fs_pwd
};"""),
])

# more windows: fm + terminal + editor + Save-As dialog + headroom
patch('include/cde.h', [('#define CDE_MAX_WINS      4', '#define CDE_MAX_WINS      6')])
patch('extapp/cde.h',  [('#define CDE_MAX_WINS      4', '#define CDE_MAX_WINS      6')])

print('API 2.9 patch complete')
