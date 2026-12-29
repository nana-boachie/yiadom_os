/* A tiny AI that learns as you use the OS.

   It is a character model: it counts which character tends to come after the
   last 1, 2, 3, 5 and 8 characters, and predicts from the longest of those it
   has seen before. The counts live in one fixed table of 8192 slots (64 KiB).
   Contexts are found by a hash, and when a slot is wanted for something new,
   the least-used of two candidates gives way, so the model keeps what it sees
   often and forgets what it saw once.

   One model, two uses, kept apart by a tag mixed into every hash:
   - commands: it learns every command you run, then guesses the rest of the
     line you are typing (or the next command) for the shell to show in grey;
   - text: programs teach it from files and web pages (the `ai` program), and
     it writes text in the same style, picking characters at random in
     proportion to how often it saw them.

   What it learns is saved to /etc/ai.model, so it keeps learning across
   boots. */
#include "ai.h"
#include "fs.h"
#include "io.h"
#include "kstring.h"
#include "timer.h"

enum { SLOTS = 8192, LONGEST = 8, CONTEXT = LONGEST * 2 + 128 };
enum { COMMANDS = 0x3C, TEXT = 0xC3 };
#define MAGIC 0x31494159u /* "YAI1" */

static const char path[] = "/etc/ai.model";
static const uint8_t orders[] = { 8, 5, 3, 2, 1 };
enum { ORDERS = sizeof orders };

/* One context: up to three characters seen after it, with how often. */
struct slot {
    uint16_t check; /* more bits of the hash, to tell contexts apart; 0 = empty */
    uint8_t chars[3], counts[3];
};

/* All zero, so it takes no room in the kernel file; ai_load sets magic. */
static struct {
    uint32_t magic, text_chars, commands;
    uint8_t tail[LONGEST]; /* the end of the last command, to guess the next */
    struct slot table[SLOTS];
} model;

static uint32_t unsaved, saved_at;

static uint32_t total(const struct slot *s)
{
    return (uint32_t)s->counts[0] + s->counts[1] + s->counts[2];
}

static void slot_add(struct slot *s, uint8_t c)
{
    int weakest = 0;
    for (int i = 0; i < 3; i++) {
        if (s->chars[i] == c && s->counts[i]) {
            if (s->counts[i] == 255) {
                for (int k = 0; k < 3; k++)
                    s->counts[k] /= 2; /* keep the proportions, make room to count on */
            }
            s->counts[i]++;
            return;
        }
        if (s->counts[i] < s->counts[weakest])
            weakest = i;
    }
    if (s->counts[weakest] <= 1) {
        s->chars[weakest] = c;
        s->counts[weakest] = 1;
    } else {
        s->counts[weakest]--; /* a newcomer wears the weakest down first */
    }
}

static struct slot *find(uint32_t domain, const uint8_t *context, uint32_t length, int create)
{
    uint32_t h = 0x811C9DC5u ^ domain * 0x01000193u ^ length << 24;
    for (uint32_t i = 0; i < length; i++)
        h = (h ^ context[i]) * 0x01000193u;
    h ^= h >> 15;
    uint16_t check = (uint16_t)(h >> 16 | 1);
    struct slot *a = &model.table[h % SLOTS], *b = &model.table[h % SLOTS ^ 1];
    if (a->check == check)
        return a;
    if (b->check == check)
        return b;
    if (!create)
        return 0;
    if (total(b) < total(a)) /* the emptier of the two gives way */
        a = b;
    memset(a, 0, sizeof *a);
    a->check = check;
    return a;
}

/* `c` came after the `length` characters before `end`. */
static void learn(uint32_t domain, const uint8_t *end, uint32_t length, uint8_t c)
{
    for (int i = 0; i < ORDERS; i++) {
        if (length >= orders[i])
            slot_add(find(domain, end - orders[i], orders[i], 1), c);
    }
}

/* What follows, from the longest context seen before; 0 if none was. */
static const struct slot *predict(uint32_t domain, const uint8_t *end, uint32_t length, uint32_t *order)
{
    for (int i = 0; i < ORDERS; i++) {
        const struct slot *s = length >= orders[i] ? find(domain, end - orders[i], orders[i], 0) : 0;
        if (s && total(s)) {
            *order = orders[i];
            return s;
        }
    }
    return 0;
}

/* The end of the last command, without the zeros in front of a short one. */
static uint32_t start_context(uint8_t *context)
{
    uint32_t n = 0;
    for (int i = 0; i < LONGEST; i++) {
        if (model.tail[i])
            context[n++] = model.tail[i];
    }
    return n;
}

/* ---- for the shell --------------------------------------------------------- */

void ai_learn_command(const char *line)
{
    uint32_t length = (uint32_t)strlen(line);
    if (!length || length > 120)
        return;
    uint8_t context[CONTEXT];
    uint32_t flags = irq_save(), n = start_context(context);
    for (uint32_t i = 0; i <= length; i++) {
        uint8_t c = i < length ? (uint8_t)line[i] : '\n';
        learn(COMMANDS, context + n, n, c);
        context[n++] = c;
    }
    uint32_t keep = n < LONGEST ? n : LONGEST;
    memset(model.tail, 0, LONGEST);
    memcpy(model.tail + LONGEST - keep, context + n - keep, keep);
    model.commands++;
    irq_restore(flags);
    unsaved++;
}

uint32_t ai_suggest(const char *typed, uint32_t length, char *out, uint32_t capacity)
{
    uint8_t context[CONTEXT];
    uint32_t flags = irq_save(), n = start_context(context), made = 0, result = 0, order = 0;
    if (length > LONGEST) {
        typed += length - LONGEST;
        length = LONGEST;
    }
    memcpy(context + n, typed, length);
    n += length;
    while (made + 1 < capacity && n < CONTEXT) {
        const struct slot *s = predict(COMMANDS, context + n, n, &order);
        if (!s)
            break;
        int best = 0;
        for (int i = 1; i < 3; i++) {
            if (s->counts[i] >= s->counts[best])
                best = i;
        }
        /* only when it has seen this at least twice and mostly this way;
           otherwise it isn't sure enough to show anything */
        if (s->counts[best] < 2 || s->counts[best] * 100u / total(s) < 60 || order < 2)
            break;
        if (s->chars[best] == '\n') {
            out[made] = '\0';
            result = made;
            break;
        }
        out[made++] = (char)s->chars[best];
        context[n++] = s->chars[best];
    }
    irq_restore(flags);
    return result;
}

/* ---- for programs (the `ai` program) ---------------------------------------- */

/* Text arrives in pieces, so the context carries on from one to the next. */
void ai_learn_text(const char *text, uint32_t length)
{
    static uint8_t context[LONGEST];
    for (uint32_t i = 0; i < length; i++) {
        uint8_t c = (uint8_t)text[i], last = context[LONGEST - 1];
        if (c == '\t')
            c = ' ';
        if ((c < 32 && c != '\n') || ((c == ' ' || c == '\n') && c == last))
            continue; /* runs of spaces and blank lines teach nothing */
        uint32_t flags = irq_save();
        learn(TEXT, context + LONGEST, LONGEST, c);
        memmove(context, context + 1, LONGEST - 1);
        context[LONGEST - 1] = c;
        model.text_chars++;
        irq_restore(flags);
    }
    unsaved++;
}

/* The next character after the text so far, or 0 when it knows nothing. */
static uint8_t say_next(const uint8_t *end, uint32_t length)
{
    static uint32_t random;
    uint32_t order, weights[3], sum = 0;
    const struct slot *s = length ? predict(TEXT, end, length, &order)
                                  : predict(TEXT, (const uint8_t *)" " + 1, 1, &order);
    if (!s)
        return 0;
    if (!random)
        random = timer_milliseconds() | 1;
    random ^= random << 13;
    random ^= random >> 17;
    random ^= random << 5;
    /* pick in proportion to count squared: a bit bolder than plain counts
       would be, but still surprising sometimes */
    for (int i = 0; i < 3; i++)
        sum += weights[i] = (uint32_t)s->counts[i] * s->counts[i];
    uint32_t pick = random % sum;
    int i = 0;
    while (pick >= weights[i])
        pick -= weights[i++];
    return s->chars[i];
}

/* Continues the NUL-terminated start in `buffer`; the length of it all. */
uint32_t ai_say(char *buffer, uint32_t capacity)
{
    uint32_t n = 0;
    while (n < capacity && buffer[n])
        n++;
    if (n >= capacity)
        return 0;
    uint32_t limit = n + 400 < capacity - 1 ? n + 400 : capacity - 1;
    while (n < limit) {
        uint32_t flags = irq_save();
        uint8_t c = say_next((const uint8_t *)buffer + n, n);
        irq_restore(flags);
        if (!c)
            break;
        buffer[n++] = (char)c;
        if (n + 100 > limit && (c == '.' || c == '!' || c == '?'))
            break; /* end on a sentence when there is enough */
    }
    buffer[n] = '\0';
    return n;
}

void ai_stats(struct ai_stats *out)
{
    out->text_chars = model.text_chars;
    out->commands = model.commands;
    out->slots = SLOTS;
    out->used = 0;
    for (int i = 0; i < SLOTS; i++)
        out->used += model.table[i].check != 0;
}

static void clear(void)
{
    uint32_t flags = irq_save();
    memset(&model, 0, sizeof model);
    model.magic = MAGIC;
    irq_restore(flags);
}

void ai_forget(void)
{
    clear();
    unsaved = 1;
    ai_save(1);
}

/* ---- keeping it on disk ----------------------------------------------------- */

/* Saves to /etc/ai.model if it learned something since: at once if `force`,
   else after 10 changes or 30 s (it is 64 KiB to write). */
void ai_save(int force)
{
    uint32_t now = timer_milliseconds();
    if (!unsaved || (!force && unsaved < 10 && now - saved_at < 30000))
        return;
    unsaved = 0;
    saved_at = now;
    struct fs_node *file = fs_lookup(fs_root(), path);
    if (!file) {
        fs_create(fs_root(), "/etc", 1, &file);
        file = 0;
        fs_create(fs_root(), path, 0, &file);
    }
    if (file)
        fs_write(file, (const char *)&model, sizeof model, 0);
}

/* At boot, once the files are loaded: what it learned before. */
void ai_load(void)
{
    const struct fs_node *file = fs_lookup(fs_root(), path);
    if (!file || fs_read_at(file, 0, (char *)&model, sizeof model) != sizeof model || model.magic != MAGIC)
        clear();
}
