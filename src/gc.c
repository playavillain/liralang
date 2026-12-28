#include "gc.h"

#include <stdlib.h>

#include "ffi.h"
#include "object.h"

#define LIRA_GC_MIN_THRESHOLD ((size_t)64u * 1024u)

void lira_gc_init(LiraGCState *gc, LiraGCMarkFn mark, void *mark_ctx) {
    gc->objects = NULL;
    gc->bytes = 0;
    gc->threshold = LIRA_GC_MIN_THRESHOLD;
    gc->object_count = 0;
    gc->collecting = 0;
    gc->mark = mark;
    gc->mark_ctx = mark_ctx;
    gc->gray = NULL;
    gc->gray_count = 0;
    gc->gray_capacity = 0;
    gc->strings = NULL;
    gc->string_buckets = 0;
    gc->string_count = 0;
}

static int gray_grow(LiraGCState *gc) {
    size_t new_capacity;
    LiraGC **grown;
    if (gc->gray_capacity == 0) {
        new_capacity = 64u;
    } else {
        if (gc->gray_capacity > ((size_t)-1) / 2u) {
            return 0;
        }
        new_capacity = gc->gray_capacity * 2u;
    }
    if (new_capacity > ((size_t)-1) / sizeof(LiraGC *)) {
        return 0;
    }
    grown = (LiraGC **)realloc(gc->gray, new_capacity * sizeof(LiraGC *));
    if (!grown) {
        return 0;
    }
    gc->gray = grown;
    gc->gray_capacity = new_capacity;
    return 1;
}

static void gc_mark_children(LiraGCState *gc, LiraGC *object) {
    switch ((LiraGCKind)object->kind) {
        case LIRA_GC_STRING:
        case LIRA_GC_BUFFER:
        case LIRA_GC_LIBRARY:
        case LIRA_GC_CFUNC:
            break;
        case LIRA_GC_TABLE: {
            LiraTable *table = (LiraTable *)object;
            size_t i;
            if (table->meta) {
                lira_gc_mark_object(gc, &table->meta->gc);
            }
            if (table->klass) {
                if (table->klass->constants) {
                    lira_gc_mark_object(gc, &table->klass->constants->gc);
                }
                lira_gc_mark_value(gc, table->klass->construct);
                lira_gc_mark_value(gc, table->klass->defaults);
            }
            for (i = 0; i < table->array_len; i++) {
                lira_gc_mark_value(gc, table->array[i]);
            }
            for (i = 0; i < table->entry_cap; i++) {
                if (table->entries[i].state == 1u) {
                    lira_gc_mark_value(gc, table->entries[i].key);
                    lira_gc_mark_value(gc, table->entries[i].value);
                }
            }
            break;
        }
        case LIRA_GC_CLOSURE: {
            LiraClosure *closure = (LiraClosure *)object;
            if (closure->env) {
                lira_gc_mark_object(gc, &closure->env->gc);
            }
            {
                size_t i;
                for (i = 0; i < closure->upvalue_count; i++) {
                    if (closure->upvalues[i]) {
                        lira_gc_mark_object(gc, &closure->upvalues[i]->gc);
                    }
                }
            }
            break;
        }
        case LIRA_GC_UPVALUE: {
            /* An open upvalue's value lives on the VM stack, a root. */
            LiraUpvalue *upvalue = (LiraUpvalue *)object;
            if (!upvalue->is_open) {
                lira_gc_mark_value(gc, upvalue->closed);
            }
            break;
        }
        case LIRA_GC_ENV: {
            LiraEnv *env = (LiraEnv *)object;
            size_t i;
            if (env->parent) {
                lira_gc_mark_object(gc, &env->parent->gc);
            }
            for (i = 0; i < env->count; i++) {
                lira_gc_mark_value(gc, env->bindings[i].value);
            }
            break;
        }
    }
}

void lira_gc_mark_object(LiraGCState *gc, LiraGC *object) {
    if (!object || object->marked) {
        return;
    }
    object->marked = 1;
    if (gc->gray_count < gc->gray_capacity || gray_grow(gc)) {
        gc->gray[gc->gray_count++] = object;
    } else {
        gc_mark_children(gc, object);
    }
}

void lira_gc_mark_value(LiraGCState *gc, LiraValue value) {
    switch (value.type) {
        case LIRA_VAL_STRING: /* no children to scan */
            value.as.string->gc.marked = 1;
            break;
        case LIRA_VAL_TABLE:
            if (value.as.table) {
                lira_gc_mark_object(gc, &value.as.table->gc);
            }
            break;
        case LIRA_VAL_CLOSURE:
            if (value.as.closure) {
                lira_gc_mark_object(gc, &value.as.closure->gc);
            }
            break;
        case LIRA_VAL_BUFFER:
            lira_gc_mark_object(gc, &value.as.buffer->gc);
            break;
        case LIRA_VAL_LIBRARY:
            lira_gc_mark_object(gc, &value.as.library->gc);
            break;
        case LIRA_VAL_CFUNC:
            lira_gc_mark_object(gc, &value.as.cfunc->gc);
            break;
        default:
            break;
    }
}

static void gc_drain_gray(LiraGCState *gc) {
    while (gc->gray_count > 0) {
        LiraGC *object = gc->gray[--gc->gray_count];
        gc_mark_children(gc, object);
    }
}

static void gc_destroy_object(LiraGC *object) {
    switch ((LiraGCKind)object->kind) {
        case LIRA_GC_STRING:
            break;
        case LIRA_GC_TABLE: {
            LiraTable *table = (LiraTable *)object;
            free(table->array);
            free(table->entries);
            free(table->klass);
            break;
        }
        case LIRA_GC_CLOSURE:
        case LIRA_GC_UPVALUE:
            break;
        case LIRA_GC_ENV:
            free(((LiraEnv *)object)->bindings);
            break;
        case LIRA_GC_BUFFER:
            free(((LiraBuffer *)object)->data);
            break;
        case LIRA_GC_LIBRARY:
            break;
        case LIRA_GC_CFUNC: {
            LiraCFunction *f = (LiraCFunction *)object;
            lira_exec_unmap(f->code, f->code_size);
            break;
        }
    }
    free(object);
}

/* Drops dead strings from the intern buckets before they are freed. */
static void gc_sweep_interned(LiraGCState *gc) {
    size_t i;
    for (i = 0; i < gc->string_buckets; i++) {
        LiraString **link = &gc->strings[i];
        while (*link) {
            LiraString *string = *link;
            if (string->gc.marked || string->gc.fixed) {
                link = &string->chain;
            } else {
                *link = string->chain;
                gc->string_count--;
            }
        }
    }
}

void lira_gc_collect(LiraGCState *gc) {
    LiraGC **link;
    if (!gc || gc->collecting) {
        return;
    }
    gc->collecting = 1;
    gc->gray_count = 0;
    if (gc->mark) {
        gc->mark(gc->mark_ctx);
    }
    gc_drain_gray(gc);
    gc_sweep_interned(gc);
    link = &gc->objects;
    while (*link) {
        LiraGC *object = *link;
        if (object->marked || object->fixed) {
            object->marked = 0;
            link = &object->next;
        } else {
            *link = object->next;
            gc->bytes -= object->size;
            if (gc->object_count > 0) {
                gc->object_count--;
            }
            gc_destroy_object(object);
        }
    }
    gc->collecting = 0;
    if (gc->bytes > ((size_t)-1) / 2u) {
        gc->threshold = (size_t)-1;
    } else {
        gc->threshold = gc->bytes * 2u;
    }
    if (gc->threshold < LIRA_GC_MIN_THRESHOLD) {
        gc->threshold = LIRA_GC_MIN_THRESHOLD;
    }
}

LiraGC *lira_gc_alloc(LiraGCState *gc, size_t size, LiraGCKind kind) {
    LiraGC *object;
    if (!gc || size < sizeof(LiraGC)) {
        return NULL;
    }
    if (!gc->collecting && gc->bytes >= gc->threshold) {
        lira_gc_collect(gc);
    }
    object = (LiraGC *)malloc(size);
    if (!object) {
        return NULL;
    }
    object->next = gc->objects;
    object->size = size;
    object->kind = (unsigned char)kind;
    object->marked = 0;
    object->fixed = 0;
    gc->objects = object;
    gc->bytes += size;
    gc->object_count++;
    return object;
}

void lira_gc_free_all(LiraGCState *gc) {
    LiraGC *object;
    if (!gc) {
        return;
    }
    object = gc->objects;
    while (object) {
        LiraGC *next = object->next;
        gc_destroy_object(object);
        object = next;
    }
    free(gc->gray);
    free(gc->strings);
    gc->strings = NULL;
    gc->string_buckets = 0;
    gc->string_count = 0;
    gc->objects = NULL;
    gc->gray = NULL;
    gc->gray_count = 0;
    gc->gray_capacity = 0;
    gc->bytes = 0;
    gc->object_count = 0;
}
