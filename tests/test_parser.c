#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "ast.h"
#include "parser.h"
#include "test_util.h"

static LiraBlock *parse_ok(const char *src, LiraArena *arena) {
    LiraError error;
    lira_error_clear(&error);
    LiraBlock *chunk = lira_parse(src, "<test>", arena, &error);
    if (!chunk) {
        tests_run++;
        tests_failed++;
        fprintf(stderr, "FAIL: unexpected parse error at %d:%d: %s\n--- source ---\n%s\n",
                error.line, error.column, error.message, src);
    }
    return chunk;
}

static char *dump_to_string(const LiraBlock *chunk) {
    FILE *file = tmpfile();
    if (!file) {
        fprintf(stderr, "cannot create temporary file\n");
        exit(1);
    }
    lira_ast_dump_chunk(chunk, file);
    fflush(file);
    long size = ftell(file);
    if (size < 0) {
        fclose(file);
        return NULL;
    }
    rewind(file);
    char *buffer = (char *)malloc((size_t)size + 1u);
    if (!buffer) {
        fclose(file);
        return NULL;
    }
    size_t read = fread(buffer, 1u, (size_t)size, file);
    buffer[read] = '\0';
    fclose(file);
    return buffer;
}

static void expect_chunk_dump(const char *src, const char *expected) {
    LiraArena arena;
    lira_arena_init(&arena);
    LiraBlock *chunk = parse_ok(src, &arena);
    if (chunk) {
        char *actual = dump_to_string(chunk);
        CHECK_STR_EQ(actual, expected);
        free(actual);
    }
    lira_arena_free(&arena);
}

static void expect_expr_dump(const char *expr_src, const char *expected_expr) {
    size_t src_size = strlen(expr_src) + 16u;
    char *src = (char *)malloc(src_size);
    sprintf(src, "return %s", expr_src);

    size_t expected_size = strlen(expected_expr) + 64u;
    char *expected = (char *)malloc(expected_size);
    sprintf(expected, "(chunk\n  (return (values %s))\n)\n", expected_expr);

    expect_chunk_dump(src, expected);
    free(src);
    free(expected);
}

static void expect_parse_error(const char *src, int line, int column,
                               const char *needle) {
    LiraArena arena;
    lira_arena_init(&arena);
    LiraError error;
    lira_error_clear(&error);
    LiraBlock *chunk = lira_parse(src, "<test>", &arena, &error);
    CHECK(chunk == NULL);
    if (chunk) {
        fprintf(stderr, "  expected a parse error for: [%s]\n", src);
    } else {
        CHECK(error.line == line);
        CHECK(error.column == column);
        CHECK(strstr(error.message, needle) != NULL);
        if (error.line != line || error.column != column ||
            strstr(error.message, needle) == NULL) {
            fprintf(stderr, "  for [%s] got %d:%d: %s (expected %d:%d containing \"%s\")\n",
                    src, error.line, error.column, error.message, line, column,
                    needle);
        }
    }
    lira_arena_free(&arena);
}

static void test_expression_precedence(void) {
    expect_expr_dump("1 + 2 * 3",
                     "(binary + (number 1) (binary * (number 2) (number 3)))");
    expect_expr_dump("(1 + 2) * 3",
                     "(binary * (paren (binary + (number 1) (number 2))) (number 3))");
    expect_expr_dump("2 ^ 3 ^ 2",
                     "(binary ^ (number 2) (binary ^ (number 3) (number 2)))");
    expect_expr_dump("-2 ^ 2",
                     "(unary - (binary ^ (number 2) (number 2)))");
    expect_expr_dump("2 ^ -3",
                     "(binary ^ (number 2) (unary - (number 3)))");
    expect_expr_dump("1 + 2 .. 3 * 4",
                     "(binary .. (binary + (number 1) (number 2)) (binary * (number 3) (number 4)))");
    expect_expr_dump("a .. b .. c",
                     "(binary .. (name a) (binary .. (name b) (name c)))");
    expect_expr_dump("not a == b and c or d",
                     "(binary or (binary and (binary == (unary not (name a)) (name b)) (name c)) (name d))");
    expect_expr_dump("#t + -x",
                     "(binary + (unary # (name t)) (unary - (name x)))");
    expect_expr_dump("- -x", "(unary - (unary - (name x)))");
    expect_expr_dump("1 - 2 - 3",
                     "(binary - (binary - (number 1) (number 2)) (number 3))");
    expect_expr_dump("a .. b < c .. d",
                     "(binary < (binary .. (name a) (name b)) (binary .. (name c) (name d)))");
    expect_expr_dump("#\"x\" .. \"y\"",
                     "(binary .. (unary # (string \"x\")) (string \"y\"))");
    expect_expr_dump("a ~= b", "(binary ~= (name a) (name b))");
    expect_expr_dump("a <= b", "(binary <= (name a) (name b))");
    expect_expr_dump("a >= b", "(binary >= (name a) (name b))");
    expect_expr_dump("a // b % c",
                     "(binary % (binary // (name a) (name b)) (name c))");
}

static void test_literals(void) {
    expect_expr_dump("nil", "(nil)");
    expect_expr_dump("true", "(boolean true)");
    expect_expr_dump("false", "(boolean false)");
    expect_expr_dump("\"hi\\n\"", "(string \"hi\\n\")");
    expect_expr_dump("'\\x41'", "(string \"A\")");
    expect_expr_dump("0xFF", "(number 255)");
    expect_expr_dump("1.5e2", "(number 150)");
    expect_expr_dump("...", "(vararg)");
    expect_expr_dump("[[long\ntext]]", "(string \"long\\ntext\")");
}

static void test_tables_calls_and_suffixes(void) {
    expect_expr_dump("{}", "(table)");
    expect_expr_dump("{1, 2, x = 3, [k] = 4, [\"y\"] = 5;}",
                     "(table (array (number 1)) (array (number 2)) (named x (number 3)) (indexed (name k) (number 4)) (indexed (string \"y\") (number 5)))");
    expect_expr_dump("{a = 1,}",
                     "(table (named a (number 1)))");
    expect_expr_dump("t.a[1]:foo(2, \"x\").b(3)",
                     "(call (index (method-call (index (index (name t) (string \"a\")) (number 1)) :foo (args (number 2) (string \"x\"))) (string \"b\")) (args (number 3)))");
    expect_expr_dump("f \"x\"", "(call (name f) (args (string \"x\")))");
    expect_expr_dump("f{1}", "(call (name f) (args (table (array (number 1)))))");
    expect_expr_dump("(f)(x)", "(call (paren (name f)) (args (name x)))");
    expect_expr_dump("f()", "(call (name f) (args))");
    expect_expr_dump("t:m()", "(method-call (name t) :m (args))");
    expect_expr_dump("a.b.c", "(index (index (name a) (string \"b\")) (string \"c\"))");
    expect_expr_dump("f()()", "(call (call (name f) (args)) (args))");
}

static void test_simple_statements(void) {
    expect_chunk_dump(
        "local x, y = 1, 2\n"
        "local z\n"
        "x = x + 1\n"
        "t.k, t[1] = \"v\", nil\n"
        "print(x, \"ok\")\n",
        "(chunk\n"
        "  (local (names x y) (values (number 1) (number 2)))\n"
        "  (local (names z) (values))\n"
        "  (assign (targets (name x)) (values (binary + (name x) (number 1))))\n"
        "  (assign (targets (index (name t) (string \"k\")) (index (name t) (number 1))) (values (string \"v\") (nil)))\n"
        "  (call (name print) (args (name x) (string \"ok\")))\n"
        ")\n");
}

static void test_control_flow(void) {
    expect_chunk_dump(
        "if x > 0 then\n"
        "  y = 1\n"
        "elseif x < 0 then\n"
        "  y = -1\n"
        "else\n"
        "  y = 0\n"
        "end\n",
        "(chunk\n"
        "  (if (binary > (name x) (number 0))\n"
        "    (then\n"
        "      (assign (targets (name y)) (values (number 1)))\n"
        "    )\n"
        "    (elseif (binary < (name x) (number 0))\n"
        "      (then\n"
        "        (assign (targets (name y)) (values (unary - (number 1))))\n"
        "      )\n"
        "    )\n"
        "    (else\n"
        "      (assign (targets (name y)) (values (number 0)))\n"
        "    )\n"
        "  )\n"
        ")\n");

    expect_chunk_dump(
        "while x < 10 do\n"
        "  x = x + 1\n"
        "  if x == 5 then break end\n"
        "end\n"
        "repeat\n"
        "  x = x - 1\n"
        "until x == 0\n"
        "do\n"
        "  local t = {a = 1}\n"
        "end\n",
        "(chunk\n"
        "  (while (binary < (name x) (number 10))\n"
        "    (body\n"
        "      (assign (targets (name x)) (values (binary + (name x) (number 1))))\n"
        "      (if (binary == (name x) (number 5))\n"
        "        (then\n"
        "          (break)\n"
        "        )\n"
        "      )\n"
        "    )\n"
        "  )\n"
        "  (repeat\n"
        "    (assign (targets (name x)) (values (binary - (name x) (number 1))))\n"
        "    (until (binary == (name x) (number 0)))\n"
        "  )\n"
        "  (do\n"
        "    (local (names t) (values (table (named a (number 1)))))\n"
        "  )\n"
        ")\n");

    expect_chunk_dump(
        "if a then elseif b then x = 1 end\n",
        "(chunk\n"
        "  (if (name a)\n"
        "    (then)\n"
        "    (elseif (name b)\n"
        "      (then\n"
        "        (assign (targets (name x)) (values (number 1)))\n"
        "      )\n"
        "    )\n"
        "  )\n"
        ")\n");
}

static void test_loops(void) {
    expect_chunk_dump(
        "for i = 1, 10, 2 do\n"
        "  print(i)\n"
        "end\n"
        "for j = 1, 3 do\n"
        "end\n"
        "for k, v in pairs(t), next do\n"
        "  print(k, v)\n"
        "end\n",
        "(chunk\n"
        "  (for i (start (number 1)) (limit (number 10)) (step (number 2))\n"
        "    (body\n"
        "      (call (name print) (args (name i)))\n"
        "    )\n"
        "  )\n"
        "  (for j (start (number 1)) (limit (number 3)) (step (number 1))\n"
        "    (body)\n"
        "  )\n"
        "  (for-in (names k v) (iter (call (name pairs) (args (name t))) (name next))\n"
        "    (body\n"
        "      (call (name print) (args (name k) (name v)))\n"
        "    )\n"
        "  )\n"
        ")\n");

    LiraArena arena;
    lira_arena_init(&arena);
    LiraBlock *chunk = parse_ok("for i = 1, 3 do end", &arena);
    CHECK(chunk != NULL);
    if (chunk && chunk->statements) {
        LiraStmt *stmt = chunk->statements->stmt;
        CHECK(stmt->kind == LIRA_STMT_NUM_FOR);
        CHECK(stmt->as.num_for.step != NULL);
        CHECK(stmt->as.num_for.step->kind == LIRA_EXPR_NUMBER);
        CHECK(stmt->as.num_for.step->as.number == 1.0);
    }
    lira_arena_free(&arena);
}

static void test_functions(void) {
    expect_chunk_dump(
        "local function fib(n)\n"
        "  if n < 2 then return n end\n"
        "  return fib(n - 1) + fib(n - 2)\n"
        "end\n"
        "function math.max(a, b, ...)\n"
        "  return a\n"
        "end\n"
        "function obj:method(x)\n"
        "  return self, x\n"
        "end\n"
        "local f = function(a) return a * 2 end\n",
        "(chunk\n"
        "  (local-function fib (params n) (vararg no)\n"
        "    (body\n"
        "      (if (binary < (name n) (number 2))\n"
        "        (then\n"
        "          (return (values (name n)))\n"
        "        )\n"
        "      )\n"
        "      (return (values (binary + (call (name fib) (args (binary - (name n) (number 1)))) (call (name fib) (args (binary - (name n) (number 2)))))))\n"
        "    )\n"
        "  )\n"
        "  (function math.max (params a b) (vararg yes)\n"
        "    (body\n"
        "      (return (values (name a)))\n"
        "    )\n"
        "  )\n"
        "  (function obj:method (params self x) (vararg no)\n"
        "    (body\n"
        "      (return (values (name self) (name x)))\n"
        "    )\n"
        "  )\n"
        "  (local (names f) (values (function (params a) (vararg no) (block (return (values (binary * (name a) (number 2))))))))\n"
        ")\n");

    LiraArena arena;
    lira_arena_init(&arena);
    LiraBlock *chunk = parse_ok("function obj:m(x) return self, x end", &arena);
    CHECK(chunk != NULL);
    if (chunk && chunk->statements) {
        LiraStmt *stmt = chunk->statements->stmt;
        CHECK(stmt->kind == LIRA_STMT_FUNCTION);
        CHECK(stmt->as.function_stmt.is_method == 1);
        LiraNameList *p0 = stmt->as.function_stmt.function->params;
        CHECK(p0 != NULL && strcmp(p0->name, "self") == 0);
        CHECK(p0 != NULL && p0->next != NULL && strcmp(p0->next->name, "x") == 0);
        CHECK(stmt->as.function_stmt.path != NULL);
        CHECK(stmt->as.function_stmt.path->next != NULL);
        CHECK(strcmp(stmt->as.function_stmt.path->next->name, "m") == 0);
    }
    lira_arena_free(&arena);
}

static void test_empty_and_misc(void) {
    expect_chunk_dump("", "(chunk)\n");
    expect_chunk_dump(";;;", "(chunk)\n");
    expect_chunk_dump("return", "(chunk\n  (return (values))\n)\n");
    expect_chunk_dump("return 1;", "(chunk\n  (return (values (number 1)))\n)\n");
    expect_chunk_dump("do end", "(chunk\n  (do)\n)\n");
    expect_chunk_dump("while true do end",
                      "(chunk\n"
                      "  (while (boolean true)\n"
                      "    (body)\n"
                      "  )\n"
                      ")\n");
    expect_chunk_dump("x = 1; y = 2;",
                      "(chunk\n"
                      "  (assign (targets (name x)) (values (number 1)))\n"
                      "  (assign (targets (name y)) (values (number 2)))\n"
                      ")\n");
    expect_chunk_dump("local f = function() end",
                      "(chunk\n"
                      "  (local (names f) (values (function (params) (vararg no) (block))))\n"
                      ")\n");
}

static void test_classes(void) {
    expect_chunk_dump(
        "class A : m.B hp = 1 function f(n) end end",
        "(chunk\n  (class A (parent (index (name m) (string \"B\"))) "
        "(field hp (number 1)) (method f (params self n) (vararg no) "
        "(block)))\n)\n");
    expect_parse_error("class A x end", 1, 9, "expected 'function', a field");
    expect_parse_error("class A function f(self) end end", 1, 18,
                       "methods receive 'self' automatically");
    expect_parse_error("class A function __index(k) end end", 1, 18,
                       "a class manages '__index' itself");
    expect_parse_error("class A __len = 1 end", 1, 9,
                       "declare metamethods with 'function'");
    expect_parse_error("class A x = 1 function x() end end", 1, 15,
                       "declared twice");
    expect_parse_error("class A : 1 end", 1, 11, "expected parent class name");
    expect_parse_error("class A", 1, 8, "class body");
}

static void test_parse_errors(void) {
    expect_parse_error("local = 1", 1, 7, "expected identifier");
    expect_parse_error("if true then\n  x = 1", 2, 8, "expected 'end'");
    expect_parse_error("(a) = 1", 1, 1, "invalid assignment target");
    expect_parse_error("f() = 1", 1, 2, "invalid assignment target");
    expect_parse_error("return 1 x = 2", 1, 10, "return must be the last statement");
    expect_parse_error("return 1; x = 2", 1, 11, "return must be the last statement");
    expect_parse_error("local x = ", 1, 11, "expected expression");
    expect_parse_error("for i = 1 do end", 1, 11, "expected ','");
    expect_parse_error("for i = 1, 2", 1, 13, "expected 'do'");
    expect_parse_error("function f(a,) end", 1, 14, "expected parameter name");
    expect_parse_error("x + 1 = 2", 1, 3, "expected '=' or a function call");
    expect_parse_error("end", 1, 1, "expected end of file");
    expect_parse_error("if true then else", 1, 18, "expected 'end'");
    expect_parse_error("local s = \"abc", 1, 11, "unfinished string");
    expect_parse_error("--[[ nope", 1, 1, "unfinished long comment");
    expect_parse_error("local t = {1, 2", 1, 16, "expected '}'");
    expect_parse_error("a, = 1", 1, 4, "expected identifier or '('");
    expect_parse_error("repeat x = 1", 1, 13, "expected 'until'");
    expect_parse_error("local function f( end", 1, 19, "expected parameter name");
    expect_parse_error("return 1\nreturn 2", 2, 1, "return must be the last statement");
    expect_parse_error("local x = a & b", 1, 13, "bitwise operators are not supported");
    expect_parse_error("local x = a << b", 1, 13, "bitwise operators are not supported");
}

static char *repeat_text(const char *prefix, const char *unit, size_t count,
                         const char *middle, const char *closer,
                         const char *suffix) {
    size_t size = strlen(prefix) + count * (strlen(unit) + strlen(closer)) +
                  strlen(middle) + strlen(suffix) + 1u;
    char *text = (char *)malloc(size);
    if (!text) {
        return NULL;
    }
    /* memcpy, not strcat: strcat rescans and makes this quadratic. */
    char *at = text;
    size_t n = strlen(prefix);
    memcpy(at, prefix, n);
    at += n;
    n = strlen(unit);
    for (size_t i = 0; i < count; i++, at += n) {
        memcpy(at, unit, n);
    }
    n = strlen(middle);
    memcpy(at, middle, n);
    at += n;
    n = strlen(closer);
    for (size_t i = 0; i < count; i++, at += n) {
        memcpy(at, closer, n);
    }
    strcpy(at, suffix);
    return text;
}

static void expect_nesting_error(const char *prefix, const char *unit,
                                 size_t count, const char *middle,
                                 const char *closer, const char *suffix) {
    char *src = repeat_text(prefix, unit, count, middle, closer, suffix);
    LiraArena arena;
    LiraError error;
    CHECK(src != NULL);
    if (!src) {
        return;
    }
    lira_arena_init(&arena);
    lira_error_clear(&error);
    CHECK(lira_parse(src, "<test>", &arena, &error) == NULL);
    CHECK(strstr(error.message, "too many nested levels") != NULL);
    lira_arena_free(&arena);
    free(src);
}

static void test_nesting_limit(void) {
    /* Regression: hostile nesting used to overflow the C stack. */
    expect_nesting_error("return ", "(", 100000u, "1", ")", "");
    expect_nesting_error("return ", "{", 100000u, "", "}", "");
    expect_nesting_error("return ", "- ", 100000u, "1", "", "");
    expect_nesting_error("return ", "not ", 100000u, "1", "", "");
    expect_nesting_error("return ", "2^", 100000u, "2", "", "");
    expect_nesting_error("return ", "1+", 100000u, "1", "", "");
    expect_nesting_error("return t", ".a", 100000u, "", "", "");
    expect_nesting_error("f", "()", 100000u, "", "", "");
    expect_nesting_error("", "do ", 100000u, "", "end ", "");
    expect_nesting_error("", "local f = function() ", 50000u, "", "end ", "");

    {
        char *src = repeat_text("return ", "(", 150u, "1", ")", "");
        LiraArena arena;
        lira_arena_init(&arena);
        CHECK(src != NULL);
        if (src) {
            CHECK(parse_ok(src, &arena) != NULL);
        }
        lira_arena_free(&arena);
        free(src);
    }
}

int main(void) {
    test_expression_precedence();
    test_literals();
    test_tables_calls_and_suffixes();
    test_simple_statements();
    test_control_flow();
    test_loops();
    test_functions();
    test_empty_and_misc();
    test_classes();
    test_parse_errors();
    test_nesting_limit();
    return test_summary("test_parser");
}
