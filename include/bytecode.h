#ifndef LIRA_BYTECODE_H
#define LIRA_BYTECODE_H

#include <stddef.h>
#include <stdint.h>

#include "ast.h"
#include "value.h"

/* An instruction is 64 bits: opcode (8), operand `a` (24), then `b` and `c`
 * (16 each). Jump operands are absolute instruction indexes. */
typedef uint64_t LiraInstr;

#define LIRA_OPERAND_MAX 0xFFFFFFu
#define LIRA_INSTR(op, a) ((LiraInstr)(op) | ((LiraInstr)(a) << 8))
#define LIRA_OPCODE(i) ((unsigned)((i) & 0xFFu))
#define LIRA_ARG(i) ((uint32_t)(((i) >> 8) & 0xFFFFFFu))
#define LIRA_B(i) ((unsigned)(((i) >> 32) & 0xFFFFu))
#define LIRA_C(i) ((unsigned)(((i) >> 48) & 0xFFFFu))
#define LIRA_BC(b, c) (((LiraInstr)(b) << 32) | ((LiraInstr)(c) << 48))

typedef enum {
    OP_CONST,        /* push constants[a] */
    OP_NIL,          /* push nil */
    OP_TRUE,
    OP_FALSE,
    OP_POP,          /* drop a values */
    OP_GETLOCAL,     /* push frame slot a */
    OP_SETLOCAL,     /* pop into frame slot a */
    OP_GETUPVAL,
    OP_SETUPVAL,
    OP_GETGLOBAL,
    OP_SETGLOBAL,
    OP_CLOSE,        /* close upvalues and drop everything from slot a */
    OP_NEWTABLE,     /* push {} with room for b items and c other keys */
    OP_SETARRAY,     /* table value -> table; key is a */
    OP_SETNAMED,     /* table value -> table; key is constants[a] */
    OP_SETPAIR,      /* table key value -> table */
    OP_CHECKTABLE,   /* error unless the top value is a table */
    OP_GETINDEX,     /* object key -> value */
    OP_GETFIELD,     /* object -> object[constants[a]] */
    OP_SETINDEX,     /* value object key -> */
    OP_SETFIELD,     /* value object -> ; key is constants[a] */
    OP_SELF,         /* object -> method object */
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_IDIV,
    OP_MOD,
    OP_POW,
    OP_ADDK,         /* right operand is the numeric constants[a] */
    OP_SUBK,
    OP_MULK,
    OP_MODK,
    OP_CONCAT,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,
    OP_LTK,
    OP_LEK,
    OP_GTK,
    OP_GEK,
    OP_NEG,
    OP_NOT,
    OP_LEN,
    OP_JUMP,
    OP_JUMPIFNOT,    /* pop; jump when falsy */
    OP_JUMPIF,       /* pop; jump when truthy */
    OP_AND,          /* falsy: keep and jump; otherwise pop */
    OP_OR,           /* truthy: keep and jump; otherwise pop */
    OP_FORCHECK,     /* validate for-loop value a (0 start, 1 limit, 2 step) */
    OP_FORTEST,      /* a = hidden slot; next word = exit; pushes loop var */
    OP_FORSTEP,      /* a = hidden slot; next word = loop head */
    OP_CLOSURE,      /* push closure of children[a] */
    OP_CALL,         /* callee slot a; b = args+1, c = results+1; 0 = open */
    OP_RETURN,       /* values from slot a; b = count+1; 0 = up to top */
    OP_VARARG,       /* copy `...` to slot a; c = count+1; 0 = all */
    OP_SETLIST,      /* table in slot a; store slots above it from key b */
    OP_TFORPREP,     /* a = iterator slot: turn a table into pairs() */
    OP_TFORTEST,     /* a = iterator slot; next word = exit */
    OP_CLASS,        /* parent or nil -> parent class; a = has a parent */
    OP_DEFAULTSOF,   /* class -> its field initializer, or nil */
    OP_CLASSINIT     /* constructor constants -> ; a = class slot,
                      * b = defaults slot; constants is a table of literal
                      * defaults, or nil when some are computed */
} LiraOpcode;

typedef struct {
    unsigned char from_local; /* 1: parent's local slot, 0: parent's upvalue */
    uint32_t index;
} LiraUpvalDesc;

typedef struct LiraProto {
    LiraInstr *code;
    LiraLoc *locs;           /* source position of every instruction */
    uint32_t *depths;        /* stack depth before every instruction */
    size_t count;
    size_t capacity;
    struct LiraJit *jit;     /* native code once the prototype is hot */
    uint32_t heat;           /* calls + loop iterations so far */
    LiraValue *constants;    /* numbers and borrowed strings owned by proto */
    size_t constant_count;
    size_t constant_capacity;
    struct LiraProto **children;
    size_t child_count;
    size_t child_capacity;
    LiraUpvalDesc *upvalues;
    size_t upvalue_count;
    size_t upvalue_capacity;
    char *name;              /* NULL for anonymous functions */
    const char *source;      /* module path (arena), NULL for the script */
    size_t param_count;
    int is_vararg;
    size_t max_stack;
    struct LiraProto *next;  /* list of chunk protos owned by an interpreter */
} LiraProto;

void lira_proto_free(LiraProto *proto);

/* Compiles a validated chunk. Global names are bound to stable slots of the
 * interpreter. Returns NULL and fills *error on failure. */
LiraProto *lira_compile(LiraInterpreter *interp, const LiraBlock *chunk,
                        LiraError *error);
/* Same for a module: the chunk takes `...` and errors name `source`. */
LiraProto *lira_compile_module(LiraInterpreter *interp, const LiraBlock *chunk,
                               const char *source, LiraError *error);

#endif
