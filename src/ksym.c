/* ksym.c - kernel symbol lookup for fault diagnostics. */

#include "ksym.h"
#include "vga.h"

#include "ksym_tab.inc"

int ksym_total(void) { return ksym_count; }

const char *ksym_lookup(uint32_t eip, uint32_t *off) {
    int lo = 0, hi = ksym_count - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (ksym_tab[mid].addr <= eip) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    if (best < 0) { if (off) *off = 0; return 0; }
    if (off) *off = eip - ksym_tab[best].addr;
    return ksym_tab[best].name;
}

void ksym_print(uint32_t eip) {
    static const char *hex = "0123456789abcdef";
    vga_write("0x");
    for (int i = 28; i >= 0; i -= 4) vga_putc(hex[(eip >> i) & 0xF]);
    uint32_t off = 0;
    const char *n = ksym_lookup(eip, &off);
    if (n) {
        vga_write(" <");
        vga_write(n);
        vga_write("+0x");
        int started = 0;
        for (int i = 28; i >= 0; i -= 4) {
            int d = (off >> i) & 0xF;
            if (d || started || i == 0) { vga_putc(hex[d]); started = 1; }
        }
        vga_write(">");
    }
}
