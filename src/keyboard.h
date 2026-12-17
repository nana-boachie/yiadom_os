#ifndef YIADOM_KEYBOARD_H
#define YIADOM_KEYBOARD_H

/* PS/2 keyboard, US layout. Ctrl+letter gives control codes 1-26. */
void keyboard_init(void);
/* Blocks the calling task until a key is pressed. */
char keyboard_getchar(void);

#endif
