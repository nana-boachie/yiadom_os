# Yiadom OS

A fresh C operating system for learning, starting with a tiny 32-bit x86 kernel.
Assembly sets up the stack; kernel behavior is C. Zig supplies the C compiler
and linker.

## Build and run on Windows

Requirements: PowerShell, Zig, and QEMU for x86.

```powershell
.\run.ps1
```

This builds `build/yiadom.elf` and boots it in QEMU. To compile without running,
use `.\build.ps1`. QEMU loads the Multiboot ELF directly; it is not yet a disk
image. Close QEMU to stop.

## Lesson 1: boot and print

`src/boot.S` supplies the Multiboot header, disables interrupts, reserves a
16 KiB stack, and calls `kernel_main` with the bootloader magic value.
`linker.ld` places the kernel at 1 MiB.

`src/console.c` writes to VGA text memory at `0xB8000`. Each cell contains a
character byte and a color byte. `row * 80 + column` locates a cell. `volatile`
preserves hardware writes. The CPU halts with interrupts disabled afterward.
There is no standard library or host OS underneath this kernel.

Try changing the greeting and its color (`0x0A` green, `0x0B` cyan).
Rebuild after each change. Explain why the color is shifted left by eight bits.

## Lesson 2: a text console

`console_write` prints at a saved row and column. `\n` starts a new line;
`\r` returns to the start of the current line. After column 79, text wraps.
At the bottom of the screen, the console moves rows 1 through 24 upward,
clears the last row, and continues there. Existing characters retain their colors;
`console_set_color` affects subsequent output and cleared cells.

The cursor is a position stored in C variables; there is no visible hardware
cursor yet. Output is ASCII, without tab expansion or Unicode support.

Experiments in `src/kernel.c`:

- Change the loop count from 5 to 30 and observe which lines scroll away.
- Print a string longer than 80 characters to check wrapping.
- Print `"First\rNext"` and predict which characters remain.
- Explain why scrolling copies from top to bottom and clears the final row.

## Learning path toward processes

1. Console: newlines, cursor position, wrapping, scrolling.
2. CPU setup: global descriptor table and interrupt descriptor table.
3. Exceptions: report faults clearly.
4. Hardware interrupts: timer and keyboard.
5. Memory: boot memory map, physical page allocation, paging.
6. Kernel tasks: separate stacks and saved CPU registers.
7. Cooperative scheduling: two tasks switching with `yield`.
8. Preemption: timer-driven scheduling and task states.
9. User processes: separate address spaces, ring 3, system calls.

The current kernel has no processes, scheduler, input, allocator, or filesystem.
Build and understand one lesson at a time. Kernel tasks teach context switching;
isolated user processes require paging and privilege protection later.
