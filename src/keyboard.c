#include "keyboard.h"
#include "console.h"
#include "desktop.h"
#include "idt.h"
#include "io.h"
#include "process.h"
#include "task.h"
#include <stdint.h>

enum {
    DATA_PORT = 0x60, STATUS_PORT = 0x64,
    LEFT_SHIFT = 0x2A, RIGHT_SHIFT = 0x36, CTRL = 0x1D, ALT = 0x38, CAPS_LOCK = 0x3A,
    RELEASED = 0x80, EXTENDED = 0xE0,
};

/* Scancode set 1, codes 0x00-0x39. */
static const char normal_map[59] =
    "\0\033" "1234567890-=" "\b\t" "qwertyuiop[]" "\n\0" "asdfghjkl;'`"
    "\0\\" "zxcvbnm,./" "\0*\0 ";
static const char shift_map[59] =
    "\0\033" "!@#$%^&*()_+" "\b\t" "QWERTYUIOP{}" "\n\0" "ASDFGHJKL:\"~"
    "\0|" "ZXCVBNM<>?" "\0*\0 ";

static int shift, ctrl, alt, caps, extended;

/* Keys go to the focused terminal's queue. */
static void push(uint8_t key)
{
    struct terminal *t = console_focused();
    if (!t)
        return;
    unsigned next = (t->head + 1) % TERMINAL_KEYS;
    if (next != t->tail) {
        t->keys[t->head] = key;
        t->head = next;
    }
}

static int wake(struct terminal *t)
{
    if (!t || !t->waiter || t->head == t->tail)
        return 0;
    task_unblock(t->waiter);
    t->waiter = 0;
    return 1;
}

/* Extended (0xE0-prefixed) keys: arrows and the navigation block. */
static uint8_t extended_key(uint8_t code)
{
    switch (code) {
    case 0x48: return KEY_UP;
    case 0x50: return KEY_DOWN;
    case 0x4B: return KEY_LEFT;
    case 0x4D: return KEY_RIGHT;
    case 0x47: return KEY_HOME;
    case 0x4F: return KEY_END;
    case 0x53: return KEY_DELETE;
    case 0x49: return KEY_PAGE_UP;
    case 0x51: return KEY_PAGE_DOWN;
    case 0x1C: return '\n'; /* keypad Enter */
    case 0x35: return '/';  /* keypad slash */
    default: return 0;
    }
}

static struct interrupt_frame *on_key(struct interrupt_frame *frame)
{
    if (inb(STATUS_PORT) & 0x20)
        return frame; /* a mouse byte: IRQ 12 reads it */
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
        if (!was_extended) /* some keyboards send fake shifts with 0xE0 */
            shift = !released;
    } else if (code == CTRL) {
        ctrl = !released; /* left and right Ctrl */
    } else if (code == ALT) {
        alt = !released;  /* left and right Alt: the desktop's keys */
    } else if (!released && ((alt && desktop_active()) || desktop_takes_keys())) {
        int key = was_extended ? extended_key(code) : code < sizeof normal_map - 1 ? normal_map[code] : 0;
        if (shift && key == '\t')
            key = KEY_BACKTAB;
        desktop_hotkey(key);
    } else if (code == CAPS_LOCK) {
        if (!released)
            caps = !caps;
    } else if (!released && was_extended) {
        uint8_t key = extended_key(code);
        if (key)
            push(key);
    } else if (!released && code < sizeof normal_map - 1) {
        char c = shift ? shift_map[code] : normal_map[code];
        if (c >= 'a' && c <= 'z' && caps)
            c = (char)(c - 'a' + 'A');
        else if (c >= 'A' && c <= 'Z' && caps)
            c = (char)(c - 'A' + 'a');
        if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            c = (char)(c & 0x1F);
        /* Ctrl+C stops the program in the foreground, if one is running. */
        if (c == 3 && process_interrupt(console_focused())) {
            if (task_current()->state == TASK_DEAD)
                return schedule(frame);
            return scheduler_wake(frame);
        }
        if (c)
            push((uint8_t)c);
    }

    return wake(console_focused()) ? scheduler_wake(frame) : frame;
}

int keyboard_wake_terminal(struct terminal *t)
{
    if (!t || !t->waiter)
        return 0;
    task_unblock(t->waiter);
    t->waiter = 0;
    return 1;
}

int keyboard_wake(void)
{
    return keyboard_wake_terminal(console_focused());
}

void keyboard_forget(struct task *task)
{
    struct terminal *t = console_terminal_of(task);
    if (t && t->waiter == task)
        t->waiter = 0;
}

void keyboard_init(void)
{
    while (inb(STATUS_PORT) & 1) /* drop keys pressed during boot */
        inb(DATA_PORT);
    irq_install(1, on_key);
}

int keyboard_getkey(void)
{
    return keyboard_getkey_or(0);
}

int keyboard_getkey_or(int (*stop)(void))
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    while (t->head == t->tail) {
        if (stop && stop()) {
            t->waiter = 0;
            irq_restore(flags);
            return -1;
        }
        t->waiter = task_current();
        task_block();
    }
    uint8_t key = t->keys[t->tail];
    t->tail = (t->tail + 1) % TERMINAL_KEYS;
    irq_restore(flags);
    return key;
}
