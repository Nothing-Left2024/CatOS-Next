#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/*
 * gfxdemo.c - raw CatOS CDE graphics primitives + live mouse position demo.
 *
 * Exercises the kernel gfx API: clear, pixel, line, rectangle, filled
 * rectangle, circle, filled circle and bitmap text, alongside the polled
 * PS/2 mouse position.  The CDE core still supplies the desktop frame, the
 * hardware cursor and the event pump; Esc or Quit exits back to the shell.
 *
 * Run: run /bin/gfxdemo.ce
 */

static void put_dec(char *out, int v) {
    char tmp[8];
    int n = 0;
    if (v < 0) v = 0;
    if (v == 0) { tmp[n++] = '0'; }
    while (v > 0) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = 0;
}

static void paint_scene(void) {
    /* work area between the core title bar (y<22) and task bar (y>187);
     * leave y>=148 for the mouse readout bar and the core Quit button */
    gfx_fill_rect(0, 24, CDE_W, 124, CDE_DARKGREY);

    gfx_text(12, 30, CDE_WHITE, "mode 13h primitives");

    /* 16-color strip */
    for (int i = 0; i < 16; i++)
        gfx_fill_rect(12 + i * 19, 42, 17, 10, i);

    /* crossing lines */
    gfx_line(20, 70, 130, 130, CDE_YELLOW);
    gfx_line(130, 70, 20, 130, CDE_CYAN);

    /* outlined + filled rectangles */
    gfx_rect(170, 70, 50, 40, CDE_LRED);
    gfx_fill_rect(232, 70, 50, 40, CDE_LGREEN);

    /* outlined + filled circles */
    gfx_circle(55, 120, 18, CDE_LMAGENTA);
    gfx_fill_circle(120, 120, 14, CDE_LBLUE);

    /* scattered pixels */
    for (int x = 170; x < 282; x += 4)
        gfx_pixel(x, 124, CDE_YELLOW);

    gfx_text(130, 138, CDE_GREY, "rect / circle / pixels");

    /* live mouse readout */
    char bx[12], by[12], line[28];
    put_dec(bx, mouse_x());
    put_dec(by, mouse_y());
    int i = 0;
    const char *pre = "mouse X:";
    while (*pre) line[i++] = *pre++;
    for (int k = 0; bx[k]; k++) line[i++] = bx[k];
    const char *mid = " Y:";
    while (*mid) line[i++] = *mid++;
    for (int k = 0; by[k]; k++) line[i++] = by[k];
    line[i] = 0;
    gfx_fill_rect(12, 150, 210, 16, CDE_BLACK);
    gfx_text(16, 154, CDE_LCYAN, line);
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;

    cde_enter("Graphics Demo");
    int quit = cde_button(240, 152, 64, 22, "Quit", 1);
    (void)quit;

    paint_scene();

    cde_event_t ev;
    for (;;) {
        int got = cde_poll_event(&ev);
        if (got) {
            if (ev.type == CDE_EVT_QUIT) break;
            if (ev.type == CDE_EVT_CLICK && ev.tag == 1) break;
        }
        paint_scene();
    }

    cde_exit();
    return 0;
}
