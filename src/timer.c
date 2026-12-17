#include "timer.h"
#include "idt.h"
#include "io.h"
#include "task.h"

enum { PIT_FREQUENCY = 1193182, PIT_CHANNEL0 = 0x40, PIT_COMMAND = 0x43 };

static volatile uint32_t ticks;

static struct interrupt_frame *on_tick(struct interrupt_frame *frame)
{
    ++ticks;
    return scheduler_tick(frame);
}

void timer_init(void)
{
    uint32_t divisor = PIT_FREQUENCY / TIMER_HZ;
    outb(PIT_COMMAND, 0x36); /* channel 0, low then high byte, square wave */
    outb(PIT_CHANNEL0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CHANNEL0, (uint8_t)(divisor >> 8));
    irq_install(0, on_tick);
}

uint32_t timer_ticks(void)
{
    return ticks;
}

uint32_t timer_milliseconds(void)
{
    return ticks * (1000 / TIMER_HZ);
}
