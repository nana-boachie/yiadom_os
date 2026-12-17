#include "keyboard.h"
#include "idt.h"
#include "io.h"
#include "task.h"
#include <stdint.h>

enum {
    DATA_PORT = 0x60, STATUS_PORT = 0x64,
    LEFT_SHIFT = 0x2A, RIGHT_SHIFT = 0x36, CTRL = 0x1D, CAPS_LOCK = 0x3A,
    RELEASED = 0x80, EXTENDED = 0xE0, BUFFER_SIZE = 128,
};

/* Scancode set 1, codes 0x00-0x39. */
static const char normal_map[59] =
    "\0\033" "1234567890-=" "\b\t" "qwertyuiop[]" "\n\0" "asdfghjkl;'`"
    "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char shift_map[59] =
    "\0\033" "!@#$%^&*()_+" "\b\t" "QWERTYUIOP{}" "\n\0" "ASDFGHJKL:\"~"
    "\0|" "ZXCVBNM<>?" "\0*\0 ";

static char buffer[BUFFER_SIZE];
static volatile unsigned head, tail;
static int shift, ctrl, caps, extended;
static struct task *waiter;

static void push(char c)
{
    unsigned next = (head + 1) % BUFFER_SIZE;
    if (next != tail) {
        buffer[head] = c;
        head = next;
    }
}

static struct interrupt_frame *on_key(struct interrupt_frame *frame)
{
    uint8_t code = inb(DATA_PORT);

    if (code == EXTENDED) {
        extended = 1;
        return frame;
    }
    int released = code & RELEASED;
    code &= (uint8_t)~RELEASED;
    int was_extended = extended;
    extended = 0;

    if (code == LEFT_SHIFT || code == RIGHT_SHIFT) {
        shift = !released;
    } else if (code == CTRL) {
        ctrl = !released;
    } else if (code == CAPS_LOCK) {
        if (!released)
            caps = !caps;
    } else if (!released && !was_extended && code < sizeof normal_map - 1) {
        char c = shift ? shift_map[code] : normal_map[code];
        if (c >= 'a' && c <= 'z' && caps)
            c = (char)(c - 'a' + 'A');
        else if (c >= 'A' && c <= 'Z' && caps)
            c = (char)(c - 'A' + 'a');
        if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            c = (char)(c & 0x1F);
        if (c)
            push(c);
    }

    if (waiter && head != tail) {
        task_unblock(waiter);
        waiter = 0;
        return scheduler_wake(frame);
    }
    return frame;
}

void keyboard_init(void)
{
    while (inb(STATUS_PORT) & 1) /* drop keys pressed during boot */
        inb(DATA_PORT);
    irq_install(1, on_key);
}

char keyboard_getchar(void)
{
    uint32_t flags = irq_save();
    while (head == tail) {
        waiter = task_current();
        task_block();
    }
    char c = buffer[tail];
    tail = (tail + 1) % BUFFER_SIZE;
    irq_restore(flags);
    return c;
}
