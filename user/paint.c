/* paint [file]: draw with the mouse in a window. Left paints, right erases,
   click a colour to pick it; s saves, c clears, q quits (saving first). */
#include "sys.h"

enum {
    ACROSS = 128, DOWN = 96, /* the picture, in big pixels */
    BAR = 22,                /* the colour bar along the top */
    NOTE = 18,               /* the line of tips along the bottom */
};

#define BACK 0x16191Eu
#define TEXT 0xC8CDD5u

static const uint32_t palette[16] = {
    0xFFFFFF, 0x000000, 0x7F7F7F, 0xC3C3C3, 0x880015, 0xED1C24, 0xFF7F27, 0xFFF200,
    0x22B14C, 0x00A2E8, 0x3F48CC, 0xA349A4, 0xB97A57, 0xFFAEC9, 0xB5E61D, 0x99D9EA,
};

static const char magic[4] = { 'Y', 'P', 'N', 'T' };
static uint8_t pixels[DOWN][ACROSS];
static uint8_t color = 1;
static int cell = 1, left, top = BAR, width, height;
static int changed;
static int last_x = -1, last_y; /* where the stroke is; -1: no stroke */

static void draw_bar(const char *note)
{
    draw_fill(0, 0, width, BAR, BACK);
    for (int i = 0; i < 16; i++) {
        int x = 4 + i * 20;
        if (i == color)
            draw_fill(x - 2, 1, 20, 20, 0x6FA8F5);
        draw_fill(x, 3, 16, 16, palette[i]);
    }
    if (!note)
        note = "Left paints, right erases. s save, c clear, q quit";
    int y = height - NOTE + 1, fit = (width - 8) / 8, length = (int)strlen(note);
    draw_fill(0, y, width, 16, BACK);
    if (y > top)
        draw_bytes(4, y, note, length < fit ? length : fit, TEXT, BACK);
}

static void draw_all(void)
{
    draw_fill(0, 0, width, height, BACK);
    for (int y = 0; y < DOWN; y++) {
        for (int x = 0, end; x < ACROSS; x = end) {
            /* one fill for each run of the same colour */
            for (end = x + 1; end < ACROSS && pixels[y][end] == pixels[y][x]; end++)
                ;
            draw_fill(left + x * cell, top + y * cell, (end - x) * cell, cell, palette[pixels[y][x]]);
        }
    }
    draw_bar(0);
}

static void resize(int new_width, int new_height)
{
    width = new_width;
    height = new_height;
    int across = (width - 8) / ACROSS, down = (height - BAR - NOTE - 4) / DOWN;
    cell = across < down ? across : down;
    if (cell < 1)
        cell = 1;
    left = (width - ACROSS * cell) / 2;
    top = BAR + (height - BAR - NOTE - DOWN * cell) / 2;
    draw_all();
}

static void set_pixel(int x, int y, uint8_t c)
{
    if (pixels[y][x] == c)
        return;
    pixels[y][x] = c;
    changed = 1;
    draw_fill(left + x * cell, top + y * cell, cell, cell, palette[c]);
}

/* Paints from the last point to the big pixel under (px, py), so fast
   strokes have no gaps. Leaving the picture ends the stroke. */
static void stroke(int px, int py, uint32_t buttons)
{
    int x = px < left ? -1 : (px - left) / cell, y = py < top ? -1 : (py - top) / cell;
    if (x < 0 || y < 0 || x >= ACROSS || y >= DOWN) {
        last_x = -1;
        return;
    }
    int x0 = last_x < 0 ? x : last_x, y0 = last_x < 0 ? y : last_y;
    int dx = x > x0 ? x - x0 : x0 - x, dy = y > y0 ? y0 - y : y - y0;
    int step_x = x0 < x ? 1 : -1, step_y = y0 < y ? 1 : -1, error = dx + dy;
    for (;;) {
        set_pixel(x0, y0, buttons & 2 ? 0 : color);
        if (x0 == x && y0 == y)
            break;
        int twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            x0 += step_x;
        }
        if (twice <= dx) {
            error += dx;
            y0 += step_y;
        }
    }
    last_x = x;
    last_y = y;
}

static int save(const char *path)
{
    int file = file_open(path, WRITE_ONLY | CREATE | TRUNCATE);
    if (file < 0)
        return 0;
    int ok = file_write(file, magic, 4) >= 0 && file_write(file, pixels, sizeof pixels) >= 0;
    file_close(file);
    if (ok)
        changed = 0;
    return ok;
}

static void load(const char *path)
{
    char start[4];
    int file = file_open(path, READ_ONLY);
    if (file < 0)
        return;
    if (file_read(file, start, 4) == 4 && !memcmp(start, magic, 4))
        file_read(file, pixels, sizeof pixels);
    file_close(file);
    for (int i = 0; i < DOWN * ACROSS; i++)
        pixels[i / ACROSS][i % ACROSS] &= 15; /* a damaged file must not break us */
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/home/picture.pnt";
    struct event e;
    if (!window_open()) {
        eprint("paint: needs the desktop and a free tile\n");
        return 1;
    }
    load(path);
    for (;;) {
        if (!window_event(&e, FOREVER))
            continue;
        if (e.kind == EVENT_CLOSE || (e.kind == EVENT_KEY && (e.key == 3 || e.key == 'q')))
            break;
        if (e.kind == EVENT_REDRAW) {
            resize(e.x, e.y);
        } else if (e.kind == EVENT_MOUSE_DOWN && e.y < BAR) {
            if (e.x >= 4 && (e.x - 4) / 20 < 16) {
                color = (uint8_t)((e.x - 4) / 20);
                draw_bar(0);
            }
        } else if (e.kind == EVENT_MOUSE_DOWN) {
            last_x = -1;
            stroke(e.x, e.y, e.buttons);
        } else if (e.kind == EVENT_MOUSE_MOVE && e.buttons & 3) {
            stroke(e.x, e.y, e.buttons);
        } else if (e.kind == EVENT_MOUSE_UP) {
            last_x = -1;
        } else if (e.kind == EVENT_KEY && e.key == 's') {
            draw_bar(save(path) ? "saved" : "could not save");
        } else if (e.kind == EVENT_KEY && e.key == 'c') {
            memset(pixels, 0, sizeof pixels);
            changed = 1;
            draw_all();
        }
    }
    if (changed)
        save(path);
    window_close();
    return 0;
}
