#include "pipe.h"
#include "heap.h"
#include "io.h"
#include "kstring.h"
#include "task.h"

enum { MAX_WAITERS = 8 }; /* every program plus the shell */

struct pipe {
    char *data;
    uint32_t start, count, capacity, limit;
    uint8_t readers, writers, failed;
    struct task *waiters[MAX_WAITERS];
};

static struct pipe *make(uint32_t capacity, uint32_t limit)
{
    struct pipe *p = kmalloc(sizeof *p);
    char *data = kmalloc(capacity ? capacity : 1);
    if (!p || !data) {
        kfree(p);
        kfree(data);
        return 0;
    }
    memset(p, 0, sizeof *p);
    p->data = data;
    p->capacity = capacity;
    p->limit = limit;
    return p;
}

struct pipe *pipe_new(uint32_t limit)
{
    return make(limit ? limit : 256, limit);
}

struct pipe *pipe_from(const char *data, uint32_t length)
{
    struct pipe *p = make(length, length);
    if (p) {
        memcpy(p->data, data, length);
        p->count = length;
    }
    return p;
}

/* Wakes everyone waiting: each checks again whether it can go on. */
static void wake(struct pipe *p)
{
    for (int i = 0; i < MAX_WAITERS; ++i)
        if (p->waiters[i]) {
            task_unblock(p->waiters[i]);
            p->waiters[i] = 0;
        }
}

/* Blocks the caller until the pipe changes. Interrupts must be off. */
static void wait(struct pipe *p)
{
    struct task *self = task_current();
    int slot = -1;
    for (int i = 0; i < MAX_WAITERS; ++i) {
        if (p->waiters[i] == self) {
            slot = i;
            break;
        }
        if (!p->waiters[i] && slot < 0)
            slot = i;
    }
    if (slot >= 0)
        p->waiters[slot] = self;
    task_block();
}

void pipe_forget(struct pipe *p, struct task *task)
{
    if (p)
        for (int i = 0; i < MAX_WAITERS; ++i)
            if (p->waiters[i] == task)
                p->waiters[i] = 0;
}

void pipe_open(struct pipe *p, int writer)
{
    uint32_t flags = irq_save();
    if (writer)
        ++p->writers;
    else
        ++p->readers;
    irq_restore(flags);
}

void pipe_close(struct pipe *p, int writer)
{
    if (!p)
        return;
    uint32_t flags = irq_save();
    if (writer)
        --p->writers;
    else
        --p->readers;
    wake(p);
    int unused = !p->readers && !p->writers;
    irq_restore(flags);
    if (unused) {
        kfree(p->data);
        kfree(p);
    }
}

int pipe_failed(const struct pipe *p)
{
    return p->failed;
}

/* Adds what fits now; returns how much was taken. */
static uint32_t put(struct pipe *p, const char *data, uint32_t length)
{
    if (p->limit && length > p->limit - p->count)
        length = p->limit - p->count;
    if (p->start + p->count + length > p->capacity) {
        memmove(p->data, p->data + p->start, p->count);
        p->start = 0;
    }
    if (p->count + length > p->capacity) {
        uint32_t capacity = p->capacity;
        while (capacity < p->count + length)
            capacity *= 2;
        char *grown = kmalloc(capacity);
        if (!grown) {
            p->failed = 1;
            return length; /* dropped, so the writer never stalls */
        }
        memcpy(grown, p->data, p->count);
        kfree(p->data);
        p->data = grown;
        p->capacity = capacity;
    }
    memcpy(p->data + p->start + p->count, data, length);
    p->count += length;
    return length;
}

int32_t pipe_write(struct pipe *p, const char *data, uint32_t length)
{
    uint32_t flags = irq_save();
    int32_t result = (int32_t)length;
    while (length) {
        if (!p->readers) {
            result = -1;
            break;
        }
        uint32_t n = put(p, data, length);
        if (n) {
            data += n;
            length -= n;
            wake(p);
        } else {
            wait(p);
        }
    }
    irq_restore(flags);
    return result;
}

int32_t pipe_read(struct pipe *p, char *buffer, uint32_t capacity)
{
    uint32_t flags = irq_save();
    while (!p->count && p->writers)
        wait(p);
    uint32_t n = p->count < capacity ? p->count : capacity;
    memcpy(buffer, p->data + p->start, n);
    p->start += n;
    p->count -= n;
    if (!p->count)
        p->start = 0;
    if (n)
        wake(p);
    irq_restore(flags);
    return (int32_t)n;
}
