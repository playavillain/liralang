/* Calling functions of native libraries. */
#ifndef LIRA_FFI_H
#define LIRA_FFI_H

#include <stddef.h>
#include <stdint.h>

#include "gc.h"

#define LIRA_FFI_MAX_ARGS 16

typedef enum {
    LIRA_FFI_VOID,
    LIRA_FFI_I32,
    LIRA_FFI_U32,
    LIRA_FFI_I64,
    LIRA_FFI_F32,
    LIRA_FFI_F64,
    LIRA_FFI_STR,  /* const char *, UTF-8 as stored by Lira */
    LIRA_FFI_PTR,
    LIRA_FFI_WSTR  /* const wchar_t * (UTF-16), arguments only */
} LiraFFIType;

/* A loaded .dll/.so. Libraries stay loaded until the process exits, so bound
 * functions and pointers into them never dangle. */
struct LiraLibrary {
    LiraGC gc;
    void *handle;
    char name[64];
};

/* A C function with a known signature and its generated call stub. */
struct LiraCFunction {
    LiraGC gc;
    unsigned char *code; /* see LiraTrampoline */
    size_t code_size;
    unsigned char ret;
    unsigned char nargs;
    unsigned char args[LIRA_FFI_MAX_ARGS];
    char name[48];
};

/* Loads args[0..nargs-1] where the platform ABI wants them (a float sits in
 * the low 32 bits of its word), calls the function and stores its raw result
 * register in *result. */
typedef void (*LiraTrampoline)(const uint64_t *args, uint64_t *result);

/* Implemented by the code generator in jit.c. Returns NULL when this build
 * cannot generate code or memory runs out. */
unsigned char *lira_ffi_trampoline(uintptr_t target, const unsigned char *types,
                                   int nargs, int ret, size_t *size);
void lira_exec_unmap(unsigned char *memory, size_t size);

#endif
