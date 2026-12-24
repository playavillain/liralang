#ifndef LIRA_INTERP_H
#define LIRA_INTERP_H

#include <stddef.h>
#include <stdio.h>

#include "arena.h"
#include "ast.h"
#include "error.h"
#include "value.h"

typedef enum {
    LIRA_EXEC_VM,   /* compile to bytecode and run (default) */
    LIRA_EXEC_TREE  /* walk the AST; kept for comparison */
} LiraExecMode;

/* Creates an interpreter with the built-in print() function. `out` defaults to
 * stdout when NULL. Returns NULL on allocation failure. */
LiraInterpreter *lira_interp_new(LiraArena *arena, FILE *out);
void lira_interp_free(LiraInterpreter *interp);
/* Choose before the first run: functions cannot cross between modes. */
void lira_interp_set_mode(LiraInterpreter *interp, LiraExecMode mode);
/* JIT control (VM mode only). On by default where supported. `threshold` is
 * the number of calls plus loop iterations before a function is compiled. */
void lira_interp_set_jit(LiraInterpreter *interp, int enabled,
                         unsigned threshold);
/* Tells require() which directory to search first: that of `path`. */
void lira_interp_set_script(LiraInterpreter *interp, const char *path);
/* Number of functions/chunks compiled to native code so far. */
size_t lira_interp_jit_compiled(const LiraInterpreter *interp);

/* Validates and executes a top-level chunk. Returns 1 on success and 0 on a
 * semantic/runtime error (fills *error). Globals persist between runs. */
int lira_interp_run(LiraInterpreter *interp, const LiraBlock *chunk,
                    LiraError *error);

/* Garbage collector helpers (also used by tests). */
void lira_interp_collect_garbage(LiraInterpreter *interp);
size_t lira_interp_live_objects(const LiraInterpreter *interp);
size_t lira_interp_gc_bytes(const LiraInterpreter *interp);

#endif
