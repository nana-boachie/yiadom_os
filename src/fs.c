#include "fs.h"
#include "heap.h"
#include "io.h"
#include "kstring.h"

static struct fs_node root;
static volatile uint32_t changes; /* bumped by every successful change */

static const char *const messages[] = {
    "ok", "no such file or folder", "already exists", "not a folder",
    "is a folder", "folder is not empty", "invalid name", "out of memory",
    "in use as the current folder", "cannot move a folder into itself",
    "open in a program", "too many open files",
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

static int write_unlocked(struct fs_node *file, const char *data, uint32_t length, int append);

static int create_unlocked(struct fs_node *cwd, const char *path, int is_dir, struct fs_node **created)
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

/* Each shell keeps its current folder: it and its ancestors stay. */
void fs_keep(struct fs_node *old_dir, struct fs_node *new_dir)
{
    uint32_t flags = irq_save();
    if (old_dir)
        --old_dir->keeps;
    if (new_dir)
        ++new_dir->keeps;
    irq_restore(flags);
}

static int has_kept(const struct fs_node *node)
{
    if (node->keeps)
        return 1;
    for (const struct fs_node *c = node->children; c; c = c->next)
        if (has_kept(c))
            return 1;
    return 0;
}

/* The current folders and their ancestors must not disappear. */
static int in_use(const struct fs_node *node, const struct fs_node *cwd)
{
    return node == &root || (cwd && is_ancestor(node, cwd)) || has_kept(node);
}

static int has_open(const struct fs_node *node)
{
    if (node->opens)
        return 1;
    for (const struct fs_node *c = node->children; c; c = c->next)
        if (has_open(c))
            return 1;
    return 0;
}

static int remove_unlocked(struct fs_node *cwd, const char *path, int recursive)
{
    struct fs_node *node = fs_lookup(cwd, path);
    if (!node)
        return FS_NOT_FOUND;
    if (in_use(node, cwd))
        return FS_BUSY;
    if (node->is_dir && node->children && !recursive)
        return FS_NOT_EMPTY;
    if (has_open(node))
        return FS_OPEN;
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

static int move_unlocked(struct fs_node *cwd, const char *from, const char *to)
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

static int copy_unlocked(struct fs_node *cwd, const char *from, const char *to)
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
    if (write_unlocked(copy, source->data, source->size, 0) != FS_OK) {
        kfree(copy);
        return FS_NO_MEMORY;
    }
    attach(parent, copy);
    return FS_OK;
}

/* Writes at `at`. With `truncate` the file ends after the new data;
   otherwise it keeps anything beyond it. A gap fills with zeros. */
static int write_at_unlocked(struct fs_node *file, uint32_t at, const char *data, uint32_t length,
                             int truncate)
{
    if (file->is_dir)
        return FS_IS_DIR;
    uint32_t end = at + length;
    if (end < at || end > 0x10000000)
        return FS_NO_MEMORY;
    uint32_t keep = truncate && at < file->size ? at : file->size;
    if (end > file->capacity) {
        uint32_t capacity = file->capacity ? file->capacity : 64;
        while (capacity < end)
            capacity *= 2;
        char *grown = kmalloc(capacity);
        if (!grown)
            return FS_NO_MEMORY;
        if (keep)
            memcpy(grown, file->data, keep);
        kfree(file->data);
        file->data = grown;
        file->capacity = capacity;
    }
    if (at > keep)
        memset(file->data + keep, 0, at - keep);
    if (length)
        memcpy(file->data + at, data, length);
    if (truncate || end > file->size)
        file->size = end;
    return FS_OK;
}

static int write_unlocked(struct fs_node *file, const char *data, uint32_t length, int append)
{
    return write_at_unlocked(file, append ? file->size : 0, data, length, !append);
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

/* ---- locking wrappers ------------------------------------------------- */
/* Every change runs with interrupts off, so the autosave task never sees a
   half-updated tree. The operations are short and touch memory only. */

int fs_create(struct fs_node *cwd, const char *path, int is_dir, struct fs_node **created)
{
    uint32_t flags = irq_save();
    int result = create_unlocked(cwd, path, is_dir, created);
    if (result == FS_OK)
        ++changes;
    irq_restore(flags);
    return result;
}

int fs_remove(struct fs_node *cwd, const char *path, int recursive)
{
    uint32_t flags = irq_save();
    int result = remove_unlocked(cwd, path, recursive);
    if (result == FS_OK)
        ++changes;
    irq_restore(flags);
    return result;
}

int fs_move(struct fs_node *cwd, const char *from, const char *to)
{
    uint32_t flags = irq_save();
    int result = move_unlocked(cwd, from, to);
    if (result == FS_OK)
        ++changes;
    irq_restore(flags);
    return result;
}

int fs_copy(struct fs_node *cwd, const char *from, const char *to)
{
    uint32_t flags = irq_save();
    int result = copy_unlocked(cwd, from, to);
    if (result == FS_OK)
        ++changes;
    irq_restore(flags);
    return result;
}

int fs_write(struct fs_node *file, const char *data, uint32_t length, int append)
{
    uint32_t flags = irq_save();
    int result = write_unlocked(file, data, length, append);
    if (result == FS_OK)
        ++changes;
    irq_restore(flags);
    return result;
}

int fs_write_at(struct fs_node *file, uint32_t at, const char *data, uint32_t length)
{
    uint32_t flags = irq_save();
    int result = write_at_unlocked(file, at, data, length, 0);
    if (result == FS_OK)
        ++changes;
    irq_restore(flags);
    return result;
}

uint32_t fs_read_at(const struct fs_node *file, uint32_t at, char *out, uint32_t length)
{
    uint32_t flags = irq_save();
    uint32_t n = at < file->size ? file->size - at : 0;
    if (n > length)
        n = length;
    memcpy(out, file->data + at, n);
    irq_restore(flags);
    return n;
}

uint32_t fs_change_count(void)
{
    return changes;
}

/* ---- saving and loading ----------------------------------------------- */
/* Format: a sequence of records. 'F' name-length name size(4 bytes) data
   for a file; 'D' name-length name, then its children, then 'E' for a
   folder. The root's children are written, then a final 'E'. */

struct writer {
    char *data;
    uint32_t length, capacity;
    int failed;
};

static void put_bytes(struct writer *w, const void *bytes, uint32_t n)
{
    if (w->failed)
        return;
    if (w->length + n > w->capacity) {
        uint32_t capacity = w->capacity ? w->capacity : 4096;
        while (capacity < w->length + n)
            capacity *= 2;
        char *grown = kmalloc(capacity);
        if (!grown) {
            w->failed = 1;
            return;
        }
        if (w->length)
            memcpy(grown, w->data, w->length);
        kfree(w->data);
        w->data = grown;
        w->capacity = capacity;
    }
    memcpy(w->data + w->length, bytes, n);
    w->length += n;
}

static void put_byte(struct writer *w, uint8_t value)
{
    put_bytes(w, &value, 1);
}

static void put_children(struct writer *w, const struct fs_node *dir)
{
    for (const struct fs_node *c = dir->children; c; c = c->next) {
        uint8_t name_length = (uint8_t)strlen(c->name);
        put_byte(w, c->is_dir ? 'D' : 'F');
        put_byte(w, name_length);
        put_bytes(w, c->name, name_length);
        if (c->is_dir) {
            put_children(w, c);
        } else {
            uint8_t size[4] = {(uint8_t)c->size, (uint8_t)(c->size >> 8),
                               (uint8_t)(c->size >> 16), (uint8_t)(c->size >> 24)};
            put_bytes(w, size, 4);
            put_bytes(w, c->data, c->size);
        }
    }
    put_byte(w, 'E');
}

int fs_serialize(char **data, uint32_t *length, uint32_t *change_count)
{
    struct writer w;
    w.data = 0;
    w.length = w.capacity = 0;
    w.failed = 0;
    uint32_t flags = irq_save();
    *change_count = changes;
    put_children(&w, &root);
    irq_restore(flags);
    if (w.failed) {
        kfree(w.data);
        return FS_NO_MEMORY;
    }
    *data = w.data;
    *length = w.length;
    return FS_OK;
}

struct reader {
    const uint8_t *at;
    uint32_t left;
};

static int take(struct reader *r, void *out, uint32_t n)
{
    if (n > r->left)
        return 0;
    memcpy(out, r->at, n);
    r->at += n;
    r->left -= n;
    return 1;
}

static int read_children(struct reader *r, struct fs_node *dir, int depth)
{
    if (depth > 64)
        return 0;
    for (;;) {
        uint8_t kind, name_length;
        if (!take(r, &kind, 1))
            return 0;
        if (kind == 'E')
            return 1;
        if ((kind != 'D' && kind != 'F') || !take(r, &name_length, 1) ||
            name_length >= FS_NAME_MAX)
            return 0;
        char name[FS_NAME_MAX];
        if (!take(r, name, name_length))
            return 0;
        name[name_length] = 0;
        if (!valid_name(name) || find_child(dir, name))
            return 0;

        struct fs_node *node = kzalloc(sizeof *node);
        if (!node)
            return 0;
        strlcopy(node->name, name, sizeof node->name);
        node->is_dir = kind == 'D';
        attach(dir, node);
        if (node->is_dir) {
            if (!read_children(r, node, depth + 1))
                return 0;
        } else {
            uint8_t size_bytes[4];
            if (!take(r, size_bytes, 4))
                return 0;
            uint32_t size = (uint32_t)size_bytes[0] | ((uint32_t)size_bytes[1] << 8) |
                            ((uint32_t)size_bytes[2] << 16) | ((uint32_t)size_bytes[3] << 24);
            if (size > r->left || write_unlocked(node, (const char *)r->at, size, 0) != FS_OK)
                return 0;
            r->at += size;
            r->left -= size;
        }
    }
}

int fs_deserialize(const char *data, uint32_t length)
{
    static struct fs_node staging;
    memset(&staging, 0, sizeof staging);
    staging.is_dir = 1;
    struct reader r;
    r.at = (const uint8_t *)data;
    r.left = length;
    int ok = read_children(&r, &staging, 0);

    uint32_t flags = irq_save();
    if (ok) {
        while (root.children) { /* replace the current tree */
            struct fs_node *child = root.children;
            root.children = child->next;
            destroy(child);
        }
        root.children = staging.children;
        for (struct fs_node *c = root.children; c; c = c->next)
            c->parent = &root;
    } else {
        while (staging.children) {
            struct fs_node *child = staging.children;
            staging.children = child->next;
            destroy(child);
        }
    }
    irq_restore(flags);
    return ok;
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
    add_file("/etc/motd", "Welcome to Yiadom OS. Your files are saved to disk.\n");
    add_file("/etc/version", "Yiadom OS 0.3\n");
    add_file("/etc/startup",
             "# Yiadom OS runs these commands at every boot (like: sh /etc/startup).\n"
             "# Edit with: vi /etc/startup. For example:\n"
             "# set name friend\n"
             "# echo Hello, $name!\n");
    add_file("/home/readme.txt",
             "Try these:\n"
             "  ls /            list the top folder\n"
             "  echo hi > a.txt  save output to a file\n"
             "  cat a.txt        show a file\n"
             "  calc (2+3)*7     do some arithmetic\n"
             "  date             read the real-time clock\n"
             "Up and Down recall commands. Tab completes names.\n");
}
