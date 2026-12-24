#ifndef LIRA_GC_H
#define LIRA_GC_H

#include <stddef.h>

#include "value.h"

typedef enum {
    LIRA_GC_STRING = 0,
    LIRA_GC_TABLE,
    LIRA_GC_CLOSURE,
    LIRA_GC_ENV,
    LIRA_GC_UPVALUE,
    LIRA_GC_BUFFER,
    LIRA_GC_LIBRARY,
    LIRA_GC_CFUNC
} LiraGCKind;

typedef struct LiraGC {
    struct LiraGC *next;
    size_t size;
    unsigned char kind;
    unsigned char marked;
} LiraGC;

typedef void (*LiraGCMarkFn)(void *ctx);

typedef struct LiraGCState {
    LiraGC *objects;
    size_t bytes;
    size_t threshold;
    size_t object_count;
    int collecting;
    LiraGCMarkFn mark;
    void *mark_ctx;
    LiraGC **gray;
    size_t gray_count;
    size_t gray_capacity;
} LiraGCState;

void lira_gc_init(LiraGCState *gc, LiraGCMarkFn mark, void *mark_ctx);
LiraGC *lira_gc_alloc(LiraGCState *gc, size_t size, LiraGCKind kind);
void lira_gc_mark_object(LiraGCState *gc, LiraGC *object);
void lira_gc_mark_value(LiraGCState *gc, LiraValue value);
void lira_gc_collect(LiraGCState *gc);
void lira_gc_free_all(LiraGCState *gc);

#endif
