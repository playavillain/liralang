/* x86_64 template JIT (System V and Windows x64 calling conventions). */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE /* MAP_ANONYMOUS under -std=c99 */
#endif

#include "jit.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ffi.h"
#include "interp_internal.h"

#if (defined(__x86_64__) || defined(_M_X64)) && \
    (defined(_WIN32) || defined(__unix__) || defined(__APPLE__))
#define LIRA_JIT_X64 1
#endif

#ifdef LIRA_JIT_X64

#ifdef _WIN32
#include <windows.h>
#define ARG0 1 /* rcx */
#define ARG1 2 /* rdx */
#define ARG2 8 /* r8 */
#else
#include <sys/mman.h>
#define ARG0 7 /* rdi */
#define ARG1 6 /* rsi */
#define ARG2 2 /* rdx */
#endif

typedef struct {
    LiraBinding *globals;
    LiraUpvalue **upvalues;
    LiraValue *stack;
} JitContext;

typedef uint64_t (*JitEnter)(LiraValue *slots, JitContext *ctx,
                             const void *target);

struct LiraJit {
    unsigned char *memory;
    size_t size;
    size_t *entry; /* code offset per instruction, 0 = not enterable */
    size_t count;
};

/* ---- helpers called from native code (none of them may allocate) --------- */

static double helper_mod(double a, double b) { return lira_mod(a, b); }
static double helper_idiv(double a, double b) { return floor(a / b); }
static double helper_pow(double a, double b) { return pow(a, b); }

static LiraValue *helper_upvalue(const JitContext *ctx, uint64_t index) {
    LiraUpvalue *u = ctx->upvalues[index];
    return u->is_open ? &ctx->stack[u->slot] : &u->closed;
}

/* The table helpers return 0 to make the interpreter redo the instruction. */
static int helper_getindex(LiraValue *p) { /* object key -> value */
    LiraValue value;
    if (p[0].type != LIRA_VAL_TABLE) {
        return 0;
    }
    if (!lira_table_get(p[0].as.table, p[1], &value)) {
        value = lira_value_nil();
    }
    p[0] = value;
    return 1;
}

static int helper_getfield(LiraValue *p, const LiraValue *key) {
    LiraValue value;
    if (p[0].type != LIRA_VAL_TABLE) {
        return 0;
    }
    if (!lira_table_get(p[0].as.table, *key, &value)) {
        value = lira_value_nil();
    }
    p[0] = value;
    return 1;
}

/* value object key: only overwrites of existing array elements, which never
 * allocate or change the table's shape. */
static int helper_setindex(LiraValue *p) {
    LiraTable *table;
    double d;
    size_t index;
    if (p[1].type != LIRA_VAL_TABLE || p[2].type != LIRA_VAL_NUMBER ||
        p[0].type == LIRA_VAL_NIL) {
        return 0;
    }
    table = p[1].as.table;
    d = p[2].as.number;
    if (!(d >= 1.0 && d <= (double)table->array_len)) {
        return 0;
    }
    index = (size_t)d;
    if ((double)index != d) {
        return 0;
    }
    table->array[index - 1u] = p[0];
    return 1;
}

static int helper_len(LiraValue *p) {
    size_t length;
    if (p->type == LIRA_VAL_STRING) {
        length = p->as.string->length;
    } else if (p->type == LIRA_VAL_TABLE) {
        length = p->as.table->array_len;
    } else {
        return 0;
    }
    *p = lira_value_number((double)length);
    return 1;
}

/* ---- assembler ----------------------------------------------------------- */

enum { RAX = 0, RCX = 1, RDX = 2, RBX = 3 };
enum { CC_B = 2, CC_AE = 3, CC_E = 4, CC_NE = 5, CC_A = 7, CC_P = 0xA };

typedef struct {
    size_t at;     /* position of a rel32 */
    size_t target; /* instruction index */
    int to_exit;   /* jump to the exit stub instead of the code */
} Fixup;

typedef struct {
    unsigned char *code;
    size_t size;
    size_t capacity;
    Fixup *fixups;
    size_t fixup_count;
    size_t fixup_capacity;
    int failed;
} Asm;

static void put8(Asm *a, unsigned value) {
    if (a->size == a->capacity) {
        size_t next = a->capacity ? a->capacity * 2u : 1024u;
        unsigned char *grown = (unsigned char *)realloc(a->code, next);
        if (!grown) {
            a->failed = 1;
            return;
        }
        a->code = grown;
        a->capacity = next;
    }
    a->code[a->size++] = (unsigned char)value;
}

static void bytes(Asm *a, const char *data, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        put8(a, (unsigned char)data[i]);
    }
}
#define B(a, literal) bytes(a, literal, sizeof(literal) - 1u)

static void u32(Asm *a, uint32_t v) {
    int i;
    for (i = 0; i < 4; i++) {
        put8(a, (v >> (8 * i)) & 0xFFu);
    }
}

static void u64(Asm *a, uint64_t v) {
    u32(a, (uint32_t)v);
    u32(a, (uint32_t)(v >> 32));
}

/* ModRM for [base + disp32]; base is rax, rcx, rdx or rbx. */
static void mem(Asm *a, int reg, int base, long disp) {
    put8(a, 0x80u | (unsigned)((reg & 7) << 3) | (unsigned)base);
    u32(a, (uint32_t)(int32_t)disp);
}

static long slot_at(long slot) { return slot * (long)sizeof(LiraValue); }
static long type_at(long slot) {
    return slot_at(slot) + (long)offsetof(LiraValue, type);
}
static long num_at(long slot) {
    return slot_at(slot) + (long)offsetof(LiraValue, as);
}

static void mov_imm64(Asm *a, int reg, uint64_t value) { /* mov reg, imm64 */
    put8(a, reg >= 8 ? 0x49u : 0x48u);
    put8(a, 0xB8u + (unsigned)(reg & 7));
    u64(a, value);
}

/* lea reg, [rbx + disp] */
static void lea_slot(Asm *a, int reg, long slot) {
    put8(a, reg >= 8 ? 0x4Cu : 0x48u);
    put8(a, 0x8Du);
    mem(a, reg, RBX, slot_at(slot));
}

/* Copies one value between [src_base+src] and [dst_base+dst] in 8-byte steps:
 * wider loads would stall on the 8-byte number stores made just before. */
static void copy(Asm *a, int dst_base, long dst, int src_base, long src) {
    long offset;
    for (offset = 0; offset < (long)sizeof(LiraValue); offset += 8) {
        B(a, "\x4C\x8B"); mem(a, 0, src_base, src + offset); /* mov r8, [m] */
        B(a, "\x4C\x89"); mem(a, 0, dst_base, dst + offset); /* mov [m], r8 */
    }
}

static void load_double(Asm *a, int xmm, int base, long disp) {
    B(a, "\xF2\x0F\x10"); mem(a, xmm, base, disp); /* movsd xmm, [m] */
}

static void store_double(Asm *a, long disp) { /* movsd [rbx+disp], xmm0 */
    B(a, "\xF2\x0F\x11"); mem(a, 0, RBX, disp);
}

static void store_type(Asm *a, long slot, LiraValueType type) {
    put8(a, 0xC7u); mem(a, 0, RBX, type_at(slot)); /* mov dword [m], imm */
    u32(a, (uint32_t)type);
}

static void cmp_type(Asm *a, long slot, LiraValueType type) {
    put8(a, 0x83u); mem(a, 7, RBX, type_at(slot)); /* cmp dword [m], imm8 */
    put8(a, (unsigned)type);
}

/* Emits jmp (cc < 0) or jcc with a rel32 and returns its position. */
static size_t jump(Asm *a, int cc) {
    if (cc < 0) {
        put8(a, 0xE9u);
    } else {
        put8(a, 0x0Fu);
        put8(a, 0x80u + (unsigned)cc);
    }
    u32(a, 0);
    return a->size - 4u;
}

static void link_to(Asm *a, size_t at, size_t destination) {
    uint32_t rel = (uint32_t)(int32_t)((long)destination - (long)(at + 4u));
    int i;
    if (a->failed) {
        return;
    }
    for (i = 0; i < 4; i++) {
        a->code[at + (size_t)i] = (unsigned char)(rel >> (8 * i));
    }
}

static void link_here(Asm *a, size_t at) { link_to(a, at, a->size); }

static void jump_to(Asm *a, int cc, size_t target, int to_exit) {
    Fixup fixup;
    fixup.at = jump(a, cc);
    fixup.target = target;
    fixup.to_exit = to_exit;
    if (a->fixup_count == a->fixup_capacity) {
        size_t next = a->fixup_capacity ? a->fixup_capacity * 2u : 64u;
        Fixup *grown = (Fixup *)realloc(a->fixups, next * sizeof(Fixup));
        if (!grown) {
            a->failed = 1;
            return;
        }
        a->fixups = grown;
        a->fixup_capacity = next;
    }
    a->fixups[a->fixup_count++] = fixup;
}

static void require_number(Asm *a, long slot, size_t index) {
    cmp_type(a, slot, LIRA_VAL_NUMBER);
    jump_to(a, CC_NE, index, 1);
}

static void call_helper(Asm *a, uint64_t address) {
    mov_imm64(a, RAX, address);
    B(a, "\xFF\xD0"); /* call rax */
}
#define CALL(a, fn) call_helper(a, (uint64_t)(uintptr_t)(fn))

/* After a helper returning int: leave native code when it returned 0. */
static void exit_if_zero(Asm *a, size_t index) {
    B(a, "\x85\xC0"); /* test eax, eax */
    jump_to(a, CC_E, index, 1);
}

/* Jumps to the returned positions when the value in `slot` is falsy. */
static void branch_if_falsy(Asm *a, long slot, size_t *nil_jump,
                            size_t *false_jump) {
    size_t truthy_type;
    size_t truthy_bool;
    cmp_type(a, slot, LIRA_VAL_NIL);
    *nil_jump = jump(a, CC_E);
    cmp_type(a, slot, LIRA_VAL_BOOL);
    truthy_type = jump(a, CC_NE);
    put8(a, 0x83u); mem(a, 7, RBX, num_at(slot)); put8(a, 0); /* cmp .., 0 */
    truthy_bool = jump(a, CC_NE);
    *false_jump = jump(a, -1);
    link_here(a, truthy_type);
    link_here(a, truthy_bool);
}

/* eax holds 0/1 in al: store it as a boolean in `slot`. */
static void store_bool(Asm *a, long slot) {
    B(a, "\x0F\xB6\xC0"); /* movzx eax, al */
    put8(a, 0x89u); mem(a, RAX, RBX, num_at(slot));
    store_type(a, slot, LIRA_VAL_BOOL);
}

/* ---- translation --------------------------------------------------------- */

/* Returns 0 when the instruction is left to the interpreter. */
static int translate(Asm *a, const LiraProto *p, size_t i) {
    LiraInstr instr = p->code[i];
    size_t arg = LIRA_ARG(instr);
    long depth = (long)p->depths[i];
    long top = depth - 1;    /* topmost operand */
    long under = depth - 2;  /* the one below it */
    LiraOpcode op = (LiraOpcode)LIRA_OPCODE(instr);

    switch (op) {
        case OP_CONST:
            mov_imm64(a, RAX, (uint64_t)(uintptr_t)&p->constants[arg]);
            copy(a, RBX, slot_at(depth), RAX, 0);
            return 1;
        case OP_NIL:
            store_type(a, depth, LIRA_VAL_NIL);
            return 1;
        case OP_TRUE:
        case OP_FALSE:
            put8(a, 0xC7u); mem(a, 0, RBX, num_at(depth));
            u32(a, op == OP_TRUE);
            store_type(a, depth, LIRA_VAL_BOOL);
            return 1;
        case OP_POP:
            return 1; /* depths are static: nothing to do */
        case OP_GETLOCAL:
            copy(a, RBX, slot_at(depth), RBX, slot_at((long)arg));
            return 1;
        case OP_SETLOCAL:
            copy(a, RBX, slot_at((long)arg), RBX, slot_at(top));
            return 1;
        case OP_GETGLOBAL:
        case OP_SETGLOBAL: {
            long offset = (long)(arg * sizeof(LiraBinding) +
                                 offsetof(LiraBinding, value));
            B(a, "\x49\x8B\x04\x24"); /* mov rax, [r12]: ctx->globals */
            if (op == OP_GETGLOBAL) {
                copy(a, RBX, slot_at(depth), RAX, offset);
            } else {
                copy(a, RAX, offset, RBX, slot_at(top));
            }
            return 1;
        }
        case OP_GETUPVAL:
        case OP_SETUPVAL:
            put8(a, ARG0 >= 8 ? 0x4Du : 0x4Cu); /* mov arg0, r12 */
            put8(a, 0x89u);
            put8(a, 0xE0u | (unsigned)(ARG0 & 7));
            mov_imm64(a, ARG1, (uint64_t)arg);
            CALL(a, helper_upvalue);
            if (op == OP_GETUPVAL) {
                copy(a, RBX, slot_at(depth), RAX, 0);
            } else {
                copy(a, RAX, 0, RBX, slot_at(top));
            }
            return 1;
        case OP_ADD:
        case OP_SUB:
        case OP_MUL:
        case OP_DIV:
        case OP_IDIV:
        case OP_MOD:
        case OP_POW:
            require_number(a, under, i);
            require_number(a, top, i);
            load_double(a, 0, RBX, num_at(under));
            load_double(a, 1, RBX, num_at(top));
            if (op == OP_ADD) B(a, "\xF2\x0F\x58\xC1");
            else if (op == OP_SUB) B(a, "\xF2\x0F\x5C\xC1");
            else if (op == OP_MUL) B(a, "\xF2\x0F\x59\xC1");
            else if (op == OP_DIV) B(a, "\xF2\x0F\x5E\xC1");
            else if (op == OP_IDIV) CALL(a, helper_idiv);
            else if (op == OP_MOD) CALL(a, helper_mod);
            else CALL(a, helper_pow);
            store_double(a, num_at(under));
            return 1;
        case OP_ADDK:
        case OP_SUBK:
        case OP_MULK:
        case OP_MODK:
            require_number(a, top, i);
            load_double(a, 0, RBX, num_at(top));
            mov_imm64(a, RAX,
                      (uint64_t)(uintptr_t)&p->constants[arg].as.number);
            load_double(a, 1, RAX, 0);
            if (op == OP_ADDK) B(a, "\xF2\x0F\x58\xC1");
            else if (op == OP_SUBK) B(a, "\xF2\x0F\x5C\xC1");
            else if (op == OP_MULK) B(a, "\xF2\x0F\x59\xC1");
            else CALL(a, helper_mod);
            store_double(a, num_at(top));
            return 1;
        case OP_LT:
        case OP_LE:
        case OP_GT:
        case OP_GE:
        case OP_LTK:
        case OP_LEK:
        case OP_GTK:
        case OP_GEK: {
            int with_constant = op >= OP_LTK;
            int less = op == OP_LT || op == OP_LE || op == OP_LTK ||
                       op == OP_LEK;
            int strict = op == OP_LT || op == OP_GT || op == OP_LTK ||
                         op == OP_GTK;
            long left = with_constant ? top : under;
            require_number(a, left, i);
            load_double(a, 0, RBX, num_at(left));
            if (with_constant) {
                mov_imm64(a, RAX,
                          (uint64_t)(uintptr_t)&p->constants[arg].as.number);
                load_double(a, 1, RAX, 0);
            } else {
                require_number(a, top, i);
                load_double(a, 1, RBX, num_at(top));
            }
            /* `above` is false for NaN, so test b > a for less-than. */
            if (less) B(a, "\x66\x0F\x2E\xC8"); /* ucomisd xmm1, xmm0 */
            else B(a, "\x66\x0F\x2E\xC1");      /* ucomisd xmm0, xmm1 */
            put8(a, 0x0Fu);
            put8(a, strict ? 0x97u : 0x93u); /* seta / setae al */
            put8(a, 0xC0u);
            store_bool(a, left);
            return 1;
        }
        case OP_EQ:
        case OP_NE:
            require_number(a, under, i);
            require_number(a, top, i);
            load_double(a, 0, RBX, num_at(under));
            B(a, "\x66\x0F\x2E"); mem(a, 0, RBX, num_at(top));
            B(a, "\x0F\x94\xC0");  /* sete al */
            B(a, "\x0F\x9B\xC1");  /* setnp cl: false for NaN */
            B(a, "\x20\xC8");      /* and al, cl */
            if (op == OP_NE) B(a, "\x34\x01"); /* xor al, 1 */
            store_bool(a, under);
            return 1;
        case OP_NEG:
            require_number(a, top, i);
            put8(a, 0x80u); mem(a, 6, RBX, num_at(top) + 7); /* xor byte */
            put8(a, 0x80u);
            return 1;
        case OP_NOT: {
            size_t nil_jump, false_jump, done;
            branch_if_falsy(a, top, &nil_jump, &false_jump);
            B(a, "\x31\xC0"); /* truthy: not -> false */
            done = jump(a, -1);
            link_here(a, nil_jump);
            link_here(a, false_jump);
            B(a, "\xB0\x01"); /* mov al, 1 */
            link_here(a, done);
            store_bool(a, top);
            return 1;
        }
        case OP_JUMP:
            jump_to(a, -1, arg, 0);
            return 1;
        case OP_JUMPIFNOT:
        case OP_AND: {
            size_t nil_jump, false_jump, done;
            branch_if_falsy(a, top, &nil_jump, &false_jump);
            done = jump(a, -1);
            link_here(a, nil_jump);
            link_here(a, false_jump);
            jump_to(a, -1, arg, 0);
            link_here(a, done);
            return 1;
        }
        case OP_JUMPIF:
        case OP_OR: {
            size_t nil_jump, false_jump;
            branch_if_falsy(a, top, &nil_jump, &false_jump);
            jump_to(a, -1, arg, 0);
            link_here(a, nil_jump);
            link_here(a, false_jump);
            return 1;
        }
        case OP_FORTEST: {
            long hidden = (long)arg;
            size_t positive, in_one, in_two, out;
            load_double(a, 0, RBX, num_at(hidden + 2));
            B(a, "\x66\x0F\x57\xC9"); /* xorpd xmm1, xmm1 */
            B(a, "\x66\x0F\x2E\xC1"); /* ucomisd step, 0 */
            positive = jump(a, CC_A);
            load_double(a, 0, RBX, num_at(hidden)); /* current >= limit */
            B(a, "\x66\x0F\x2E"); mem(a, 0, RBX, num_at(hidden + 1));
            in_one = jump(a, CC_AE);
            out = jump(a, -1);
            link_here(a, positive);
            load_double(a, 0, RBX, num_at(hidden + 1)); /* limit >= current */
            B(a, "\x66\x0F\x2E"); mem(a, 0, RBX, num_at(hidden));
            in_two = jump(a, CC_AE);
            link_here(a, out);
            jump_to(a, -1, i + 1u, 0);
            link_here(a, in_one);
            link_here(a, in_two);
            copy(a, RBX, slot_at(depth), RBX, slot_at(hidden));
            jump_to(a, -1, i + 2u, 0);
            return 1;
        }
        case OP_FORSTEP: {
            long hidden = (long)arg;
            size_t unordered;
            load_double(a, 0, RBX, num_at(hidden));
            B(a, "\xF2\x0F\x58"); mem(a, 0, RBX, num_at(hidden + 2));
            B(a, "\x66\x0F\x2E"); mem(a, 0, RBX, num_at(hidden));
            unordered = jump(a, CC_P);
            jump_to(a, CC_E, i + 2u, 0); /* no progress: leave the loop */
            link_here(a, unordered);
            store_double(a, num_at(hidden));
            return 1;
        }
        case OP_GETINDEX:
            lea_slot(a, ARG0, under);
            CALL(a, helper_getindex);
            exit_if_zero(a, i);
            return 1;
        case OP_GETFIELD:
            lea_slot(a, ARG0, top);
            mov_imm64(a, ARG1, (uint64_t)(uintptr_t)&p->constants[arg]);
            CALL(a, helper_getfield);
            exit_if_zero(a, i);
            return 1;
        case OP_SETINDEX:
            lea_slot(a, ARG0, depth - 3);
            CALL(a, helper_setindex);
            exit_if_zero(a, i);
            return 1;
        case OP_LEN:
            lea_slot(a, ARG0, top);
            CALL(a, helper_len);
            exit_if_zero(a, i);
            return 1;
        default:
            return 0;
    }
}

/* ---- executable memory: written first, then made read+execute ------------ */

static unsigned char *map_code(const unsigned char *code, size_t size) {
#ifdef _WIN32
    DWORD old;
    void *memory =
        VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!memory) {
        return NULL;
    }
    memcpy(memory, code, size);
    if (!VirtualProtect(memory, size, PAGE_EXECUTE_READ, &old)) {
        VirtualFree(memory, 0, MEM_RELEASE);
        return NULL;
    }
    FlushInstructionCache(GetCurrentProcess(), memory, size);
#else
    void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        return NULL;
    }
    memcpy(memory, code, size);
    if (mprotect(memory, size, PROT_READ | PROT_EXEC) != 0) {
        munmap(memory, size);
        return NULL;
    }
#endif
    return (unsigned char *)memory;
}

void lira_exec_unmap(unsigned char *memory, size_t size) {
    if (!memory) {
        return;
    }
#ifdef _WIN32
    (void)size;
    VirtualFree(memory, 0, MEM_RELEASE);
#else
    munmap(memory, size);
#endif
}

/* ---- FFI call stubs ------------------------------------------------------ */

/* mov reg, [rbx + disp] */
static void ffi_load_int(Asm *a, int reg, long disp) {
    put8(a, reg >= 8 ? 0x4Cu : 0x48u);
    put8(a, 0x8Bu);
    mem(a, reg, RBX, disp);
}

/* movq xmm, [rbx + disp] */
static void ffi_load_xmm(Asm *a, int xmm, long disp) {
    B(a, "\xF3\x0F\x7E");
    mem(a, xmm, RBX, disp);
}

static void ffi_stack_arg(Asm *a, long from, long to) {
    ffi_load_int(a, RAX, from);
    B(a, "\x48\x89\x84\x24"); /* mov [rsp + to], rax */
    u32(a, (uint32_t)to);
}

unsigned char *lira_ffi_trampoline(uintptr_t target, const unsigned char *types,
                                   int nargs, int ret, size_t *size) {
#ifdef _WIN32
    static const int regs[4] = {1 /* rcx */, 2 /* rdx */, 8, 9};
#else
    static const int regs[6] = {7 /* rdi */, 6 /* rsi */, 2, 1, 8, 9};
#endif
    Asm a;
    unsigned char *memory = NULL;
    long stack_bytes;
    int i;
#ifdef _WIN32
    /* 32 bytes of shadow space, then one word per argument past the 4th. */
    stack_bytes = 32 + 8 * (nargs > 4 ? nargs - 4 : 0);
#else
    int ints = 0, floats = 0;
    long spilled = 0;
    for (i = 0; i < nargs; i++) {
        if (types[i] == LIRA_FFI_F32 || types[i] == LIRA_FFI_F64) {
            spilled += floats++ >= 8;
        } else {
            spilled += ints++ >= 6;
        }
    }
    stack_bytes = 8 * spilled;
#endif
    /* rsp is 8 past a 16-byte boundary after the two pushes below. */
    stack_bytes = ((stack_bytes + 15) & ~15L) + 8;

    memset(&a, 0, sizeof a);
    B(&a, "\x53\x41\x54"); /* push rbx; push r12 */
    put8(&a, ARG0 >= 8 ? 0x4Cu : 0x48u);
    put8(&a, 0x89u);
    put8(&a, 0xC3u | (unsigned)((ARG0 & 7) << 3)); /* mov rbx, args */
    put8(&a, ARG1 >= 8 ? 0x4Du : 0x49u);
    put8(&a, 0x89u);
    put8(&a, 0xC4u | (unsigned)((ARG1 & 7) << 3)); /* mov r12, result */
    B(&a, "\x48\x81\xEC"); /* sub rsp, n */
    u32(&a, (uint32_t)stack_bytes);

#ifdef _WIN32
    /* Position decides the register. Floats go in both the XMM and the
     * integer register, which variadic functions require. */
    for (i = 4; i < nargs; i++) {
        ffi_stack_arg(&a, 8L * i, 32 + 8L * (i - 4));
    }
    for (i = 0; i < nargs && i < 4; i++) {
        if (types[i] == LIRA_FFI_F32 || types[i] == LIRA_FFI_F64) {
            ffi_load_xmm(&a, i, 8L * i);
        }
        ffi_load_int(&a, regs[i], 8L * i);
    }
#else
    {
        long at = 0;
        int next_int = 0, next_float = 0;
        for (i = 0; i < nargs; i++) { /* stack first: it uses rax */
            int is_float =
                types[i] == LIRA_FFI_F32 || types[i] == LIRA_FFI_F64;
            int n = is_float ? next_float++ : next_int++;
            if (n >= (is_float ? 8 : 6)) {
                ffi_stack_arg(&a, 8L * i, at);
                at += 8;
            }
        }
        next_int = next_float = 0;
        for (i = 0; i < nargs; i++) {
            if (types[i] == LIRA_FFI_F32 || types[i] == LIRA_FFI_F64) {
                if (next_float < 8) {
                    ffi_load_xmm(&a, next_float, 8L * i);
                }
                next_float++;
            } else {
                if (next_int < 6) {
                    ffi_load_int(&a, regs[next_int], 8L * i);
                }
                next_int++;
            }
        }
        put8(&a, 0xB8u); /* mov eax, XMM registers used (for varargs) */
        u32(&a, (uint32_t)(next_float < 8 ? next_float : 8));
    }
#endif
    B(&a, "\x49\xBB"); /* mov r11, target */
    u64(&a, (uint64_t)target);
    B(&a, "\x41\xFF\xD3"); /* call r11 */
    if (ret == LIRA_FFI_F32 || ret == LIRA_FFI_F64) {
        B(&a, "\x66\x41\x0F\xD6\x04\x24"); /* movq [r12], xmm0 */
    } else {
        B(&a, "\x49\x89\x04\x24"); /* mov [r12], rax */
    }
    B(&a, "\x48\x81\xC4"); /* add rsp, n */
    u32(&a, (uint32_t)stack_bytes);
    B(&a, "\x41\x5C\x5B\xC3"); /* pop r12; pop rbx; ret */

    if (!a.failed) {
        memory = map_code(a.code, a.size);
        *size = a.size;
    }
    free(a.code);
    return memory;
}

int lira_jit_available(void) { return 1; }

LiraJit *lira_jit_compile(const LiraProto *p) {
    Asm a;
    LiraJit *jit;
    size_t *offsets;
    size_t *stubs;
    size_t epilogue;
    size_t i;

    memset(&a, 0, sizeof a);
    jit = (LiraJit *)calloc(1u, sizeof *jit);
    offsets = (size_t *)malloc(p->count * sizeof *offsets);
    stubs = (size_t *)malloc(p->count * sizeof *stubs);
    if (jit) {
        jit->entry = (size_t *)calloc(p->count, sizeof *jit->entry);
        jit->count = p->count;
    }
    if (!jit || !offsets || !stubs || !jit->entry) {
        a.failed = 1;
    } else {
        /* push rbx, r12, r13 (keeps rsp 16-aligned); 32 bytes of shadow
         * space for Win64; rbx = slots, r12 = ctx; jump to the target. */
        B(&a, "\x53\x41\x54\x41\x55\x48\x83\xEC\x20");
        put8(&a, ARG0 >= 8 ? 0x4Cu : 0x48u);
        put8(&a, 0x89u);
        put8(&a, 0xC3u | (unsigned)((ARG0 & 7) << 3)); /* mov rbx, arg0 */
        put8(&a, ARG1 >= 8 ? 0x4Du : 0x49u);
        put8(&a, 0x89u);
        put8(&a, 0xC4u | (unsigned)((ARG1 & 7) << 3)); /* mov r12, arg1 */
        if (ARG2 >= 8) put8(&a, 0x41u);
        put8(&a, 0xFFu);
        put8(&a, 0xE0u | (unsigned)(ARG2 & 7));        /* jmp arg2 */
        epilogue = a.size;
        B(&a, "\x48\x83\xC4\x20\x41\x5D\x41\x5C\x5B\xC3");

        for (i = 0; i < p->count; i++) {
            offsets[i] = a.size;
            if (translate(&a, p, i)) {
                jit->entry[i] = offsets[i];
            } else {
                jump_to(&a, -1, i, 1);
            }
        }
        for (i = 0; i < p->count; i++) { /* exit stubs: mov eax, i */
            stubs[i] = a.size;
            put8(&a, 0xB8u);
            u32(&a, (uint32_t)i);
            link_to(&a, jump(&a, -1), epilogue);
        }
        for (i = 0; i < a.fixup_count && !a.failed; i++) {
            const Fixup *f = &a.fixups[i];
            if (f->target >= p->count) {
                a.failed = 1;
                break;
            }
            link_to(&a, f->at,
                    f->to_exit ? stubs[f->target] : offsets[f->target]);
        }
    }
    if (!a.failed) {
        jit->size = a.size;
        jit->memory = map_code(a.code, a.size);
    }
    free(a.code);
    free(a.fixups);
    free(offsets);
    free(stubs);
    if (jit && !jit->memory) {
        lira_jit_free(jit);
        return NULL;
    }
    return jit;
}

int lira_jit_can_enter(const LiraJit *jit, size_t at) {
    return jit->entry[at] != 0;
}

size_t lira_jit_run(const LiraJit *jit, LiraInterpreter *vm,
                    LiraClosure *closure, LiraValue *slots, size_t at) {
    JitContext ctx;
    JitEnter enter;
    void *start = jit->memory;
    ctx.globals = vm->globals->bindings;
    ctx.upvalues = closure ? closure->upvalues : NULL;
    ctx.stack = vm->stack;
    memcpy(&enter, &start, sizeof enter); /* object -> function pointer */
    return (size_t)enter(slots, &ctx, jit->memory + jit->entry[at]);
}

void lira_jit_free(LiraJit *jit) {
    if (!jit) {
        return;
    }
    lira_exec_unmap(jit->memory, jit->size);
    free(jit->entry);
    free(jit);
}

#else /* no code generator for this target: always interpret */

unsigned char *lira_ffi_trampoline(uintptr_t target, const unsigned char *types,
                                   int nargs, int ret, size_t *size) {
    (void)target;
    (void)types;
    (void)nargs;
    (void)ret;
    (void)size;
    return NULL;
}
void lira_exec_unmap(unsigned char *memory, size_t size) {
    (void)memory;
    (void)size;
}
int lira_jit_available(void) { return 0; }
LiraJit *lira_jit_compile(const LiraProto *proto) {
    (void)proto;
    return NULL;
}
int lira_jit_can_enter(const LiraJit *jit, size_t at) {
    (void)jit;
    (void)at;
    return 0;
}
size_t lira_jit_run(const LiraJit *jit, LiraInterpreter *vm,
                    LiraClosure *closure, LiraValue *slots, size_t at) {
    (void)jit;
    (void)vm;
    (void)closure;
    (void)slots;
    return at;
}
void lira_jit_free(LiraJit *jit) { (void)jit; }

#endif
