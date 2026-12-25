/* The `ffi` module: load a .dll/.so and call its functions. Nothing here can
 * check a signature against the library, so a wrong one crashes the process,
 * exactly as it would in C. */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ffi.h"
#include "lib_internal.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define FN(name) static int name(LiraInterpreter *vm, int argc, LiraValue *args)

/* Indexed by LiraFFIType. */
static const char *const TYPE_NAMES[] = {"void", "i32", "u32", "i64", "f32",
                                         "f64",  "str", "ptr", "wstr"};

/* ---- UTF-8 -> UTF-16 ----------------------------------------------------- */

/* Writes s as NUL-terminated UTF-16LE into out, which needs 2 * (length + 1)
 * bytes. Bytes that are not UTF-8 become U+FFFD. */
static size_t to_utf16(const char *s, size_t length, unsigned char *out) {
    size_t i = 0, used = 0;
    while (i < length) {
        unsigned char c = (unsigned char)s[i++];
        uint32_t code = c, low = 0;
        int more = 0, k;
        uint16_t units[2];
        int count = 1;
        if (c >= 0xF0 && c <= 0xF4) {
            more = 3, code = c & 0x07u, low = 0x10000u;
        } else if (c >= 0xE0 && c < 0xF0) {
            more = 2, code = c & 0x0Fu, low = 0x800u;
        } else if (c >= 0xC2 && c < 0xE0) {
            more = 1, code = c & 0x1Fu, low = 0x80u;
        } else if (c >= 0x80) {
            code = 0xFFFDu;
        }
        for (k = 0; k < more; k++) {
            if (i >= length || ((unsigned char)s[i] & 0xC0u) != 0x80u) {
                code = 0xFFFDu;
                low = 0;
                break;
            }
            code = (code << 6) | ((unsigned char)s[i++] & 0x3Fu);
        }
        if (code < low || code > 0x10FFFFu ||
            (code >= 0xD800u && code <= 0xDFFFu)) {
            code = 0xFFFDu;
        }
        units[0] = (uint16_t)code;
        if (code >= 0x10000u) {
            code -= 0x10000u;
            units[0] = (uint16_t)(0xD800u + (code >> 10));
            units[1] = (uint16_t)(0xDC00u + (code & 0x3FFu));
            count = 2;
        }
        for (k = 0; k < count; k++) {
            out[used++] = (unsigned char)(units[k] & 0xFFu);
            out[used++] = (unsigned char)(units[k] >> 8);
        }
    }
    out[used] = 0;
    out[used + 1u] = 0;
    return used + 2u;
}

/* ---- calls --------------------------------------------------------------- */

static int wrong(LiraInterpreter *vm, const LiraCFunction *f, int i,
                 const char *what, const LiraValue *args) {
    return lira_throw(vm, "bad argument #%d to '%s' (%s expected, got %s)",
                      i + 1, f->name, what,
                      lira_value_type_name(args[i].type));
}

/* Converts one argument to the word the trampoline loads. Temporary memory
 * goes into *owned. */
static int convert(LiraInterpreter *vm, const LiraCFunction *f, int i,
                   const LiraValue *args, uint64_t *word, void **owned) {
    const LiraValue *v = &args[i];
    int type = f->args[i];
    double d;
    switch (type) {
        case LIRA_FFI_I32:
        case LIRA_FFI_U32:
        case LIRA_FFI_I64: {
            /* 32-bit types take either sign, so flags like 0x80000000 and
             * constants like -1 both work. */
            double low = type == LIRA_FFI_I64 ? -9223372036854775808.0
                                              : -2147483648.0;
            double high = type == LIRA_FFI_I64 ? 9223372036854775808.0
                                               : 4294967296.0;
            if (v->type == LIRA_VAL_BOOL) {
                *word = (uint64_t)v->as.boolean;
                return 1;
            }
            if (v->type != LIRA_VAL_NUMBER) {
                return wrong(vm, f, i, "number", args) >= 0;
            }
            d = v->as.number;
            if (!(d >= low && d < high) || d != floor(d)) {
                lira_throw(vm, "bad argument #%d to '%s' (%.14g is not an %s)",
                           i + 1, f->name, d, TYPE_NAMES[type]);
                return 0;
            }
            *word = (uint64_t)(int64_t)d;
            return 1;
        }
        case LIRA_FFI_F32:
        case LIRA_FFI_F64:
            if (v->type != LIRA_VAL_NUMBER) {
                return wrong(vm, f, i, "number", args) >= 0;
            }
            if (type == LIRA_FFI_F32) {
                float single = (float)v->as.number;
                uint32_t bits;
                memcpy(&bits, &single, sizeof bits);
                *word = bits;
            } else {
                memcpy(word, &v->as.number, sizeof *word);
            }
            return 1;
        case LIRA_FFI_STR:
        case LIRA_FFI_WSTR:
            if (v->type == LIRA_VAL_NIL) {
                *word = 0;
                return 1;
            }
            if (v->type != LIRA_VAL_STRING) {
                return wrong(vm, f, i, "string", args) >= 0;
            }
            if (v->as.string->length &&
                memchr(v->as.string->data, 0, v->as.string->length)) {
                lira_throw(vm, "bad argument #%d to '%s' (string contains \\0)",
                           i + 1, f->name);
                return 0;
            }
            if (type == LIRA_FFI_STR) {
                *word = (uint64_t)(uintptr_t)v->as.string->data;
                return 1;
            }
            *owned = malloc(2u * (v->as.string->length + 1u));
            if (!*owned) {
                lira_throw(vm, "out of memory");
                return 0;
            }
            to_utf16(v->as.string->data, v->as.string->length,
                     (unsigned char *)*owned);
            *word = (uint64_t)(uintptr_t)*owned;
            return 1;
        default: /* LIRA_FFI_PTR */
            if (v->type == LIRA_VAL_POINTER) {
                *word = (uint64_t)(uintptr_t)v->as.pointer;
            } else if (v->type == LIRA_VAL_BUFFER) {
                *word = (uint64_t)(uintptr_t)v->as.buffer->data;
            } else if (v->type == LIRA_VAL_NIL) {
                *word = 0;
            } else {
                return wrong(vm, f, i, "pointer, buffer or nil", args) >= 0;
            }
            return 1;
    }
}

int lira_ffi_call(LiraInterpreter *vm, const LiraCFunction *f, int argc,
                  LiraValue *args) {
    uint64_t words[LIRA_FFI_MAX_ARGS] = {0};
    void *owned[LIRA_FFI_MAX_ARGS] = {0};
    uint64_t result = 0;
    LiraTrampoline trampoline;
    void *code = f->code;
    int i, ok = 1;
    if (argc != f->nargs) {
        return lira_throw(vm, "'%s' takes %d argument(s), got %d", f->name,
                          f->nargs, argc);
    }
    for (i = 0; i < argc && ok; i++) {
        ok = convert(vm, f, i, args, &words[i], &owned[i]);
    }
    if (ok) {
        fflush(vm->out ? vm->out : stdout); /* keep output in order */
        memcpy(&trampoline, &code, sizeof trampoline);
        trampoline(words, &result);
    }
    for (i = 0; i < argc; i++) {
        free(owned[i]);
    }
    if (!ok) {
        return -1;
    }
    switch (f->ret) {
        case LIRA_FFI_VOID:
            return 0;
        case LIRA_FFI_I32:
            args[0] = lira_value_number((double)(int32_t)(uint32_t)result);
            return 1;
        case LIRA_FFI_U32:
            args[0] = lira_value_number((double)(uint32_t)result);
            return 1;
        case LIRA_FFI_I64:
            args[0] = lira_value_number((double)(int64_t)result);
            return 1;
        case LIRA_FFI_F32: {
            uint32_t bits = (uint32_t)result;
            float single;
            memcpy(&single, &bits, sizeof single);
            args[0] = lira_value_number(single);
            return 1;
        }
        case LIRA_FFI_F64: {
            double d;
            memcpy(&d, &result, sizeof d);
            args[0] = lira_value_number(d);
            return 1;
        }
        case LIRA_FFI_STR: {
            const char *s = (const char *)(uintptr_t)result;
            if (!s) {
                args[0] = lira_value_nil();
                return 1;
            }
            return lira_new_string(vm, &args[0], s, strlen(s)) ? 1 : -1;
        }
        default:
            args[0] = lira_value_pointer((void *)(uintptr_t)result);
            return 1;
    }
}

/* ---- loading and binding ------------------------------------------------- */

static void *open_library(const char *name) {
#ifdef _WIN32
    wchar_t wide[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 1024)) {
        return NULL;
    }
    return (void *)LoadLibraryW(wide);
#else
    return dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void *find_symbol(void *handle, const char *name) {
#ifdef _WIN32
    FARPROC found = GetProcAddress((HMODULE)handle, name);
    void *address;
    memcpy(&address, &found, sizeof address);
    return address;
#else
    return dlsym(handle, name);
#endif
}

/* ffi.load(name) -> library */
FN(f_load) {
    LiraLibrary *library;
    void *handle;
    if (argc < 1 || args[0].type != LIRA_VAL_STRING) {
        return lira_bad_arg(vm, "ffi.load", 0, "string", argc, args);
    }
    if (vm->mode != LIRA_EXEC_VM) {
        return lira_throw(vm, "ffi is not supported with --tree");
    }
    handle = open_library(args[0].as.string->data);
    if (!handle) {
#ifdef _WIN32
        return lira_throw(vm, "cannot load '%.150s' (Windows error %lu)",
                          args[0].as.string->data,
                          (unsigned long)GetLastError());
#else
        const char *reason = dlerror();
        return lira_throw(vm, "cannot load '%.80s': %.150s",
                          args[0].as.string->data,
                          reason ? reason : "unknown error");
#endif
    }
    library = (LiraLibrary *)lira_gc_alloc(&vm->gc, sizeof *library,
                                           LIRA_GC_LIBRARY);
    if (!library) {
        return lira_throw(vm, "out of memory");
    }
    library->handle = handle;
    snprintf(library->name, sizeof library->name, "%s",
             args[0].as.string->data);
    args[0] = lira_value_library(library);
    return 1;
}

static int parse_type(const LiraValue *v) {
    int i;
    if (v->type == LIRA_VAL_STRING) {
        for (i = 0; i <= LIRA_FFI_WSTR; i++) {
            if (strlen(TYPE_NAMES[i]) == v->as.string->length &&
                memcmp(TYPE_NAMES[i], v->as.string->data,
                       v->as.string->length) == 0) {
                return i;
            }
        }
    }
    return -1;
}

/* Builds the function object in args[0] from a return type and a list. */
static int make_function(LiraInterpreter *vm, int argc, LiraValue *args, void *target,
                const char *name, int ret_at, const char *fn) {
    unsigned char types[LIRA_FFI_MAX_ARGS];
    const LiraTable *list = NULL;
    LiraCFunction *f;
    size_t i, n = 0, size = 0;
    unsigned char *code;
    int ret;
    if (vm->mode != LIRA_EXEC_VM) {
        return lira_throw(vm, "ffi is not supported with --tree");
    }
    if (ret_at >= argc) {
        return lira_bad_arg(vm, fn, ret_at, "type name", argc, args);
    }
    ret = parse_type(&args[ret_at]);
    if (ret < 0 || ret == LIRA_FFI_WSTR) {
        return lira_throw(vm, "%s: bad return type (use void, i32, u32, i64, "
                              "f32, f64, str or ptr)",
                          fn);
    }
    if (ret_at + 1 < argc && args[ret_at + 1].type != LIRA_VAL_NIL) {
        if (args[ret_at + 1].type != LIRA_VAL_TABLE) {
            return lira_bad_arg(vm, fn, ret_at + 1, "table", argc, args);
        }
        list = args[ret_at + 1].as.table;
        n = list->array_len;
    }
    if (n > LIRA_FFI_MAX_ARGS) {
        return lira_throw(vm, "%s: at most %d parameters", fn,
                          LIRA_FFI_MAX_ARGS);
    }
    for (i = 0; i < n; i++) {
        int type = parse_type(&list->array[i]);
        if (type <= LIRA_FFI_VOID) {
            return lira_throw(vm, "%s: bad type of parameter #%d (use i32, "
                                  "u32, i64, f32, f64, str, wstr or ptr)",
                              fn, (int)i + 1);
        }
        types[i] = (unsigned char)type;
    }
    code = lira_ffi_trampoline((uintptr_t)target, types, (int)n, ret, &size);
    if (!code) {
        return lira_throw(vm, "%s: cannot generate native code (ffi needs "
                              "x86_64)",
                          fn);
    }
    f = (LiraCFunction *)lira_gc_alloc(&vm->gc, sizeof *f, LIRA_GC_CFUNC);
    if (!f) {
        lira_exec_unmap(code, size);
        return lira_throw(vm, "out of memory");
    }
    f->code = code;
    f->code_size = size;
    f->ret = (unsigned char)ret;
    f->nargs = (unsigned char)n;
    memcpy(f->args, types, n);
    snprintf(f->name, sizeof f->name, "%s", name);
    /* Count the mapped page so that binding in a loop still collects. */
    f->gc.size += 4096u;
    vm->gc.bytes += 4096u;
    args[0] = lira_value_cfunc(f);
    return 1;
}

/* library:bind(symbol, return_type [, {parameter types}]) -> function */
FN(f_bind_symbol) {
    void *target;
    if (argc < 1 || args[0].type != LIRA_VAL_LIBRARY) {
        return lira_bad_arg(vm, "bind", 0, "library", argc, args);
    }
    if (argc < 2 || args[1].type != LIRA_VAL_STRING) {
        return lira_bad_arg(vm, "bind", 1, "string", argc, args);
    }
    target = find_symbol(args[0].as.library->handle, args[1].as.string->data);
    if (!target) {
        return lira_throw(vm, "symbol '%.100s' not found in %s",
                          args[1].as.string->data, args[0].as.library->name);
    }
    return make_function(vm, argc, args, target, args[1].as.string->data, 2, "bind");
}

/* ffi.bind(pointer, return_type [, {parameter types}]) -> function, for
 * addresses obtained at run time (wglGetProcAddress and the like). */
FN(f_bind_pointer) {
    if (argc < 1 || args[0].type != LIRA_VAL_POINTER || !args[0].as.pointer) {
        return lira_bad_arg(vm, "ffi.bind", 0, "non-null pointer", argc, args);
    }
    return make_function(vm, argc, args, args[0].as.pointer, "pointer", 1, "ffi.bind");
}

/* ---- pointers ------------------------------------------------------------ */

/* ffi.ptr(address) -> pointer; also accepts a buffer (its first byte). */
FN(f_ptr) {
    if (argc > 0 && args[0].type == LIRA_VAL_BUFFER) {
        args[0] = lira_value_pointer(args[0].as.buffer->data);
        return 1;
    }
    if (argc < 1 || args[0].type != LIRA_VAL_NUMBER) {
        return lira_bad_arg(vm, "ffi.ptr", 0, "number or buffer", argc, args);
    }
    {
        double d = args[0].as.number;
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0) ||
            d != floor(d)) {
            return lira_throw(vm, "ffi.ptr: not an address");
        }
        args[0] = lira_value_pointer((void *)(uintptr_t)(int64_t)d);
    }
    return 1;
}

/* ffi.address(pointer) -> number (exact below 2^53) */
FN(f_address) {
    if (argc < 1 || args[0].type != LIRA_VAL_POINTER) {
        return lira_bad_arg(vm, "ffi.address", 0, "pointer", argc, args);
    }
    args[0] = lira_value_number(
        (double)(int64_t)(uintptr_t)args[0].as.pointer);
    return 1;
}

/* ffi.string(pointer [, length]) -> a copy of C memory, nil for NULL */
FN(f_string) {
    const char *p;
    size_t n;
    if (argc < 1 || args[0].type != LIRA_VAL_POINTER) {
        return lira_bad_arg(vm, "ffi.string", 0, "pointer", argc, args);
    }
    p = (const char *)args[0].as.pointer;
    if (!p) {
        args[0] = lira_value_nil();
        return 1;
    }
    if (argc > 1 && args[1].type != LIRA_VAL_NIL) {
        if (args[1].type != LIRA_VAL_NUMBER ||
            !(args[1].as.number >= 0 &&
              args[1].as.number <= (double)LIRA_BUFFER_LIMIT)) {
            return lira_throw(vm, "ffi.string: bad length");
        }
        n = (size_t)args[1].as.number;
    } else {
        n = strlen(p);
    }
    return lira_new_string(vm, &args[0], p, n) ? 1 : -1;
}

/* ffi.wstr(s) -> buffer with s as NUL-terminated UTF-16, for structures and
 * functions that keep the pointer. */
FN(f_wstr) {
    LiraBuffer *b;
    size_t length;
    if (argc < 1 || args[0].type != LIRA_VAL_STRING) {
        return lira_bad_arg(vm, "ffi.wstr", 0, "string", argc, args);
    }
    length = args[0].as.string->length;
    b = length < LIRA_BUFFER_LIMIT / 2u - 1u
            ? lira_buffer_new(&vm->gc, 2u * (length + 1u))
            : NULL;
    if (!b) {
        return lira_throw(vm, "out of memory");
    }
    b->length = to_utf16(args[0].as.string->data, length, b->data);
    b->write = b->length;
    args[0] = lira_value_buffer(b);
    return 1;
}

static const LiraNative FFI_LIB[] = {
    {"load", f_load},       {"bind", f_bind_pointer}, {"ptr", f_ptr},
    {"address", f_address}, {"string", f_string},     {"wstr", f_wstr},
    {NULL, NULL}};

static const LiraNative LIBRARY_METHODS[] = {{"bind", f_bind_symbol},
                                             {NULL, NULL}};

int lira_open_ffi(LiraInterpreter *vm) {
#ifdef _WIN32
    const char *os = "windows";
#elif defined(__APPLE__)
    const char *os = "macos";
#else
    const char *os = "linux";
#endif
    LiraTable *ffi = lira_lib_open(vm, "ffi", FFI_LIB);
    const LiraNative *f;
    LiraString *system = lira_string_fixed(&vm->gc, os, strlen(os));
    if (!ffi || !system ||
        !lira_lib_set(vm, ffi, "nullptr", lira_value_pointer(NULL)) ||
        !lira_lib_set(vm, ffi, "os", lira_value_string(system))) {
        return 0;
    }
    vm->library_lib = lira_table_new(&vm->gc);
    if (!vm->library_lib) {
        return 0;
    }
    for (f = LIBRARY_METHODS; f->name; f++) {
        if (!lira_lib_set(vm, vm->library_lib, f->name,
                          lira_value_native(f))) {
            return 0;
        }
    }
    return 1;
}
