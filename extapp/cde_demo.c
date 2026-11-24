#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/*
 * cde_demo.c - CatOS CDE desktop widget demo.
 *
 * Demonstrates the kernel CDE core architecture: this CE GUI program does
 * not touch the framebuffer or mouse hardware.  It describes its buttons and
 * list through the CDE API, then consumes mouse/click/select events pushed by
 * the core.
 *
 * Run from the shell:
 *     desktop
 * or: run /bin/cde_demo.ce
 *
 * Esc or the Quit button leaves the desktop and returns to the text shell.
 */

#define TAG_ADD    1
#define TAG_CLEAR  2
#define TAG_QUIT   3
#define TAG_LIST   4
#define TAG_SOUND  5

static const char *c_words[] = {
    "Panel", "Clock", "Files", "Games", "Notes", "Paint", "Term", "Browser"
};
#define WORD_N 8

static char       c_pool[16][16];
static const char *c_items[16];
static int        c_n;
static int        c_add_idx;

static void tiny_copy(char *d, const char *s) {
    int i = 0;
    while (s[i] && i < 15) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void draw_status(const char *msg) {
    gfx_fill_rect(16, 156, 288, 20, CDE_DARKGREY);
    gfx_rect(16, 156, 288, 20, CDE_GREY);
    gfx_text(22, 158, CDE_WHITE, msg);   /* 16px VGA font */
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;

    cde_enter("CatOS CDE Demo");

    /* seed the list with the first few words */
    c_n = 0; c_add_idx = 0;
    for (int i = 0; i < 5; i++) {
        tiny_copy(c_pool[c_n], c_words[i]);
        c_items[c_n] = c_pool[c_n];
        c_n++;
    }

    int b_add   = cde_button(16,  34, 110, 26, "Add Item",  TAG_ADD);
    int b_clear = cde_button(16,  66, 110, 26, "Clear List", TAG_CLEAR);
    int b_quit  = cde_button(16,  98, 110, 26, "Quit",      TAG_QUIT);
    int l_list  = cde_list(150, 34, 154, 88, TAG_LIST);
    cde_label(16, 128, "list usage", CDE_WHITE);
    cde_progress(16, 142, 110, 8, c_n * 100 / 16);
    int c_sound = cde_checkbox(150, 130, 154, 18, "Sound", 1, TAG_SOUND);
    cde_list_items(l_list, c_items, c_n);

    (void)b_add; (void)b_clear; (void)b_quit; (void)c_sound;

    const char *status = "click a button or a list row";
    draw_status(status);

    cde_event_t ev;
    int running = 1;
    while (running) {
        if (!cde_poll_event(&ev)) continue;
        if (ev.type == CDE_EVT_QUIT) break;

        if (ev.type == CDE_EVT_CLICK) {
            if (ev.tag == TAG_QUIT) { running = 0; break; }
            if (ev.tag == TAG_ADD) {
                if (c_n < 16) {
                    tiny_copy(c_pool[c_n], c_words[c_add_idx % WORD_N]);
                    c_items[c_n] = c_pool[c_n];
                    c_n++;
                    c_add_idx++;
                    cde_list_items(l_list, c_items, c_n);
                    status = "added an item";
                } else {
                    status = "list is full";
                }
            } else if (ev.tag == TAG_CLEAR) {
                c_n = 0;
                cde_list_items(l_list, c_items, 0);
                status = "list cleared";
            } else if (ev.tag == TAG_SOUND) {
                status = ev.index ? "sound on" : "sound off";
            }
            cde_progress(16, 142, 110, 8, c_n * 100 / 16);
        } else if (ev.type == CDE_EVT_LIST_SELECT) {
            if (ev.index >= 0 && ev.index < c_n)
                status = c_items[ev.index];
        }

        draw_status(status);
    }

    cde_exit();
    return 0;
}
