/* State and operations shared by the tree-walker, compiler and VM. */
#ifndef LIRA_INTERP_INTERNAL_H
#define LIRA_INTERP_INTERNAL_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "bytecode.h"
#include "gc.h"
#include "interp.h"
#include "object.h"

#define LIRA_MAX_CALL_DEPTH 256     /* tree-walker (recurses in C) */
#define LIRA_VM_MAX_DEPTH 8000      /* VM frames live on the heap */
#define LIRA_STACK_SIZE 200000u     /* values; never moves or grows */
#define LIRA_STACK_MARGIN 64u
#define LIRA_MAX_NATIVE_DEPTH 150   /* builtin -> Lira -> builtin ... */

typedef struct {
    LiraProto *proto;
    LiraClosure *closure; /* NULL for the chunk itself */
    const LiraInstr *ip;
    size_t base;          /* stack index of slot 0 */
    size_t ret;           /* stack index of the callee; results go here */
    int want;             /* results expected, -1 = all */
    int nvarargs;         /* extra arguments stored just below base */
} LiraFrame;

typedef struct LiraRoot {
    LiraGC *object;
    struct LiraRoot *prev;
} LiraRoot;

typedef struct LiraName {
    struct LiraName *next;
    char text[];
} LiraName;

/* A module being loaded; lives on the C stack of require(). */
typedef struct LiraLoading {
    const char *name;
    struct LiraLoading *prev;
} LiraLoading;

struct LiraInterpreter {
    LiraArena *arena;
    FILE *out;
    LiraError *error;
    LiraGCState gc;
    LiraEnv *globals;
    LiraRoot *roots;
    LiraValue return_value;
    int call_depth;
    int c_depth;
    LiraExecMode mode;
    /* VM state */
    LiraValue *stack;
    LiraFrame *frames;
    int nframes;
    int native_depth;
    LiraValue err_value;     /* value passed to error() */
    int has_err_value;
    LiraTable *string_lib;   /* methods of string values */
    LiraTable *buffer_lib;   /* methods of buffers */
    LiraTable *library_lib;  /* methods of loaded libraries */
    uint64_t random_state;
    char *script_dir;        /* with trailing separator, or NULL */
    LiraTable *loaded;       /* package.loaded */
    struct LiraLoading *loading; /* require() calls in progress */
    size_t sp;               /* live values, scanned by the GC */
    LiraUpvalue *open;       /* open upvalues, highest slot first */
    LiraProto *protos;       /* compiled chunks, alive as long as interp */
    LiraName *names;         /* global names created by the compiler */
    int jit_enabled;
    unsigned jit_threshold;
    size_t jit_compiled;
};

/* Lua's %: same results as fmod plus sign fix-up, with a much faster path for
 * the common case of two integers. */
static inline double lira_mod(double a, double b) {
    double r;
    if (a > -9e15 && a < 9e15 && b > -9e15 && b < 9e15 && b != 0.0) {
        int64_t x = (int64_t)a;
        int64_t y = (int64_t)b;
        if ((double)x == a && (double)y == b) {
            int64_t m = x % y;
            if (m == 0) {
                return copysign(0.0, a); /* fmod keeps the sign of a */
            }
            if ((m < 0) != (y < 0)) {
                m += y;
            }
            return (double)m;
        }
    }
    r = fmod(a, b);
    if (r != 0.0 && ((r < 0.0) != (b < 0.0))) {
        r += b;
    }
    return r;
}

/* The table consulted when `v` is indexed, or NULL. */
LIRA_INLINE const LiraTable *lira_indexable(const LiraInterpreter *vm,
                                            LiraValue v) {
    if (v.type == LIRA_VAL_TABLE) {
        return v.as.table;
    }
    if (v.type == LIRA_VAL_LIBRARY) {
        return vm->library_lib;
    }
    if (v.type == LIRA_VAL_BUFFER) {
        return vm->buffer_lib;
    }
    return v.type == LIRA_VAL_STRING ? vm->string_lib : NULL;
}

void lira_interp_error_at(LiraInterpreter *interp, LiraLoc loc,
                          const char *fmt, ...);
/* Each returns 1 on success and reports the error otherwise. Operands must be
 * GC-rooted by the caller. */
int lira_op_compare(LiraInterpreter *interp, LiraBinaryOp op, LiraValue left,
                    LiraValue right, LiraLoc loc, LiraValue *out);
int lira_op_concat(LiraInterpreter *interp, LiraValue left, LiraValue right,
                   LiraLoc loc, LiraValue *out);

/* Calls stack[func] with the nargs values above it. Returns the number of
 * results, stored from stack[func] on, or -1. `want` -1 keeps them all. */
int lira_vm_call(LiraInterpreter *interp, size_t func, int nargs, int want);
void lira_vm_close_upvalues(LiraInterpreter *interp, size_t from);
/* Reports an error from a builtin; the VM adds the source position. */
int lira_throw(LiraInterpreter *interp, const char *fmt, ...);
int lira_open_libs(LiraInterpreter *interp);
/* Replaces the table in slot[0] by pairs(table): three slots. */
int lira_lib_pairs(LiraInterpreter *interp, LiraValue *slot);
/* Walks a table: *cursor starts at 0. Returns 0 at the end. */
int lira_table_iterate(const LiraTable *table, size_t *cursor, LiraValue *key,
                       LiraValue *value);
/* Cursor that continues after `key`; returns 0 for an unknown key. */
int lira_table_cursor(const LiraTable *table, LiraValue key, size_t *cursor);

/* Records the source of the running function in the current error. */
void lira_vm_error_source(LiraInterpreter *interp);
/* Lexes, parses and compiles a module. `source` and `path` must live as long
 * as the interpreter. Returns NULL and fills *error. */
LiraProto *lira_interp_load_module(LiraInterpreter *interp, const char *source,
                                   const char *path, LiraError *error);

/* Calls a bound C function; same contract as a builtin (LiraNativeFn). */
int lira_ffi_call(LiraInterpreter *interp, const LiraCFunction *f, int argc,
                  LiraValue *args);

int lira_vm_run(LiraInterpreter *interp, LiraProto *proto,
                LiraError *error);

#endif
