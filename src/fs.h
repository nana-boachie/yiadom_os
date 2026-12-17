#ifndef YIADOM_FS_H
#define YIADOM_FS_H

#include <stddef.h>
#include <stdint.h>

/* An in-memory tree of folders and files. Everything is lost on reboot. */
enum { FS_NAME_MAX = 32, FS_PATH_MAX = 256 };

struct fs_node {
    char name[FS_NAME_MAX];
    int is_dir;
    struct fs_node *parent;
    struct fs_node *children; /* folders: first child, sorted by name */
    struct fs_node *next;     /* next sibling */
    char *data;               /* files: contents (not NUL-terminated) */
    uint32_t size, capacity;
    uint16_t opens;           /* open handles in programs: can't be removed */
    uint16_t keeps;           /* shells with it as their folder */
};

enum fs_result {
    FS_OK, FS_NOT_FOUND, FS_EXISTS, FS_NOT_DIR, FS_IS_DIR, FS_NOT_EMPTY,
    FS_BAD_NAME, FS_NO_MEMORY, FS_BUSY, FS_INTO_ITSELF, FS_OPEN, FS_TOO_MANY,
};

void fs_init(void);
struct fs_node *fs_root(void);
const char *fs_error(int result);

/* Paths may be absolute ("/home/a") or relative to `cwd` ("../a").
   "." and ".." work everywhere. */
struct fs_node *fs_lookup(struct fs_node *cwd, const char *path);
int fs_create(struct fs_node *cwd, const char *path, int is_dir, struct fs_node **created);
int fs_remove(struct fs_node *cwd, const char *path, int recursive);
int fs_move(struct fs_node *cwd, const char *from, const char *to);
int fs_copy(struct fs_node *cwd, const char *from, const char *to);
int fs_write(struct fs_node *file, const char *data, uint32_t length, int append);
/* For file handles: write at an offset (a gap fills with zeros) and read
   from one; reads return how many bytes were copied. */
int fs_write_at(struct fs_node *file, uint32_t at, const char *data, uint32_t length);
uint32_t fs_read_at(const struct fs_node *file, uint32_t at, char *out, uint32_t length);
/* A folder that must never be removed: the shell's current folder. */
void fs_keep(struct fs_node *old_dir, struct fs_node *new_dir);
void fs_path(const struct fs_node *node, char *out, size_t size);
/* Saving to disk: the whole tree as one block, and back. fs_serialize
   allocates *data (free it with kfree) and reports the change count it
   captured. fs_deserialize replaces the tree only if the data is valid. */
uint32_t fs_change_count(void);
int fs_serialize(char **data, uint32_t *length, uint32_t *change_count);
int fs_deserialize(const char *data, uint32_t length);

/* Totals for files and folders below `node`, including itself. */
void fs_usage(const struct fs_node *node, uint32_t *files, uint32_t *dirs, uint32_t *bytes);

#endif
