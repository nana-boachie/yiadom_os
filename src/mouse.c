#include "mouse.h"
#include "idt.h"
#include "io.h"
#include "pic.h"
#include "task.h"

enum {
    DATA_PORT = 0x60, STATUS_PORT = 0x64, COMMAND_PORT = 0x64,
    OUTPUT_FULL = 1, INPUT_FULL = 2, FROM_MOUSE = 0x20,
    ACK = 0xFA, SYNC = 0x08, X_SIGN = 0x10, Y_SIGN = 0x20, X_OVERFLOW = 0x40, Y_OVERFLOW = 0x80,
};

static volatile struct mouse_state state;
static uint32_t width = 640, height = 400;
static uint8_t packet[3];
static unsigned received;
static int present;
static int (*callback)(void);

/* The controller is slow: wait until it can take a byte, or has one. */
static int wait_input_clear(void)
{
    for (unsigned i = 0; i < 100000; ++i)
        if (!(inb(STATUS_PORT) & INPUT_FULL))
            return 1;
    return 0;
}

static int wait_output(void)
{
    for (unsigned i = 0; i < 100000; ++i)
        if (inb(STATUS_PORT) & OUTPUT_FULL)
            return 1;
    return 0;
}

static void controller(uint8_t command)
{
    wait_input_clear();
    outb(COMMAND_PORT, command);
}

/* Sends a byte to the mouse (through the controller); 1 if it says ACK. */
static int to_mouse(uint8_t value)
{
    controller(0xD4);
    wait_input_clear();
    outb(DATA_PORT, value);
    return wait_output() && inb(DATA_PORT) == ACK;
}

static int32_t clamp(int32_t value, uint32_t limit)
{
    return value < 0 ? 0 : value >= (int32_t)limit ? (int32_t)limit - 1 : value;
}

static struct interrupt_frame *on_mouse(struct interrupt_frame *frame)
{
    uint8_t status = inb(STATUS_PORT);
    if (!(status & OUTPUT_FULL) || !(status & FROM_MOUSE))
        return frame;
    uint8_t byte = inb(DATA_PORT);
    if (received == 0 && !(byte & SYNC))
        return frame; /* out of step: wait for a first byte */
    packet[received++] = byte;
    if (received < 3)
        return frame;
    received = 0;

    uint8_t flags = packet[0];
    if (flags & (X_OVERFLOW | Y_OVERFLOW))
        return frame;
    int32_t dx = (int32_t)packet[1] - ((flags & X_SIGN) ? 256 : 0);
    int32_t dy = (int32_t)packet[2] - ((flags & Y_SIGN) ? 256 : 0);
    state.x = clamp(state.x + dx, width);
    state.y = clamp(state.y - dy, height); /* the mouse counts up as "up" */
    state.buttons = flags & 7;
    ++state.events;
    if (callback && callback())
        return scheduler_wake(frame);
    return frame;
}

int mouse_init(void)
{
    controller(0xA8); /* enable the second port */
    controller(0x20); /* read the configuration byte */
    if (!wait_output())
        return 0;
    uint8_t config = inb(DATA_PORT);
    config |= 2;      /* interrupts from the second port */
    config &= ~0x20u; /* its clock on */
    controller(0x60);
    wait_input_clear();
    outb(DATA_PORT, config);

    while (inb(STATUS_PORT) & OUTPUT_FULL)
        inb(DATA_PORT);
    if (!to_mouse(0xF6) || !to_mouse(0xF4)) /* defaults, then start reporting */
        return 0;
    state.x = (int32_t)width / 2;
    state.y = (int32_t)height / 2;
    present = 1;
    irq_install(12, on_mouse);
    pic_unmask(2); /* the second PIC reaches the CPU through IRQ 2 */
    return 1;
}

int mouse_present(void)
{
    return present;
}

void mouse_get(struct mouse_state *out)
{
    uint32_t flags = irq_save();
    out->x = state.x;
    out->y = state.y;
    out->buttons = state.buttons;
    out->events = state.events;
    irq_restore(flags);
}

void mouse_set_bounds(uint32_t w, uint32_t h)
{
    uint32_t flags = irq_save();
    width = w ? w : 1;
    height = h ? h : 1;
    state.x = (int32_t)width / 2; /* a new screen: start in its middle */
    state.y = (int32_t)height / 2;
    irq_restore(flags);
}

void mouse_on_event(int (*function)(void))
{
    callback = function;
}
