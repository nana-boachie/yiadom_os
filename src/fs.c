#include "fs.h"
#include "heap.h"
#include "kstring.h"

static struct fs_node root;

static const char *const messages[] = {
    "ok", "no such file or folder", "already exists", "not a folder",
    "is a folder", "folder is not empty", "invalid name", "out of memory",
    "in use as the current folder", "cannot move a folder into itself",
};

const char *fs_error(int result)
{
    if (result < 0 || (unsigned)result >= sizeof messages / sizeof messages[0])
        return "unknown error";
    return messages[result];
}

struct fs_node *fs_root(void)
{
    return &root;
}

/* ---- tree helpers ----------------------------------------------------- */

static struct fs_node *find_child(const struct fs_node *dir, const char *name)
{
    for (struct fs_node *c = dir->children; c; c = c->next)
        if (!strcmp(c->name, name))
            return c;
    return 0;
}

static void attach(struct fs_node *dir, struct fs_node *node)
{
    struct fs_node **link = &dir->children;
    while (*link && strcmp((*link)->name, node->name) < 0)
        link = &(*link)->next;
    node->next = *link;
    *link = node;
    node->parent = dir;
}

static void detach(struct fs_node *node)
{
    struct fs_node **link = &node->parent->children;
    while (*link != node)
        link = &(*link)->next;
    *link = node->next;
    node->next = 0;
    node->parent = 0;
}

static void destroy(struct fs_node *node)
{
    while (node->children) {
        struct fs_node *child = node->children;
        node->children = child->next;
        destroy(child);
    }
    kfree(node->data);
    kfree(node);
}

static int is_ancestor(const struct fs_node *maybe_ancestor, const struct fs_node *node)
{
    for (; node; node = node->parent)
        if (node == maybe_ancestor)
            return 1;
    return 0;
}

static int valid_name(const char *name)
{
    size_t length = strlen(name);
    if (!length || length >= FS_NAME_MAX || !strcmp(name, ".") || !strcmp(name, ".."))
        return 0;
    for (size_t i = 0; i < length; ++i)
        if (name[i] == '/' || name[i] < ' ' || name[i] == '>')
            return 0;
    return 1;
}

/* ---- path resolution -------------------------------------------------- */

/* Copies the next path component into `part`; returns the rest of the path
   or 0 at the end. */
static const char *next_part(const char *path, char *part, int *too_long)
{
    while (*path == '/')
        ++path;
    if (!*path)
        return 0;
    size_t n = 0;
    *too_long = 0;
    while (*path && *path != '/') {
        if (n + 1 < FS_NAME_MAX)
            part[n++] = *path;
        else
            *too_long = 1;
        ++path;
    }
    part[n] = 0;
    return path;
}

struct fs_node *fs_lookup(struct fs_node *cwd, const char *path)
{
    struct fs_node *node = (path[0] == '/' || !cwd) ? &root : cwd;
    char part[FS_NAME_MAX];
    int too_long;
    while ((path = next_part(path, part, &too_long))) {
        if (too_long || !node->is_dir)
            return 0;
        if (!strcmp(part, "."))
            continue;
        if (!strcmp(part, "..")) {
            if (node->parent)
                node = node->parent;
            continue;
        }
        node = find_child(node, part);
        if (!node)
            return 0;
    }
    return node;
}

/* Splits "a/b/c" into the folder for "a/b" and the name "c". */
static int resolve_parent(struct fs_node *cwd, const char *path,
                          struct fs_node **parent, char *name)
{
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/')
        --length;
    size_t slash = length;
    while (slash > 0 && path[slash - 1] != '/')
        --slash;
    if (length - slash >= FS_NAME_MAX || length == slash)
        return FS_BAD_NAME;
    memcpy(name, path + slash, length - slash);
    name[length - slash] = 0;

    char dir_path[FS_PATH_MAX];
    if (slash >= sizeof dir_path)
        return FS_BAD_NAME;
    memcpy(dir_path, path, slash);
    dir_path[slash] = 0;
    if (slash == 0) {
        *parent = cwd ? cwd : &root;
    } else {
        *parent = fs_lookup(cwd, dir_path);
        if (!*parent)
            return FS_NOT_FOUND;
    }
    if (!(*parent)->is_dir)
        return FS_NOT_DIR;
    return valid_name(name) ? FS_OK : FS_BAD_NAME;
}

/* ---- operations ------------------------------------------------------- */

int fs_create(struct fs_node *cwd, const char *path, int is_dir, struct fs_node **created)
{
    struct fs_node *parent;
    char name[FS_NAME_MAX];
    int result = resolve_parent(cwd, path, &parent, name);
    if (result != FS_OK)
        return result;
    if (find_child(parent, name))
        return FS_EXISTS;
    struct fs_node *node = kzalloc(sizeof *node);
    if (!node)
        return FS_NO_MEMORY;
    strlcopy(node->name, name, sizeof node->name);
    node->is_dir = is_dir;
    attach(parent, node);
    if (created)
        *created = node;
    return FS_OK;
}

/* The shell's current folder and its ancestors must not disappear. */
static int in_use(const struct fs_node *node, const struct fs_node *cwd)
{
    return node == &root || (cwd && is_ancestor(node, cwd));
}

int fs_remove(struct fs_node *cwd, const char *path, int recursive)
{
    struct fs_node *node = fs_lookup(cwd, path);
    if (!node)
        return FS_NOT_FOUND;
    if (in_use(node, cwd))
        return FS_BUSY;
    if (node->is_dir && node->children && !recursive)
        return FS_NOT_EMPTY;
    detach(node);
    destroy(node);
    return FS_OK;
}

/* Works out where `to` points: into an existing folder, or a new name. */
static int destination(struct fs_node *cwd, const char *to, const char *source_name,
                       struct fs_node **parent, char *name)
{
    struct fs_node *target = fs_lookup(cwd, to);
    if (target && target->is_dir) {
        *parent = target;
        strlcopy(name, source_name, FS_NAME_MAX);
        return find_child(target, name) ? FS_EXISTS : FS_OK;
    }
    if (target)
        return FS_EXISTS;
    return resolve_parent(cwd, to, parent, name);
}

int fs_move(struct fs_node *cwd, const char *from, const char *to)
{
    struct fs_node *node = fs_lookup(cwd, from);
    if (!node)
        return FS_NOT_FOUND;
    if (node == &root)
        return FS_BUSY;
    struct fs_node *parent;
    char name[FS_NAME_MAX];
    int result = destination(cwd, to, node->name, &parent, name);
    if (result != FS_OK)
        return result;
    if (node->is_dir && is_ancestor(node, parent))
        return FS_INTO_ITSELF;
    detach(node);
    strlcopy(node->name, name, sizeof node->name);
    attach(parent, node);
    return FS_OK;
}

int fs_copy(struct fs_node *cwd, const char *from, const char *to)
{
    struct fs_node *source = fs_lookup(cwd, from);
    if (!source)
        return FS_NOT_FOUND;
    if (source->is_dir)
        return FS_IS_DIR;
    struct fs_node *parent;
    char name[FS_NAME_MAX];
    int result = destination(cwd, to, source->name, &parent, name);
    if (result != FS_OK)
        return result;
    struct fs_node *copy = kzalloc(sizeof *copy);
    if (!copy)
        return FS_NO_MEMORY;
    strlcopy(copy->name, name, sizeof copy->name);
    if (fs_write(copy, source->data, source->size, 0) != FS_OK) {
        kfree(copy);
        return FS_NO_MEMORY;
    }
    attach(parent, copy);
    return FS_OK;
}

int fs_write(struct fs_node *file, const char *data, uint32_t length, int append)
{
    if (file->is_dir)
        return FS_IS_DIR;
    uint32_t start = append ? file->size : 0;
    uint32_t needed = start + length;
    if (needed > file->capacity) {
        uint32_t capacity = file->capacity ? file->capacity : 64;
        while (capacity < needed)
            capacity *= 2;
        char *grown = kmalloc(capacity);
        if (!grown)
            return FS_NO_MEMORY;
        if (start)
            memcpy(grown, file->data, start);
        kfree(file->data);
        file->data = grown;
        file->capacity = capacity;
    }
    if (length)
        memcpy(file->data + start, data, length);
    file->size = needed;
    return FS_OK;
}

void fs_path(const struct fs_node *node, char *out, size_t size)
{
    if (!size)
        return;
    if (node == &root || !node->parent) {
        strlcopy(out, "/", size);
        return;
    }
    /* Build from the end of a scratch buffer back towards its start. */
    char scratch[FS_PATH_MAX];
    size_t at = sizeof scratch - 1;
    scratch[at] = 0;
    for (; node && node->parent; node = node->parent) {
        size_t length = strlen(node->name);
        if (length + 1 > at)
            break;
        at -= length;
        memcpy(scratch + at, node->name, length);
        scratch[--at] = '/';
    }
    strlcopy(out, scratch + at, size);
}

void fs_usage(const struct fs_node *node, uint32_t *files, uint32_t *dirs, uint32_t *bytes)
{
    if (node->is_dir) {
        ++*dirs;
        for (const struct fs_node *c = node->children; c; c = c->next)
            fs_usage(c, files, dirs, bytes);
    } else {
        ++*files;
        *bytes += node->size;
    }
}

static void add_file(const char *path, const char *text)
{
    struct fs_node *file;
    if (fs_create(0, path, 0, &file) == FS_OK)
        fs_write(file, text, (uint32_t)strlen(text), 0);
}

void fs_init(void)
{
    root.is_dir = 1;
    fs_create(0, "/home", 1, 0);
    fs_create(0, "/etc", 1, 0);
    fs_create(0, "/tmp", 1, 0);
    add_file("/etc/motd",
             "Welcome to Yiadom OS. Files live in memory and vanish on reboot.\n");
    add_file("/etc/version", "Yiadom OS 0.3\n");
    add_file("/home/readme.txt",
             "Try these:\n"
             "  ls /            list the top folder\n"
             "  echo hi > a.txt  save output to a file\n"
             "  cat a.txt        show a file\n"
             "  calc (2+3)*7     do some arithmetic\n"
             "  date             read the real-time clock\n"
             "Up and Down recall commands. Tab completes names.\n");
}
