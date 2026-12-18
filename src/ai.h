#ifndef YIADOM_AI_H
#define YIADOM_AI_H

#include <stdint.h>

/* The tiny AI (src/rust/ai.rs): a character model that learns your
   commands and text you give it, saved in /etc/ai.model. */

struct ai_stats {
    uint32_t text_chars, commands, used, slots;
};

void ai_load(void);                     /* at boot, after the files load */
void ai_save(int force);                /* now if force, else when it's due */
void ai_learn_command(const char *line);
/* The rest of the command being typed (or the next one, for an empty
   line) into out; its length, or 0 when not sure. */
uint32_t ai_suggest(const char *typed, uint32_t length, char *out, uint32_t capacity);
void ai_learn_text(const char *text, uint32_t length);
uint32_t ai_say(char *buffer, uint32_t capacity);
void ai_stats(struct ai_stats *out);
void ai_forget(void);

#endif
