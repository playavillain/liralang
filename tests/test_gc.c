#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "gc.h"
#include "interp.h"
#include "object.h"
#include "parser.h"
#include "test_util.h"
#include "value.h"

static LiraValue S(LiraGCState *gc, const char *data, size_t length) {
    return lira_value_string(lira_string_new(gc, data, length));
}

/* ------------------------------------------------------------------------- */
/* Direct object / GC API tests                                              */
/* ------------------------------------------------------------------------- */

static void test_direct_table_api(void) {
    LiraGCState gc;
    LiraTable *table;
    LiraValue out;
    double zero = 0.0;
    double nan_value = zero / zero;
    char key_buffer[32];

    lira_gc_init(&gc, NULL, NULL);
    table = lira_table_new(&gc);
    CHECK(table != NULL);
    if (!table) {
        lira_gc_free_all(&gc);
        return;
    }

    CHECK(!lira_table_get(table, lira_value_number(1.0), &out));
    CHECK(lira_table_set(&gc, table, lira_value_number(1.0),
                         S(&gc, "a", 1u)));
    CHECK(lira_table_set(&gc, table, lira_value_number(2.0),
                         S(&gc, "b", 1u)));
    CHECK(lira_table_set(&gc, table, lira_value_number(3.0),
                         S(&gc, "c", 1u)));
    CHECK(table->array_len == 3u);
    CHECK(lira_table_get(table, lira_value_number(1.0), &out));
    CHECK(out.type == LIRA_VAL_STRING && out.as.string->length == 1u &&
          out.as.string->data[0] == 'a');
    CHECK(lira_table_set(&gc, table, lira_value_number(3.0),
                         lira_value_nil()));
    CHECK(table->array_len == 2u);
    CHECK(!lira_table_get(table, lira_value_number(3.0), &out));
    CHECK(lira_table_set(&gc, table, lira_value_number(2.0),
                         lira_value_nil()));
    CHECK(table->array_len == 1u);
    CHECK(lira_table_get(table, lira_value_number(1.0), &out));
    CHECK(lira_table_set(&gc, table, lira_value_number(2.0),
                         lira_value_number(22.0)));
    CHECK(table->array_len == 2u);
    CHECK(lira_table_get(table, lira_value_number(2.0), &out));
    CHECK(out.type == LIRA_VAL_NUMBER && out.as.number == 22.0);

    /* Fractional, negative, huge and boolean keys live in the hash part. */
    CHECK(lira_table_set(&gc, table, lira_value_number(1.5),
                         lira_value_number(15.0)));
    CHECK(lira_table_get(table, lira_value_number(1.5), &out));
    CHECK(out.type == LIRA_VAL_NUMBER && out.as.number == 15.0);
    CHECK(lira_table_set(&gc, table, lira_value_number(-7.0),
                         lira_value_number(-70.0)));
    CHECK(lira_table_get(table, lira_value_number(-7.0), &out));
    CHECK(out.type == LIRA_VAL_NUMBER && out.as.number == -70.0);
    CHECK(lira_table_set(&gc, table, lira_value_number(1e100),
                         S(&gc, "big", 3u)));
    CHECK(lira_table_get(table, lira_value_number(1e100), &out));
    CHECK(out.type == LIRA_VAL_STRING && out.as.string->data[0] == 'b');
    CHECK(lira_table_set(&gc, table, lira_value_bool(1),
                         S(&gc, "yes", 3u)));
    CHECK(lira_table_get(table, lira_value_bool(1), &out));
    CHECK(out.type == LIRA_VAL_STRING && out.as.string->length == 3u);
    CHECK(!lira_table_get(table, lira_value_bool(0), &out));
    CHECK(!lira_table_get(table, lira_value_number(0.0), &out));
    CHECK(!lira_table_get(table, lira_value_number(nan_value), &out));
    CHECK(!lira_table_get(table, lira_value_nil(), &out));

    /* String keys are compared by bytes; short ones are interned. */
    CHECK(lira_table_set(&gc, table, S(&gc, "a\0b", 3u),
                         lira_value_number(7.0)));
    CHECK(lira_table_get(table, S(&gc, "a\0b", 3u), &out));
    CHECK(out.type == LIRA_VAL_NUMBER && out.as.number == 7.0);
    CHECK(!lira_table_get(table, S(&gc, "a", 1u), &out));
    {
        int interned = 1;
        size_t i;
        for (i = 0; i < table->entry_cap; i++) {
            if (table->entries[i].state == 1u &&
                table->entries[i].key.type == LIRA_VAL_STRING &&
                !table->entries[i].key.as.string->interned) {
                interned = 0;
            }
        }
        CHECK(interned);
    }

    /* Enough keys to force several hash-part rehashes. */
    {
        int ok = 1;
        int i;
        for (i = 0; i < 100; i++) {
            snprintf(key_buffer, sizeof key_buffer, "key%d", i);
            ok = ok && lira_table_set(&gc, table,
                                      S(&gc, key_buffer,
                                                        strlen(key_buffer)),
                                      lira_value_number((double)i));
        }
        CHECK(ok);
        ok = 1;
        for (i = 0; i < 100; i++) {
            snprintf(key_buffer, sizeof key_buffer, "key%d", i);
            ok = ok && lira_table_get(table,
                                      S(&gc, key_buffer,
                                                        strlen(key_buffer)),
                                      &out) &&
                 out.type == LIRA_VAL_NUMBER && out.as.number == (double)i;
        }
        CHECK(ok);
    }

    snprintf(key_buffer, sizeof key_buffer, "key%d", 50);
    CHECK(lira_table_set(&gc, table,
                         S(&gc, key_buffer, strlen(key_buffer)),
                         lira_value_number(5000.0)));
    CHECK(lira_table_get(table, S(&gc, key_buffer,
                                                  strlen(key_buffer)),
                         &out));
    CHECK(out.type == LIRA_VAL_NUMBER && out.as.number == 5000.0);

    {
        int ok = 1;
        int i;
        for (i = 0; i < 100; i++) {
            LiraValue found;
            snprintf(key_buffer, sizeof key_buffer, "key%d", i);
            if (i % 2 == 0) {
                CHECK(lira_table_set(&gc, table,
                                     S(&gc, key_buffer,
                                                       strlen(key_buffer)),
                                     lira_value_nil()));
            }
            ok = ok && (lira_table_get(table,
                                       S(&gc, key_buffer,
                                                         strlen(key_buffer)),
                                       &found) == (i % 2 != 0));
        }
        CHECK(ok);
    }

    {
        int ok = 1;
        int i;
        for (i = 0; i < 100; i++) {
            snprintf(key_buffer, sizeof key_buffer, "key%d", i);
            ok = ok && lira_table_set(&gc, table,
                                      S(&gc, key_buffer,
                                                        strlen(key_buffer)),
                                      lira_value_nil());
        }
        CHECK(ok);
        CHECK(lira_table_set(&gc, table, S(&gc, "a\0b", 3u),
                             lira_value_nil()));
        CHECK(!lira_table_get(table, S(&gc, "key99", 5u), &out));
        /* Remove the remaining hash keys (float, huge number, boolean). */
        CHECK(lira_table_set(&gc, table, lira_value_number(1.5),
                             lira_value_nil()));
        CHECK(lira_table_set(&gc, table, lira_value_number(-7.0),
                             lira_value_nil()));
        CHECK(lira_table_set(&gc, table, lira_value_number(1e100),
                             lira_value_nil()));
        CHECK(lira_table_set(&gc, table, lira_value_bool(1),
                             lira_value_nil()));
        CHECK(table->entry_count == 0u);
    }

    /* Numeric keys inserted in hash order migrate once the array grows. */
    {
        LiraTable *mig = lira_table_new(&gc);
        int ok = 1;
        int i;
        CHECK(mig != NULL);
        if (mig) {
            for (i = 40; i >= 2; i--) {
                ok = ok && lira_table_set(&gc, mig, lira_value_number((double)i),
                                          lira_value_number((double)i * 10.0));
            }
            CHECK(ok);
            CHECK(mig->array_len == 0u);
            CHECK(lira_table_set(&gc, mig, lira_value_number(1.0),
                                 lira_value_number(10.0)));
            CHECK(mig->array_len == 40u);
            CHECK(mig->entry_count == 0u);
            ok = 1;
            for (i = 1; i <= 40; i++) {
                ok = ok && lira_table_get(mig, lira_value_number((double)i),
                                          &out) &&
                     out.type == LIRA_VAL_NUMBER &&
                     out.as.number == (double)i * 10.0;
            }
            CHECK(ok);
        }
    }

    lira_gc_free_all(&gc);
}

typedef struct {
    LiraGCState *gc;
    LiraGC *objects[4];
    size_t count;
} TestRoots;

static void mark_test_roots(void *ctx) {
    TestRoots *roots = (TestRoots *)ctx;
    size_t i;
    for (i = 0; i < roots->count; i++) {
        lira_gc_mark_object(roots->gc, roots->objects[i]);
    }
}

static void test_direct_gc_and_marking(void) {
    TestRoots roots;
    LiraGCState gc;
    LiraString *str;
    LiraEnv *env;
    LiraTable *root;
    LiraTable *child;
    LiraClosure *closure;
    LiraString *key_name;
    LiraString *val_name;
    LiraValue value;
    size_t count_rooted;

    memset(&roots, 0, sizeof roots);
    lira_gc_init(&gc, mark_test_roots, &roots);
    roots.gc = &gc;

    /* An unrooted string is reclaimed by a collection. */
    str = lira_string_new(&gc, "hello", 5u);
    CHECK(str != NULL);
    if (!str) {
        lira_gc_free_all(&gc);
        return;
    }
    CHECK(str->length == 5u);
    CHECK(strcmp(str->data, "hello") == 0);
    CHECK(gc.object_count == 1u);
    CHECK(lira_value_equal(lira_value_string(str),
                           S(&gc, "hello", 5u)));
    lira_gc_collect(&gc);
    CHECK(gc.object_count == 0u);
    CHECK(gc.bytes == 0u);

    /* Build a rooted cycle: root <-> child, plus closure -> env -> child and
     * owned string keys/values. */
    env = lira_env_new(&gc, NULL, 1u);
    child = lira_table_new(&gc);
    closure = lira_closure_new(&gc, NULL, env, "rooted", 0);
    root = lira_table_new(&gc);
    key_name = lira_string_new(&gc, "name", 4u);
    val_name = lira_string_new(&gc, "Lira", 4u);
    CHECK(env != NULL && child != NULL && closure != NULL && root != NULL &&
          key_name != NULL && val_name != NULL);
    if (!env || !child || !closure || !root || !key_name || !val_name) {
        lira_gc_free_all(&gc);
        return;
    }
    CHECK(lira_env_add(&gc, env, "child", lira_value_table(child)));
    CHECK(lira_table_set(&gc, root, lira_value_string(key_name),
                         lira_value_string(val_name)));
    CHECK(lira_table_set(&gc, root, lira_value_number(1.0),
                         lira_value_table(child)));
    CHECK(lira_table_set(&gc, root, lira_value_number(2.0),
                         lira_value_closure(closure)));
    CHECK(lira_table_set(&gc, child, lira_value_number(1.0),
                         lira_value_table(root)));

    roots.objects[0] = &root->gc;
    roots.count = 1u;
    count_rooted = gc.object_count;
    CHECK(count_rooted == 6u);

    /* Unreachable garbage allocated before a collection. */
    str = lira_string_new(&gc, "garbage", 7u);
    CHECK(str != NULL);
    CHECK(lira_table_new(&gc) != NULL);
    CHECK(gc.object_count == count_rooted + 2u);
    lira_gc_collect(&gc);
    CHECK(gc.object_count == count_rooted);
    CHECK(gc.bytes > 0u);

    /* Rooted objects survived and remain usable. */
    CHECK(lira_table_get(child, lira_value_number(1.0), &value));
    CHECK(value.type == LIRA_VAL_TABLE && value.as.table == root);
    CHECK(lira_table_get(root, S(&gc, "name", 4u), &value));
    CHECK(value.type == LIRA_VAL_STRING && value.as.string->length == 4u &&
          memcmp(value.as.string->data, "Lira", 4u) == 0);
    CHECK(value.as.string == val_name);
    {
        char buffer[64];
        const char *data = NULL;
        size_t length = 0;
        LiraValue closure_value = lira_value_closure(closure);
        CHECK(lira_value_format(&closure_value, buffer, sizeof buffer, &data,
                                &length));
        CHECK(length == strlen("function: rooted") &&
              memcmp(data, "function: rooted", length) == 0);
    }
    {
        char buffer[64];
        const char *data = NULL;
        size_t length = 0;
        LiraValue table_value = lira_value_table(root);
        CHECK(lira_value_format(&table_value, buffer, sizeof buffer, &data,
                                &length));
        CHECK(length > 7u && memcmp(data, "table: ", 7u) == 0);
        CHECK(lira_value_equal(table_value, lira_value_table(root)));
        CHECK(!lira_value_equal(table_value, lira_value_table(child)));
    }

    /* Dropping the root collects the whole cyclic graph. */
    roots.count = 0u;
    lira_gc_collect(&gc);
    CHECK(gc.object_count == 0u);
    CHECK(gc.bytes == 0u);
    lira_gc_free_all(&gc);
}

/* ------------------------------------------------------------------------- */
/* Interpreter-level GC tests                                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    LiraArena arena;
    LiraError error;
    FILE *out;
    LiraInterpreter *interp;
} InterpFixture;

static int fixture_init(InterpFixture *f) {
    memset(f, 0, sizeof *f);
    lira_arena_init(&f->arena);
    lira_error_clear(&f->error);
    f->out = tmpfile();
    if (!f->out) {
        return 0;
    }
    f->interp = lira_interp_new(&f->arena, f->out);
    return f->interp != NULL;
}

static void fixture_free(InterpFixture *f) {
    if (f->interp) {
        lira_interp_free(f->interp);
    }
    if (f->out) {
        fclose(f->out);
    }
    lira_arena_free(&f->arena);
}

static char *read_tmp_file(FILE *file) {
    long size;
    char *buffer;
    size_t read;
    fflush(file);
    size = ftell(file);
    if (size < 0) {
        return NULL;
    }
    rewind(file);
    buffer = (char *)malloc((size_t)size + 1u);
    if (!buffer) {
        return NULL;
    }
    read = fread(buffer, 1u, (size_t)size, file);
    buffer[read] = '\0';
    return buffer;
}

static int run_checked(InterpFixture *f, const char *src) {
    LiraBlock *chunk = lira_parse(src, "<gc>", &f->arena, &f->error);
    if (!chunk) {
        fprintf(stderr, "  parse error at %d:%d: %s\n  source: %s\n",
                f->error.line, f->error.column, f->error.message, src);
        return 0;
    }
    if (!lira_interp_run(f->interp, chunk, &f->error)) {
        fprintf(stderr, "  runtime error at %d:%d: %s\n  source: %s\n",
                f->error.line, f->error.column, f->error.message, src);
        return 0;
    }
    return 1;
}

#define RUN_OK(f, src)            \
    do {                          \
        if (!run_checked((f), (src))) { \
            CHECK(0);             \
            return;               \
        }                         \
    } while (0)

static void test_gc_collects_garbage(void) {
    InterpFixture f;
    LiraInterpreter *interp;
    size_t base_objects;
    size_t base_bytes;

    if (!fixture_init(&f)) {
        CHECK(0);
        return;
    }
    interp = f.interp;
    lira_interp_collect_garbage(interp);
    base_objects = lira_interp_live_objects(interp);
    base_bytes = lira_interp_gc_bytes(interp);
    CHECK(base_objects >= 1u);
    CHECK(base_bytes > 0u);

    RUN_OK(&f,
           "local t = {1, 2, {3}, name = 'abc'}\n"
           "local s = 'x' .. 'y'\n"
           "t = nil\n"
           "s = nil\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects);
    CHECK(lira_interp_gc_bytes(interp) == base_bytes);

    /* Automatic collection keeps allocations bounded during the loop. */
    RUN_OK(&f,
           "local i = 0\n"
           "while i < 5000 do\n"
           "  local t = {i, 'garbage_' .. i, {i * 2}}\n"
           "  local s = 'a' .. i .. 'b' .. i .. 'c'\n"
           "  i = i + 1\n"
           "end\n");
    CHECK(lira_interp_gc_bytes(interp) < (size_t)128u * 1024u);
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects);
    CHECK(lira_interp_gc_bytes(interp) == base_bytes);

    fixture_free(&f);
}

static void test_gc_cycles_and_globals(void) {
    InterpFixture f;
    LiraInterpreter *interp;
    size_t base_objects;
    char *output;

    if (!fixture_init(&f)) {
        CHECK(0);
        return;
    }
    interp = f.interp;
    RUN_OK(&f, "a = nil b = nil cycle = nil\n");
    lira_interp_collect_garbage(interp);
    base_objects = lira_interp_live_objects(interp);

    /* A reachable self-cycle survives, then is collected when unreferenced. */
    RUN_OK(&f, "cycle = {} cycle[1] = cycle\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects + 1u);
    RUN_OK(&f, "cycle = nil\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects);

    /* Two-table cycle reachable only through globals. */
    RUN_OK(&f, "a = {} b = {} a[1] = b b[1] = a\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects + 2u);
    RUN_OK(&f, "a = nil b = nil\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects);

    /* A closure, its environment and upvalue survive a collection and keep
     * working on the next run of the same interpreter. */
    RUN_OK(&f,
           "function make_counter(start)\n"
           "  local n = start\n"
           "  return function() n = n + 1 return n end\n"
           "end\n"
           "tick = make_counter(10)\n"
           "print(tick())\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) > base_objects);
    RUN_OK(&f, "print(tick(), tick())\n");
    output = read_tmp_file(f.out);
    CHECK_STR_EQ(output ? output : "", "11\n12\t13\n");
    free(output);

    RUN_OK(&f, "tick = nil make_counter = nil\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects);

    fixture_free(&f);
}

static void test_gc_closures_and_calls(void) {
    InterpFixture f;
    LiraInterpreter *interp;
    size_t base_objects;
    size_t base_bytes;

    if (!fixture_init(&f)) {
        CHECK(0);
        return;
    }
    interp = f.interp;
    lira_interp_collect_garbage(interp);
    base_objects = lira_interp_live_objects(interp);
    base_bytes = lira_interp_gc_bytes(interp);

    RUN_OK(&f,
           "local function cat3(a, b, c) return a .. b .. c end\n"
           "local function make()\n"
           "  local x = 'garbage'\n"
           "  return function() return x end\n"
           "end\n"
           "local i = 0\n"
           "while i < 3000 do\n"
           "  local f = make()\n"
           "  local s = f()\n"
           "  local joined = cat3('a' .. i, 'b' .. i, 'c' .. i)\n"
           "  i = i + 1\n"
           "end\n");
    CHECK(lira_interp_gc_bytes(interp) < (size_t)128u * 1024u);
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_live_objects(interp) == base_objects);
    CHECK(lira_interp_gc_bytes(interp) == base_bytes);

    fixture_free(&f);
}

/* A table that keeps gaining and losing string keys must not keep growing:
 * a rehash is sized by the live keys, not by every key ever stored. */
static void test_gc_table_churn(void) {
    InterpFixture f;
    LiraInterpreter *interp;

    if (!fixture_init(&f)) {
        CHECK(0);
        return;
    }
    interp = f.interp;

    RUN_OK(&f,
           "kept = {}\n"
           "kept['a' .. 'b'] = 'stays'\n"
           "for i = 1, 20000 do\n"
           "  kept['k' .. i] = i\n"
           "  kept['k' .. i] = nil\n"
           "end\n");
    lira_interp_collect_garbage(interp);
    CHECK(lira_interp_gc_bytes(interp) < (size_t)64u * 1024u);

    /* A string built again after collections is still the same key. */
    RUN_OK(&f, "assert(kept['a' .. 'b'] == 'stays' and kept.ab == 'stays')\n");

    fixture_free(&f);
}

/* A metatable reachable only through its table survives collections, and so
 * do metamethods that allocate while the operands are live. */
static void test_gc_metatables(void) {
    InterpFixture f;

    if (!fixture_init(&f)) {
        CHECK(0);
        return;
    }
    RUN_OK(&f,
           "kept = setmetatable({}, {__index = {greet = 'hi' .. '!'},\n"
           "  __add = function(a, b) return {'x' .. 'y'} end,\n"
           "  __newindex = function(t, k, v) rawset(t, k, {v}) end})\n");
    lira_interp_collect_garbage(f.interp);
    RUN_OK(&f,
           "for i = 1, 2000 do\n"
           "  local made = kept + i\n"
           "  assert(made[1] == 'xy' and kept.greet == 'hi!')\n"
           "  kept['k' .. i] = 'v' .. i\n"
           "  assert(kept['k' .. i][1] == 'v' .. i)\n"
           "  kept['k' .. i] = nil\n"
           "end\n");
    fixture_free(&f);
}

/* A class keeps its parent, defaults and constructor alive, and allocations
 * in the middle of a construction lose nothing. */
static void test_gc_classes(void) {
    InterpFixture f;

    if (!fixture_init(&f)) {
        CHECK(0);
        return;
    }
    RUN_OK(&f,
           "do\n"
           "  local class Base\n"
           "    name = 'b' .. 'ase'\n"
           "    function hello() return 'hi ' .. self.name end\n"
           "    function __add(n) return {self.name .. n} end\n"
           "  end\n"
           "  local class Mid : Base\n"
           "    kind = 'm' .. 'id'\n"
           "    size = 3\n"
           "  end\n"
           "  local class Lit : Base\n"
           "    word = 'a literal longer than the forty bytes of short strings'\n"
           "    n = 2\n"
           "  end\n"
           "  class Lit2 : Lit other = 'x' end\n"
           "  local class Kid : Mid\n"
           "    list = {'x' .. 'y'}\n"
           "    function init(n) self.n = 'n' .. n end\n"
           "  end\n"
           "  kept = Kid\n"
           "end\n");
    lira_interp_collect_garbage(f.interp);
    RUN_OK(&f,
           "for i = 1, 2000 do\n"
           "  local o = kept(i)\n"
           "  assert(o.n == 'n' .. i and o.list[1] == 'xy')\n"
           "  assert(o.kind == 'mid' and o.size == 3)\n"
           "  local l = Lit2()\n"
           "  assert(#l.word > 40 and l.n == 2 and l.other == 'x')\n"
           "  assert(o:hello() == 'hi base' and (o + 1)[1] == 'base1')\n"
           "  getmetatable(o).init = i % 2 == 0 and function(s, n)\n"
           "    kept.init = nil\n"
           "    for j = 1, 3 do local t = {n .. j} end\n"
           "    s.n = 'n' .. n\n"
           "  end or function(s, n) s.n = 'n' .. n end\n"
           "end\n");
    fixture_free(&f);
}

int main(void) {
    test_direct_table_api();
    test_direct_gc_and_marking();
    test_gc_collects_garbage();
    test_gc_cycles_and_globals();
    test_gc_closures_and_calls();
    test_gc_table_churn();
    test_gc_metatables();
    test_gc_classes();
    return test_summary("test_gc");
}
