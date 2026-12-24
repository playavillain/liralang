#include "arena.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIRA_ARENA_CHUNK 8192u
#define LIRA_ARENA_ALIGN \
    ((sizeof(long double) > sizeof(void *)) ? sizeof(long double) : sizeof(void *))

struct LiraArenaBlock {
    struct LiraArenaBlock *next;
    size_t used;
    size_t capacity;
    unsigned char *data;
};

static void arena_oom(void) {
    fprintf(stderr, "lira: out of memory\n");
    exit(1);
}

static size_t align_up(size_t value, size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

void lira_arena_init(LiraArena *arena) {
    arena->head = NULL;
}

static LiraArenaBlock *arena_new_block(LiraArena *arena, size_t min_capacity) {
    LiraArenaBlock *block =
        (LiraArenaBlock *)malloc(sizeof(LiraArenaBlock));
    if (!block) {
        arena_oom();
    }
    size_t capacity = LIRA_ARENA_CHUNK;
    if (capacity < min_capacity) {
        capacity = min_capacity;
    }
    block->data = (unsigned char *)malloc(capacity);
    if (!block->data) {
        arena_oom();
    }
    block->next = arena->head;
    block->used = 0;
    block->capacity = capacity;
    arena->head = block;
    return block;
}

void *lira_arena_alloc(LiraArena *arena, size_t size) {
    if (size == 0) {
        size = 1;
    }
    const size_t alignment = LIRA_ARENA_ALIGN;
    if (size > (size_t)-1 - alignment - sizeof(LiraArenaBlock)) {
        arena_oom();
    }
    size_t needed = align_up(size, alignment);
    LiraArenaBlock *block = arena->head;
    if (!block) {
        block = arena_new_block(arena, needed + alignment);
    }
    size_t aligned_used = align_up(block->used, alignment);
    if (aligned_used > block->capacity || needed > block->capacity - aligned_used) {
        block = arena_new_block(arena, needed + alignment);
        aligned_used = align_up(block->used, alignment);
    }
    void *ptr = block->data + aligned_used;
    block->used = aligned_used + needed;
    memset(ptr, 0, size);
    return ptr;
}

void *lira_arena_calloc(LiraArena *arena, size_t count, size_t size) {
    if (count != 0 && size > (size_t)-1 / count) {
        arena_oom();
    }
    return lira_arena_alloc(arena, count * size);
}

char *lira_arena_strndup(LiraArena *arena, const char *s, size_t len) {
    char *copy = (char *)lira_arena_alloc(arena, len + 1u);
    if (len > 0) {
        memcpy(copy, s, len);
    }
    copy[len] = '\0';
    return copy;
}

char *lira_arena_strdup(LiraArena *arena, const char *s) {
    return lira_arena_strndup(arena, s, strlen(s));
}

void lira_arena_free(LiraArena *arena) {
    LiraArenaBlock *block = arena->head;
    while (block) {
        LiraArenaBlock *next = block->next;
        free(block->data);
        free(block);
        block = next;
    }
    arena->head = NULL;
}
