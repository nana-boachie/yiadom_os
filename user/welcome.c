/* welcome: a short tour of the desktop, shown when a disk first starts. */
#include "sys.h"

#define BACK 0x16191Eu
#define TEXT 0xC8CDD5u
#define DIM 0x8A919Eu
#define TITLE 0x6FA8F5u
#define BUTTON 0x2B4F81u

enum { LEFT = 16, ROW = 18, BUTTON_WIDTH = 88, BUTTON_HEIGHT = 26, STEP = BUTTON_WIDTH + 12 };

static const char *const lines[] = {
    "*Welcome to Yiadom OS",
    "",
    "*Open an app",
    "Click Menu at the top left of the screen, or press Alt+A.",
    "The buttons below open some to start with.",
    "",
    "*Get around",
    "Every app and terminal is a tile, side by side.",
    "Click one to use it. The buttons at its top right make it",
    "full screen and close it. Alt+Tab goes to the next one.",
    "",
    "*Type commands",
    "The tile with the > is a terminal. Click it, type help",
    "and press Enter to see what it can do.",
    "",
    "*Copy and paste",
    "Drag over text in a terminal to copy it. Click the right",
    "button, or press Alt+V, to paste it.",
    "",
    "*Good to know",
    "Files are saved to disk by themselves.",
    "Deleted something in Files? Ctrl+Z brings it back.",
    "Alt+H lists all the keys, whenever you need them.",
};
enum { LINES = sizeof lines / sizeof lines[0] };

static const char *const buttons[] = { "Files", "Paint", "Snake", "Close" };
static const char *const programs[] = { "files", "paint", "snake" };
static const char seen[] = "/etc/welcome-seen";
static int hide = 1, box_y, button_y;

static void draw(int width, int height)
{
    int y = 10;
    draw_fill(0, 0, width, height, BACK);
    /* the choices stay visible even in a short tile */
    button_y = LINES * ROW + 24;
    if (button_y > height - 64)
        button_y = height - 64;
    box_y = button_y + BUTTON_HEIGHT + 12;
    for (int i = 0; i < LINES && y + ROW <= button_y; i++, y += ROW)
        draw_text(LEFT, y, lines[i] + (lines[i][0] == '*'), lines[i][0] == '*' ? TITLE : TEXT, BACK);
    for (int i = 0; i < 4; i++) {
        draw_fill(LEFT + i * STEP, button_y, BUTTON_WIDTH, BUTTON_HEIGHT, BUTTON);
        draw_text(LEFT + i * STEP + 24, button_y + 5, buttons[i], 0xFFFFFF, BUTTON);
    }
    draw_text(LEFT, box_y, hide ? "[x] Don't show this at startup" : "[ ] Don't show this at startup", DIM, BACK);
}

int main(int argc, char **argv)
{
    struct event e;
    (void)argc; (void)argv;
    int width = 0, height = 0, done = 0;
    if (!window_open()) {
        eprint("welcome: needs the desktop (and a free tile)\n");
        return 1;
    }
    while (!done) {
        window_event(&e, FOREVER);
        if (e.kind == EVENT_CLOSE || (e.kind == EVENT_KEY && (e.key == 'q' || e.key == 27 || e.key == '\n'))) {
            done = 1;
        } else if (e.kind == EVENT_KEY && e.key == ' ') {
            hide = !hide;
        } else if (e.kind == EVENT_REDRAW) {
            width = e.x;
            height = e.y;
        } else if (e.kind == EVENT_MOUSE_DOWN && e.y >= box_y && e.y < box_y + 16) {
            hide = !hide;
        } else if (e.kind == EVENT_MOUSE_DOWN && e.y >= button_y && e.y < button_y + BUTTON_HEIGHT && e.x >= LEFT) {
            int i = (e.x - LEFT) / STEP;
            if (i < 3 && (e.x - LEFT) % STEP < BUTTON_WIDTH)
                spawn(programs[i], 1);
            done = i == 3;
        } else {
            continue;
        }
        draw(width, height);
    }
    window_close();
    if (hide) {
        int file = file_open(seen, WRITE_ONLY | CREATE);
        if (file >= 0)
            file_close(file);
    } else {
        remove_path(seen, 0);
    }
    return 0;
}
