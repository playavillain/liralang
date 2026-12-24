/* Shared by the library files (lib.c, lib_buffer.c, lib_ffi.c). */
#ifndef LIRA_LIB_INTERNAL_H
#define LIRA_LIB_INTERNAL_H

#include "interp_internal.h"

/* Creates the global table `name` holding `functions`; NULL on failure. */
LiraTable *lira_lib_open(LiraInterpreter *interp, const char *name,
                         const LiraNative *functions);
int lira_lib_set(LiraInterpreter *interp, LiraTable *table, const char *name,
                 LiraValue value);
/* "bad argument #i+1 to 'fn' (what expected, got ...)"; returns -1. */
int lira_bad_arg(LiraInterpreter *interp, const char *fn, int i,
                 const char *what, int argc, const LiraValue *args);
/* Stores a new GC string in *slot; returns 0 after reporting the error. */
int lira_new_string(LiraInterpreter *interp, LiraValue *slot, const char *data,
                    size_t length);

int lira_open_buffer(LiraInterpreter *interp);
int lira_open_ffi(LiraInterpreter *interp);

#endif
