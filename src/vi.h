#ifndef YIADOM_VI_H
#define YIADOM_VI_H

struct fs_node;

/* Full-screen vi-style editor. `path` may be 0 for an unnamed buffer.
   Paths are resolved against `cwd`. Returns when the user quits. */
void vi_edit(struct fs_node *cwd, const char *path);

#endif
