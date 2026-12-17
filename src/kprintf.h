#ifndef YIADOM_KPRINTF_H
#define YIADOM_KPRINTF_H

#include <stdarg.h>
#include <stddef.h>

/* Supports %d %i %u %x %X %p %s %c %%, with optional '-', '0' and width. */
int kvsnprintf(char *out, size_t size, const char *format, va_list args);
int ksnprintf(char *out, size_t size, const char *format, ...)
    __attribute__((format(printf, 3, 4)));
void kprintf(const char *format, ...) __attribute__((format(printf, 1, 2)));

#endif
