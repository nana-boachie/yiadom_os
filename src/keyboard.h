#ifndef YIADOM_KEYBOARD_H
#define YIADOM_KEYBOARD_H

/* PS/2 keyboard, US layout. Ctrl+letter gives control codes 1-26. Keys go
   to the focused terminal; with Alt held they go to the desktop instead.
   Keys without a character arrive as these codes. */
enum {
    KEY_UP = 0x80, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
    KEY_HOME, KEY_END, KEY_DELETE, KEY_PAGE_UP, KEY_PAGE_DOWN, KEY_BACKTAB,
};

void keyboard_init(void);
/* Blocks the calling task until a key is pressed; returns 1-255. */
int keyboard_getkey(void);
/* The same, but returns -1 without a key once stop() says so. Whoever
   makes stop() true must task_unblock the waiting task. */
int keyboard_getkey_or(int (*stop)(void));
/* Wakes the task waiting for a key, so it can check its stop function
   (the mouse does this). 1 if a task was waiting. */
int keyboard_wake(void);
struct terminal;
int keyboard_wake_terminal(struct terminal *t);
/* Stop waking `task`, which is ending. */
struct task;
void keyboard_forget(struct task *task);

#endif
