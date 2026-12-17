#ifndef YIADOM_MOUSE_H
#define YIADOM_MOUSE_H

#include <stdint.h>

/* The PS/2 mouse on the keyboard controller's second port (IRQ 12). */
enum { MOUSE_LEFT = 1, MOUSE_RIGHT = 2, MOUSE_MIDDLE = 4 };

struct mouse_state {
    int32_t x, y;     /* position inside the bounds; y grows downwards */
    uint32_t buttons; /* MOUSE_LEFT | MOUSE_RIGHT | MOUSE_MIDDLE */
    uint32_t events;  /* counts packets: changes whenever something happens */
};

int mouse_init(void); /* 1 if a mouse answered */
int mouse_present(void);
void mouse_get(struct mouse_state *state);
/* The area the pointer moves in: 640 x 400 by default, the text screen's
   80 x 25 cells of 8 x 16 pixels. The desktop sets its own; the pointer
   goes to the middle. */
void mouse_set_bounds(uint32_t width, uint32_t height);
/* Called on every packet, e.g. to wake whoever waits for input; it
   returns 1 if it woke a task (so the scheduler can switch to it). */
void mouse_on_event(int (*callback)(void));

#endif
