#ifndef LIRA_JIT_H
#define LIRA_JIT_H

#include <stddef.h>

#include "bytecode.h"
#include "object.h"

/* Template JIT for x86_64. Native code works on exactly the same stack slots
 * as the VM (every operand sits at a depth known at compile time), so it can
 * be entered at any instruction and can hand back to the interpreter at any
 * instruction. Calls, returns, allocations and errors stay in the VM. */

/* A prototype is compiled after this many calls plus loop iterations. */
#ifndef LIRA_JIT_THRESHOLD
#define LIRA_JIT_THRESHOLD 100u
#endif

typedef struct LiraJit {
    unsigned char *memory;
    size_t size;
    size_t *entry; /* code offset per instruction, 0 = not enterable */
    size_t count;
} LiraJit;

/* 1 when this build can generate native code. */
int lira_jit_available(void);
/* Returns NULL when the prototype cannot be compiled; the VM then simply
 * keeps interpreting it. */
LiraJit *lira_jit_compile(const LiraProto *proto);
/* 1 when native code can be entered at instruction `at`. */
LIRA_INLINE int lira_jit_can_enter(const LiraJit *jit, size_t at) {
    return jit->entry[at] != 0;
}
/* Runs from `at` and returns the index of the instruction the interpreter
 * must execute next. */
size_t lira_jit_run(const LiraJit *jit, LiraInterpreter *vm,
                    LiraClosure *closure, LiraValue *slots, size_t at);
void lira_jit_free(LiraJit *jit);

#endif
