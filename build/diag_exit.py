"""Temporarily instrument the desktop exit path with a NON-BLOCKING serial
writer (bounded polling, like gfx.c's tr_c) so we can see whether
api_cde_exit() runs and what gfx_active() returns.  Revert with
build/diag_exit_revert.py."""
import io

ce = 'src/ce.c'
s = open(ce, encoding='utf-8').read()
old = 'static void api_cde_exit(void) { cde_exit(); }'
new = '''/* TEMP DIAG (bounded serial write, never blocks forever) */
static void diag_c(char c) {
    for (int i = 0; i < 100000; i++)
        if (inb(0x3F8 + 5) & 0x20) break;
    outb(0x3F8, (uint8_t)c);
}
static void diag_s(const char *p) { while (*p) diag_c(*p++); }
static void api_cde_exit(void) {
    diag_s("[diag] ENTER api_cde_exit gfx=");
    diag_c(gfx_active() ? '1' : '0');
    diag_c(10);
    cde_exit();
    diag_s("[diag] LEAVE api_cde_exit\\n");
}'''
assert s.count(old) == 1, s.count(old)
open(ce, 'w', encoding='utf-8', newline='\n').write(s.replace(old, new))
print('src/ce.c instrumented')

gfx = 'src/gfx.c'
s = open(gfx, encoding='utf-8').read()
old2 = 'void gfx_restore_text(void) {\n    gfx_trace("rest-pre");'
new2 = 'void gfx_restore_text(void) {\n    gfx_trace("rest-pre");'
assert s.count(old2) == 1
print('src/gfx.c unchanged (gfx_trace already logs rest-pre)')
