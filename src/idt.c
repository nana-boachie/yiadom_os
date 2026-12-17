#include "idt.h"
#include "desktop.h"
#include "console.h"
#include "gdt.h"
#include "kprintf.h"
#include "pic.h"
#include "process.h"
#include "task.h"

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t zero;
    uint8_t type_attributes;
    uint16_t offset_high;
} __attribute__((packed));

struct idt_pointer {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

enum { IDT_ENTRIES = 256, STUB_COUNT = 49, INTERRUPT_GATE = 0x8E };

static struct idt_entry idt[IDT_ENTRIES];
static struct idt_pointer idtr;
static irq_handler_t irq_handlers[16];
extern const uint32_t isr_stub_table[STUB_COUNT];
extern void isr128(void);

static const char *const exception_names[32] = {
    "Divide error", "Debug", "Non-maskable interrupt", "Breakpoint",
    "Overflow", "Bound range exceeded", "Invalid opcode", "Device not available",
    "Double fault", "Coprocessor segment overrun", "Invalid TSS",
    "Segment not present", "Stack-segment fault", "General protection fault",
    "Page fault", "Reserved", "x87 floating-point error", "Alignment check",
    "Machine check", "SIMD floating-point error", "Virtualization error",
    "Control protection error", "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Hypervisor injection", "VMM communication",
    "Security exception", "Reserved",
};

static void set_gate(unsigned vector, uint32_t handler, uint8_t type)
{
    idt[vector].offset_low = (uint16_t)(handler & 0xFFFF);
    idt[vector].selector = GDT_KERNEL_CODE;
    idt[vector].zero = 0;
    idt[vector].type_attributes = type;
    idt[vector].offset_high = (uint16_t)(handler >> 16);
}

void idt_init(void)
{
    for (unsigned vector = 0; vector < STUB_COUNT; ++vector)
        set_gate(vector, isr_stub_table[vector], INTERRUPT_GATE);
    /* Privilege 3 (0xEE): the only gate programs may call with int. */
    set_gate(VECTOR_SYSCALL, (uint32_t)isr128, 0xEE);
    idtr.limit = sizeof idt - 1;
    idtr.base = (uint32_t)&idt;
    __asm__ volatile("lidt %0" : : "m"(idtr) : "memory");
}

void irq_install(unsigned irq, irq_handler_t handler)
{
    irq_handlers[irq] = handler;
    pic_unmask(irq);
}

static void panic_header(void)
{
    __asm__ volatile("cli");
    console_capture(0, 0); /* a panic always reaches the screen */
    console_set_color(0x4F);
    kprintf("\n *** KERNEL PANIC in task '%s' *** \n", task_current_name());
}

void panic(const char *message)
{
    panic_header();
    kprintf(" %s \n System halted.\n", message);
    desktop_panic();
    for (;;)
        __asm__ volatile("cli; hlt");
}

static __attribute__((noreturn)) void exception_panic(struct interrupt_frame *f)
{
    panic_header();
    kprintf(" %s (exception %u), error code 0x%x \n",
            exception_names[f->vector], f->vector, f->error_code);
    if (f->vector == 14) {
        uint32_t address;
        __asm__ volatile("mov %%cr2, %0" : "=r"(address));
        kprintf(" Faulting address %p: %s, %s, %s \n", (void *)address,
                f->error_code & 1 ? "protection violation" : "page not present",
                f->error_code & 2 ? "write" : "read",
                f->error_code & 4 ? "user mode" : "kernel mode");
    }
    kprintf(" eip=%08x  cs=%04x  eflags=%08x \n", f->eip, f->cs, f->eflags);
    kprintf(" eax=%08x ebx=%08x ecx=%08x edx=%08x \n", f->eax, f->ebx, f->ecx, f->edx);
    kprintf(" esi=%08x edi=%08x ebp=%08x esp=%08x \n", f->esi, f->edi, f->ebp,
            f->esp + 20); /* esp before the CPU and stub pushed the frame */
    kprintf(" System halted.\n");
    desktop_panic();
    for (;;)
        __asm__ volatile("cli; hlt");
}

struct interrupt_frame *isr_handler(struct interrupt_frame *frame);
struct interrupt_frame *isr_handler(struct interrupt_frame *frame)
{
    uint32_t vector = frame->vector;

    if (vector < IRQ_BASE) {
        if (vector == 3) { /* breakpoint: a trap, safe to continue */
            kprintf("[breakpoint at %p]\n", (void *)frame->eip);
            return frame;
        }
        struct interrupt_frame *resume = process_fault(frame, exception_names[vector]);
        if (resume)
            return resume;
        exception_panic(frame);
    }

    if (vector < IRQ_BASE + 16) {
        unsigned irq = vector - IRQ_BASE;
        if (pic_is_spurious(irq))
            return frame;
        /* Acknowledge first: the handler may switch to another task and
           only come back here much later. */
        pic_send_eoi(irq);
        if (irq_handlers[irq])
            frame = irq_handlers[irq](frame);
        return frame;
    }

    if (vector == VECTOR_YIELD)
        return schedule(frame);
    if (vector == VECTOR_SYSCALL)
        return process_syscall(frame);

    return frame;
}
