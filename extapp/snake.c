#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/*
 * snake.c - CatOS CDE snake game.
 *
 * Grid board: 224x128 pixels = 28 cols x 16 rows, 8px per cell.
 * Arrow keys steer; snake grows when it eats food; Esc quits.
 * Game over (wall or self collision) shows score and waits for Esc.
 *
 * Run:  run /bin/snake.ce
 */

/* kernel keyboard.h special-key codes (must match include/keyboard.h) */
#define KB_UP    0x100
#define KB_DOWN  0x101
#define KB_LEFT  0x102
#define KB_RIGHT 0x103

#define COLS   28
#define ROWS   16
#define CELL   8
#define ORIG_X 48
#define ORIG_Y 38

#define MAX_LEN 200

static int sx[MAX_LEN], sy[MAX_LEN];   /* snake body cells, head at [0] */
static int slen;
static int dx, dy;                     /* current direction */
static int food_x, food_y;
static int score;
static int dead;

/* simple LCG PRNG */
static unsigned int rng = 2463534242u;
static int rnd(int n) {
    rng = rng * 1103515245u + 12345u;
    return (int)((rng >> 16) % (unsigned)n);
}

/* v0.7: CE programs run in ring 3, so port I/O (the 8254 PIT) is no
 * longer allowed -- an in/out there raises #GP and kills the process.
 * Use api->delay(), which has existed since API 2.0 and is implemented
 * in the kernel on top of the PIT tick counter.  Using the newer
 * ticks() API here would break whenever an older kernel boots a newer
 * /bin image (the API table is only append-only from the kernel side). */
static void delay_ms(int ms) {
    catos_api_t *api = CE_API();
    api->delay((uint32_t)ms);
}

static void cell_rect(int cx, int cy, int color) {
    gfx_fill_rect(ORIG_X + cx * CELL, ORIG_Y + cy * CELL, CELL, CELL, color);
}

static void place_food(void) {
    for (;;) {
        food_x = rnd(COLS);
        food_y = rnd(ROWS);
        int ok = 1;
        for (int i = 0; i < slen; i++) {
            if (sx[i] == food_x && sy[i] == food_y) { ok = 0; break; }
        }
        if (ok) break;
    }
    cell_rect(food_x, food_y, CDE_RED);
}

static void draw_score(void) {
    char buf[16];
    /* tiny itoa */
    int s = score, i = 0;
    char tmp[8];
    if (s == 0) { tmp[i++] = '0'; }
    while (s > 0 && i < 7) { tmp[i++] = '0' + (s % 10); s /= 10; }
    int j = 0;
    while (i > 0) buf[j++] = tmp[--i];
    buf[j] = 0;
    gfx_fill_rect(0, 23, CDE_W, 12, CDE_BLACK);
    gfx_text(4, 25, CDE_WHITE, "SCORE:");
    gfx_text(52, 25, CDE_YELLOW, buf);
    gfx_text(150, 25, CDE_LCYAN, "Arrows move, Esc quit");
}

static void reset_game(void) {
    slen = 4;
    sx[0] = 12; sy[0] = 8;
    sx[1] = 11; sy[1] = 8;
    sx[2] = 10; sy[2] = 8;
    sx[3] =  9; sy[3] = 8;
    dx = 1; dy = 0;
    score = 0;
    dead = 0;
    gfx_clear(CDE_BLACK);
    /* border */
    gfx_rect(ORIG_X - 1, ORIG_Y - 1, COLS * CELL + 2, ROWS * CELL + 2, CDE_GREY);
    for (int i = 0; i < slen; i++) cell_rect(sx[i], sy[i], CDE_LGREEN);
    place_food();
    draw_score();
}

static int step(void) {
    if (dead) return 0;
    int nx = sx[0] + dx;
    int ny = sy[0] + dy;
    /* wall collision */
    if (nx < 0 || nx >= COLS || ny < 0 || ny >= ROWS) return -1;
    /* self collision (tail cell will move away unless we grow, but check
     * against all but the very last cell for simplicity) */
    for (int i = 0; i < slen - 1; i++) {
        if (sx[i] == nx && sy[i] == ny) return -1;
    }
    /* grow? */
    int ate = (nx == food_x && ny == food_y);
    if (ate) {
        score += 10;
        if (slen < MAX_LEN) slen++;
        for (int i = slen - 1; i >= 1; i--) { sx[i] = sx[i-1]; sy[i] = sy[i-1]; }
        sx[0] = nx; sy[0] = ny;
        for (int i = 0; i < slen; i++) cell_rect(sx[i], sy[i], CDE_LGREEN);
        place_food();
        draw_score();
    } else {
        /* erase tail */
        cell_rect(sx[slen-1], sy[slen-1], CDE_BLACK);
        for (int i = slen - 1; i > 0; i--) { sx[i] = sx[i-1]; sy[i] = sy[i-1]; }
        sx[0] = nx; sy[0] = ny;
        cell_rect(sx[0], sy[0], CDE_LGREEN);
    }
    return 0;
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;

    cde_enter("Snake");
    reset_game();

    cde_event_t ev;
    int running = 1;
    int frames = 0;

    while (running) {
        /* drain pending events (key steering) */
        while (cde_poll_event(&ev)) {
            if (ev.type == CDE_EVT_QUIT) { running = 0; break; }
            if (ev.type == CDE_EVT_KEY) {
                if (ev.key == 27) {           /* Esc */
                    running = 0;
                } else if (ev.key == KB_UP && dy != 1)    { dx = 0; dy = -1; }
                else if (ev.key == KB_DOWN && dy != -1)   { dx = 0; dy = 1; }
                else if (ev.key == KB_LEFT && dx != 1)    { dx = -1; dy = 0; }
                else if (ev.key == KB_RIGHT && dx != -1)  { dx = 1; dy = 0; }
                else if (ev.key == 'r' && dead) {
                    reset_game();
                }
            }
        }
        if (!running) break;

        /* one step every 200 ms (~5 cells/s), real time from the PIT */
        delay_ms(10);
        frames++;
        if (frames >= 20) {
            frames = 0;
            int r = step();
            if (r < 0) {
                dead = 1;
                /* keep the card below the default mouse position (160,100)
                 * so the pointer never covers the hint text */
                gfx_fill_rect(64, 118, 192, 30, CDE_BLACK);
                gfx_rect(64, 118, 192, 30, CDE_LRED);
                gfx_text(80, 126, CDE_LRED, "GAME OVER");
                gfx_text(72, 136, CDE_WHITE, "Esc quit, R retry");
            }
        }
    }

    cde_exit();
    return 0;
}
