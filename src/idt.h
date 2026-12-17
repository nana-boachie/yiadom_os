#ifndef YIADOM_IDT_H
#define YIADOM_IDT_H

#include <stdint.h>

/* The registers saved by src/isr.S, lowest address first. */
struct interrupt_frame {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax; /* pushed by pusha */
    uint32_t vector, error_code;                     /* pushed by the stub */
    uint32_t eip, cs, eflags;                        /* pushed by the CPU */
};

enum { IRQ_BASE = 32, VECTOR_YIELD = 48, VECTOR_SYSCALL = 0x80 };

/* An IRQ handler may return a different frame to switch tasks. */
typedef struct interrupt_frame *(*irq_handler_t)(struct interrupt_frame *frame);

void idt_init(void);
void irq_install(unsigned irq, irq_handler_t handler);
__attribute__((noreturn)) void panic(const char *message);

#endif
