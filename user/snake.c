/* snake: steer a growing snake to the food without hitting a wall or
   yourself. Arrows or WASD steer, p pauses, Space starts again, q quits. */
#include "sys.h"

enum {
    CELL = 16,
    TOP = 20, /* the score line */
    MAX_WIDTH = 64, MAX_HEIGHT = 48, MAX_LENGTH = MAX_WIDTH * MAX_HEIGHT,
};

#define BACK 0x0E1014u
#define BOARD 0x161A20u
#define BODY 0x5FB85Au
#define HEAD 0x9BE38Cu
#define FOOD 0xE5534Bu
#define TEXT 0xC8CDD5u

struct point {
    int8_t x, y;
};

static int columns, rows, left, top, width, height;
static struct point body[MAX_LENGTH]; /* a ring: the head at `head`, the tail length - 1 behind it */
static int head, length;
static uint8_t taken[MAX_HEIGHT][MAX_WIDTH];
static struct point direction, next_direction, food;
static int score, best;
static int over, paused, waiting; /* waiting: a new game starts at the first arrow key */
static uint32_t seed;

static int random_below(int limit)
{
    seed = seed * 1103515245u + 12345;
    return (int)((seed >> 16) % (uint32_t)limit);
}

static struct point part(int i) /* 0 is the head */
{
    return body[(head + MAX_LENGTH - i) % MAX_LENGTH];
}

static void draw_cell(struct point p, uint32_t color)
{
    draw_fill(left + p.x * CELL + 1, top + p.y * CELL + 1, CELL - 2, CELL - 2, color);
}

static void place_food(void)
{
    do {
        food.x = (int8_t)random_below(columns);
        food.y = (int8_t)random_below(rows);
    } while (taken[food.y][food.x]);
}

static void reset(void)
{
    memset(taken, 0, sizeof taken);
    head = 2;
    length = 3;
    for (int i = 0; i < 3; i++) {
        body[i].x = (int8_t)(columns / 2 - 2 + i);
        body[i].y = (int8_t)(rows / 2);
        taken[body[i].y][body[i].x] = 1;
    }
    direction.x = 1;
    direction.y = 0;
    next_direction = direction;
    score = over = paused = 0;
    waiting = 1;
    place_food();
}

static void draw_score(void)
{
    char line[96] = "Score ", number[12];
    append(line, sizeof line, num_text(score, number));
    append(line, sizeof line, "   Best ");
    append(line, sizeof line, num_text(best, number));
    append(line, sizeof line, over ? "   Game over: Space plays again, q quits"
                            : paused ? "   Paused: p to go on"
                            : waiting ? "   Press an arrow key to start" : "   arrows steer, p pause, q quit");
    int fit = (width - 8) / 8, n = (int)strlen(line);
    draw_fill(0, 0, width, TOP, BACK);
    draw_bytes(4, 2, line, n < fit ? n : fit, over ? FOOD : TEXT, BACK);
}

static void draw_all(void)
{
    draw_fill(0, 0, width, height, BACK);
    draw_fill(left, top, columns * CELL, rows * CELL, BOARD);
    for (int i = 0; i < length; i++)
        draw_cell(part(i), i ? BODY : HEAD);
    draw_cell(food, FOOD);
    draw_score();
}

static void step(void)
{
    direction = next_direction;
    struct point from = part(0), next = from;
    next.x = (int8_t)(next.x + direction.x);
    next.y = (int8_t)(next.y + direction.y);
    int outside = next.x < 0 || next.y < 0 || next.x >= columns || next.y >= rows;
    int eats = next.x == food.x && next.y == food.y;
    if (!eats) {
        /* the tail moves out of the way first */
        struct point tail = part(--length);
        taken[tail.y][tail.x] = 0;
        draw_cell(tail, BOARD);
    }
    if (outside || taken[next.y][next.x]) {
        over = 1;
        if (score > best)
            best = score;
        draw_cell(from, FOOD);
        draw_score();
        return;
    }
    draw_cell(from, BODY);
    head = (head + 1) % MAX_LENGTH;
    body[head] = next;
    length++;
    taken[next.y][next.x] = 1;
    draw_cell(next, HEAD);
    if (eats) {
        score++;
        place_food();
        draw_cell(food, FOOD);
        draw_score();
    }
}

/* 1 if the key steers. No turning straight back into yourself. */
static int steer(int key)
{
    int x = 0, y = 0;
    switch (key) {
    case KEY_UP: case 'w': y = -1; break;
    case KEY_DOWN: case 's': y = 1; break;
    case KEY_LEFT: case 'a': x = -1; break;
    case KEY_RIGHT: case 'd': x = 1; break;
    default: return 0;
    }
    if (x + direction.x || y + direction.y) {
        next_direction.x = (int8_t)x;
        next_direction.y = (int8_t)y;
    }
    return 1;
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static uint32_t next_time(void)
{
    return time_ms() + (uint32_t)(score * 4 < 80 ? 140 - score * 4 : 60);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct event e;
    if (!window_open()) {
        eprint("snake: needs the desktop and a free tile\n");
        return 1;
    }
    seed = time_ms() ^ my_pid() << 16;
    uint32_t next_step = 0;
    for (;;) {
        int running = columns && !over && !paused && !waiting;
        int left_ms = (int)(next_step - time_ms());
        if (!window_event(&e, !running ? FOREVER : left_ms > 0 ? (uint32_t)left_ms : 0)) {
            if (running) {
                step();
                next_step = next_time();
            }
            continue;
        }
        if (e.kind == EVENT_CLOSE || (e.kind == EVENT_KEY && (e.key == 'q' || e.key == 3)))
            break;
        if (e.kind == EVENT_REDRAW) {
            int new_columns = clamp((e.x - 8) / CELL, 8, MAX_WIDTH), new_rows = clamp((e.y - TOP - 8) / CELL, 6, MAX_HEIGHT);
            width = e.x;
            height = e.y;
            left = (width - new_columns * CELL) / 2;
            top = TOP + (height - TOP - new_rows * CELL) / 2;
            if (new_columns != columns || new_rows != rows) {
                columns = new_columns; /* a new size: a new game */
                rows = new_rows;
                reset();
            }
            draw_all();
            next_step = next_time();
        } else if (e.kind == EVENT_KEY) {
            if (steer(e.key)) {
                if (waiting && !over) {
                    waiting = 0;
                    draw_score();
                    next_step = next_time();
                }
            } else if (e.key == 'p' && !over) {
                paused = !paused;
                draw_score();
                next_step = next_time();
            } else if ((e.key == ' ' || e.key == '\n') && over) {
                reset();
                draw_all();
            }
        }
    }
    window_close();
    return 0;
}
