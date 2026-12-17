#include "kprintf.h"
#include "console.h"
#include "kstring.h"
#include <stdint.h>

struct out_buffer {
    char *data;
    size_t size;
    size_t length;
};

static void emit(struct out_buffer *b, char c)
{
    if (b->length + 1 < b->size)
        b->data[b->length] = c;
    b->length++;
}

static void emit_number(struct out_buffer *b, uint32_t value, unsigned base,
                        int upper, int width, char pad, int negative)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char text[12];
    int n = 0;
    do {
        text[n++] = digits[value % base];
        value /= base;
    } while (value);

    if (negative) {
        if (pad == '0') {
            emit(b, '-');
            width--;
        } else {
            text[n++] = '-';
        }
    }
    while (width > n) {
        emit(b, pad);
        width--;
    }
    while (n)
        emit(b, text[--n]);
}

int kvsnprintf(char *out, size_t size, const char *format, va_list args)
{
    struct out_buffer b;
    b.data = out;
    b.size = size;
    b.length = 0;

    for (; *format; ++format) {
        if (*format != '%') {
            emit(&b, *format);
            continue;
        }
        ++format;
        int left = 0, width = 0;
        char pad = ' ';
        if (*format == '-') {
            left = 1;
            ++format;
        }
        if (*format == '0') {
            pad = '0';
            ++format;
        }
        while (*format >= '0' && *format <= '9')
            width = width * 10 + (*format++ - '0');

        switch (*format) {
        case 'd':
        case 'i': {
            int v = va_arg(args, int);
            uint32_t magnitude = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
            emit_number(&b, magnitude, 10, 0, width, pad, v < 0);
            break;
        }
        case 'u':
            emit_number(&b, va_arg(args, uint32_t), 10, 0, width, pad, 0);
            break;
        case 'x':
            emit_number(&b, va_arg(args, uint32_t), 16, 0, width, pad, 0);
            break;
        case 'X':
            emit_number(&b, va_arg(args, uint32_t), 16, 1, width, pad, 0);
            break;
        case 'p':
            emit(&b, '0');
            emit(&b, 'x');
            emit_number(&b, (uint32_t)va_arg(args, void *), 16, 0, 8, '0', 0);
            break;
        case 'c':
            emit(&b, (char)va_arg(args, int));
            break;
        case 's': {
            const char *s = va_arg(args, const char *);
            if (!s)
                s = "(null)";
            int length = (int)strlen(s);
            if (!left)
                for (; width > length; --width)
                    emit(&b, ' ');
            while (*s)
                emit(&b, *s++);
            if (left)
                for (; width > length; --width)
                    emit(&b, ' ');
            break;
        }
        case '%':
            emit(&b, '%');
            break;
        case 0:
            --format; /* a lone % at the end */
            break;
        default:
            emit(&b, '%');
            emit(&b, *format);
            break;
        }
    }
    if (size)
        out[b.length < size ? b.length : size - 1] = 0;
    return (int)b.length;
}

int ksnprintf(char *out, size_t size, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = kvsnprintf(out, size, format, args);
    va_end(args);
    return n;
}

void kprintf(const char *format, ...)
{
    char text[512];
    va_list args;
    va_start(args, format);
    kvsnprintf(text, sizeof text, format, args);
    va_end(args);
    console_write(text);
}
