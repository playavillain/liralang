#ifndef LIRA_ARENA_H
#define LIRA_ARENA_H

#include <stddef.h>

typedef struct LiraArenaBlock LiraArenaBlock;

typedef struct {
    LiraArenaBlock *head;
} LiraArena;

void lira_arena_init(LiraArena *arena);
void *lira_arena_alloc(LiraArena *arena, size_t size);
void *lira_arena_calloc(LiraArena *arena, size_t count, size_t size);
char *lira_arena_strndup(LiraArena *arena, const char *s, size_t len);
char *lira_arena_strdup(LiraArena *arena, const char *s);
void lira_arena_free(LiraArena *arena);

#endif
