#ifndef YIADOM_PIPE_H
#define YIADOM_PIPE_H

#include <stdint.h>

struct task;

/* A one-way byte stream between programs (and the shell). Writers block
   while it is full, readers block while it is empty. Readers see the end
   once every writer has closed it; writers fail once every reader has. */
struct pipe;

enum { PIPE_SIZE = 2048 };

/* limit = how much it holds before writers wait; 0 = grows as needed (for
   pipes the shell reads, so a full pipe can never stall a pipeline). */
struct pipe *pipe_new(uint32_t limit);
/* A finished pipe holding `data`: what `< file` reads from. */
struct pipe *pipe_from(const char *data, uint32_t length);

void pipe_open(struct pipe *pipe, int writer);  /* add a reader or writer */
void pipe_close(struct pipe *pipe, int writer); /* freed when nobody is left */
void pipe_forget(struct pipe *pipe, struct task *task); /* a waiter that died */

/* Both block. read returns 0 at the end; write returns -1 once nobody
   reads (and drops what it could not deliver). */
int32_t pipe_read(struct pipe *pipe, char *buffer, uint32_t capacity);
int32_t pipe_write(struct pipe *pipe, const char *data, uint32_t length);
int pipe_failed(const struct pipe *pipe); /* an unlimited pipe ran out of memory */

#endif
