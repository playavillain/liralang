#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "interp.h"
#include "jit.h"
#include "object.h"
#include "parser.h"
#include "test_util.h"
#include "value.h"

typedef struct {
    int parsed;
    int ok;
    LiraError error;
    char *output;
} RunResult;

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

/* Every test runs three times: VM only, VM with every function compiled on
 * entry, and the tree-walker. */
static LiraExecMode test_mode = LIRA_EXEC_VM;
static int test_jit = 0;

static void configure(LiraInterpreter *interp) {
    lira_interp_set_mode(interp, test_mode);
    lira_interp_set_jit(interp, test_jit, 0);
}

static RunResult run_source(const char *src) {
    RunResult result;
    LiraArena arena;
    LiraError error;
    LiraBlock *chunk;
    FILE *tmp;
    LiraInterpreter *interp;

    memset(&result, 0, sizeof result);
    lira_arena_init(&arena);
    lira_error_clear(&error);
    chunk = lira_parse(src, "<test>", &arena, &error);
    if (!chunk) {
        result.parsed = 0;
        result.error = error;
        lira_arena_free(&arena);
        return result;
    }
    result.parsed = 1;

    tmp = tmpfile();
    if (!tmp) {
        fprintf(stderr, "FAIL: cannot create temporary file\n");
        tests_run++;
        tests_failed++;
        lira_arena_free(&arena);
        return result;
    }
    interp = lira_interp_new(&arena, tmp);
    if (!interp) {
        fprintf(stderr, "FAIL: cannot create interpreter\n");
        tests_run++;
        tests_failed++;
        fclose(tmp);
        lira_arena_free(&arena);
        return result;
    }
    configure(interp);
    result.ok = lira_interp_run(interp, chunk, &error);
    result.error = error;
    lira_interp_free(interp);
    result.output = read_tmp_file(tmp);
    fclose(tmp);
    lira_arena_free(&arena);
    return result;
}

static void expect_output(const char *src, const char *expected) {
    RunResult r = run_source(src);
    CHECK(r.parsed);
    if (!r.parsed) {
        fprintf(stderr, "  unexpected parse error at %d:%d: %s\n  source: %s\n",
                r.error.line, r.error.column, r.error.message, src);
        free(r.output);
        return;
    }
    CHECK(r.ok);
    if (!r.ok) {
        fprintf(stderr, "  unexpected runtime error at %d:%d: %s\n  source: %s\n",
                r.error.line, r.error.column, r.error.message, src);
        free(r.output);
        return;
    }
    CHECK_STR_EQ(r.output ? r.output : "", expected);
    free(r.output);
}

static void expect_error(const char *src, int line, int column,
                         const char *needle) {
    RunResult r = run_source(src);
    CHECK(r.parsed);
    if (!r.parsed) {
        fprintf(stderr, "  unexpected parse error at %d:%d: %s\n  source: %s\n",
                r.error.line, r.error.column, r.error.message, src);
        free(r.output);
        return;
    }
    CHECK(!r.ok);
    if (r.ok) {
        fprintf(stderr, "  expected error for [%s], but output was [%s]\n", src,
                r.output ? r.output : "");
        free(r.output);
        return;
    }
    CHECK(r.error.line == line);
    CHECK(r.error.column == column);
    CHECK(strstr(r.error.message, needle) != NULL);
    if (r.error.line != line || r.error.column != column ||
        strstr(r.error.message, needle) == NULL) {
        fprintf(stderr,
                "  for [%s] got %d:%d: %s (expected %d:%d containing \"%s\")\n",
                src, r.error.line, r.error.column, r.error.message, line,
                column, needle);
    }
    free(r.output);
}

static void check_format(LiraValue value, const char *expected,
                         size_t expected_length) {
    char buffer[128];
    const char *data = NULL;
    size_t length = 0;
    CHECK(lira_value_format(&value, buffer, sizeof buffer, &data, &length));
    CHECK(length == expected_length);
    CHECK(length == expected_length &&
          memcmp(data, expected, expected_length) == 0);
}

static LiraValue S(LiraGCState *gc, const char *data, size_t length) {
    return lira_value_string(lira_string_new(gc, data, length));
}

static void test_value_api(void) {
    LiraGCState gc;
    LiraValue nil = lira_value_nil();
    LiraValue zero = lira_value_number(0.0);
    LiraValue nan_value;
    LiraValue str_a, str_a2, str_c, empty, long_a, long_b;
    char long_text[LIRA_SHORT_STRING + 20u];
    double zero_double = 0.0;

    lira_gc_init(&gc, NULL, NULL);
    str_a = S(&gc, "a\0b", 3);
    str_a2 = S(&gc, "a\0b", 3);
    str_c = S(&gc, "a\0c", 3);
    empty = S(&gc, "", 0);
    memset(long_text, 'x', sizeof long_text);
    long_a = S(&gc, long_text, sizeof long_text);
    long_b = S(&gc, long_text, sizeof long_text);

    CHECK(nil.type == LIRA_VAL_NIL);
    CHECK(!lira_value_is_truthy(nil));
    CHECK(!lira_value_is_truthy(lira_value_bool(0)));
    CHECK(lira_value_is_truthy(lira_value_bool(1)));
    CHECK(lira_value_is_truthy(zero));
    CHECK(lira_value_is_truthy(empty));

    CHECK(strcmp(lira_value_type_name(LIRA_VAL_NIL), "nil") == 0);
    CHECK(strcmp(lira_value_type_name(LIRA_VAL_BOOL), "boolean") == 0);
    CHECK(strcmp(lira_value_type_name(LIRA_VAL_NUMBER), "number") == 0);
    CHECK(strcmp(lira_value_type_name(LIRA_VAL_STRING), "string") == 0);
    CHECK(strcmp(lira_value_type_name(LIRA_VAL_TABLE), "table") == 0);
    CHECK(strcmp(lira_value_type_name(LIRA_VAL_CLOSURE), "function") == 0);
    CHECK(strcmp(lira_value_type_name(LIRA_VAL_NATIVE), "function") == 0);

    CHECK(lira_value_equal(nil, lira_value_nil()));
    CHECK(!lira_value_equal(nil, zero));
    CHECK(lira_value_equal(lira_value_bool(1), lira_value_bool(2)));
    CHECK(!lira_value_equal(lira_value_bool(1), zero));
    CHECK(lira_value_equal(zero, lira_value_number(-0.0)));
    CHECK(str_a.as.string == str_a2.as.string);
    CHECK(long_a.as.string != long_b.as.string);
    CHECK(lira_value_equal(long_a, long_b));
    CHECK(lira_value_equal(str_a, str_a2));
    CHECK(!lira_value_equal(str_a, str_c));
    CHECK(!lira_value_equal(str_a, S(&gc, "a", 1)));
    CHECK(lira_value_equal(empty, S(&gc, NULL, 0)));
    nan_value = lira_value_number(zero_double / zero_double);
    CHECK(!lira_value_equal(nan_value, nan_value));

    check_format(nil, "nil", 3);
    check_format(lira_value_bool(1), "true", 4);
    check_format(lira_value_bool(0), "false", 5);
    check_format(lira_value_number(42.0), "42", 2);
    check_format(lira_value_number(-0.5), "-0.5", 4);
    check_format(str_a, "a\0b", 3);
    lira_gc_free_all(&gc);
}

static void test_print_and_numbers(void) {
    expect_output("print()", "\n");
    expect_output("print(\"hello\")", "hello\n");
    expect_output("print(1, true, false, nil, \"x\")",
                  "1\ttrue\tfalse\tnil\tx\n");
    expect_output(
        "print(1 + 2 * 3, (1 + 2) * 3, 2 ^ 3 ^ 2, -2 ^ 2, 7 / 2, 7 // 2, 7 % 3)",
        "7\t9\t512\t-4\t3.5\t3\t1\n");
    expect_output("print(0.1 + 0.2, 1e20, 1 / 3)",
                  "0.3\t1e+20\t0.33333333333333\n");
    expect_output(
        "print(\"line1\\nline2\", \"a\\tb\", \"\", \"\\\\\")",
        "line1\nline2\ta\tb\t\t\\\n");
    expect_output("print(print)", "function: print\n");
}

static void test_arithmetic_and_logic(void) {
    expect_output(
        "print(-5 // 3, -5 % 3, 5 // -3, 5 % -3, -5 // -3, -5 % -3)\n"
        "print(2 ^ 10, 10 / 4, 10 % 4, -(2 + 3), 2 ^ -1)\n",
        "-2\t1\t-2\t-1\t1\t-2\n"
        "1024\t2.5\t2\t-5\t0.5\n");
    expect_output(
        "local zero = 0\n"
        "local nan = zero / zero\n"
        "print(nan == nan, nan ~= nan, 0 == -0, 1 / 0 > 0, -1 / 0 < 0)\n",
        "false\ttrue\ttrue\ttrue\ttrue\n");
    expect_output(
        "print(1 == 1, 1 ~= 2, 1 == \"1\", nil == nil, true == true, "
        "true == 1, \"a\" == \"a\", \"a\" == \"b\")\n"
        "print(\"a\\0b\" == \"a\\0b\", \"a\\0b\" == \"a\\0c\")\n"
        "print(1 < 2, 2 <= 2, 3 > 4, 4 >= 4, \"a\" < \"b\", "
        "\"abc\" < \"abd\", \"Z\" < \"a\", \"abc\" <= \"abc\")\n",
        "true\ttrue\tfalse\ttrue\ttrue\tfalse\ttrue\tfalse\n"
        "true\tfalse\n"
        "true\ttrue\tfalse\ttrue\ttrue\ttrue\ttrue\ttrue\n");
    expect_output(
        "print(nil and 1, false and 1, 0 and 2, nil or 5, false or 6, "
        "0 or 7, (\"\" or 8) == \"\", (\"\" and 3) == 3)\n"
        "print(not nil, not false, not 0, not \"\", not not nil, not 1)\n"
        "print(false and boom(), true or boom(), 1 and \"ok\", "
        "nil or \"fallback\")\n",
        "nil\tfalse\t2\t5\t6\t0\ttrue\ttrue\n"
        "true\ttrue\tfalse\tfalse\tfalse\tfalse\n"
        "false\ttrue\tok\tfallback\n");
    expect_error("print(true and boom())", 1, 20,
                 "attempt to call a nil value");
    expect_error("print(false or boom())", 1, 20,
                 "attempt to call a nil value");
    expect_output("print(print == print, print == print, print ~= nil)",
                  "true\ttrue\ttrue\n");
}

static void test_scopes_and_assignment(void) {
    expect_output(
        "x = 10\n"
        "local x = 1\n"
        "print(x)\n"
        "do\n"
        "  local x = 2\n"
        "  print(x)\n"
        "  x = x + 1\n"
        "  print(x)\n"
        "end\n"
        "print(x)\n"
        "y = x + 5\n"
        "print(y)\n",
        "1\n2\n3\n1\n6\n");
    expect_output("x = 5\ndo local x = x + 1 print(x) end\nprint(x)\n",
                  "6\n5\n");
    expect_output("local x = x\nprint(x)\n", "nil\n");
    expect_output("local x = 1\nlocal x = x + 1\nprint(x)\n", "2\n");
    expect_output(
        "local a, b = 1, 2\n"
        "a, b = b, a\n"
        "print(a, b)\n"
        "local c, d, e = 10\n"
        "print(c, d, e)\n"
        "local f = 1, 2, 3\n"
        "print(f)\n",
        "2\t1\n10\tnil\tnil\n1\n");
    expect_output("local a, b = 1, 2\na, b = b, a + b\nprint(a, b)\n",
                  "2\t3\n");
    expect_output(
        "local t = {}\n"
        "local i = 1\n"
        "i, t[i] = 2, \"old\"\n"
        "print(i, t[1], t[2])\n"
        "t[i], i = \"new\", 3\n"
        "print(i, t[1], t[2], t[3])\n",
        "2\told\tnil\n3\told\tnew\tnil\n");
    expect_output(
        "local a = {v = 1}\n"
        "local b = {v = 2}\n"
        "a.v, b.v = b.v, a.v\n"
        "print(a.v, b.v)\n"
        "local x\n"
        "x, a.v, b.v = \"x\", a.v + 10, x\n"
        "print(x, a.v, b.v)\n"
        "local t = {10, 20}\n"
        "t[1], t[2] = t[2], t[1]\n"
        "print(t[1], t[2])\n",
        "2\t1\nx\t12\tnil\n20\t10\n");
    expect_output("local a = print(\"side\")\nprint(a)\n", "side\nnil\n");
    expect_output(
        "local p = print\n"
        "p(\"one\")\n"
        "do\n"
        "  local print = 42\n"
        "  p(print)\n"
        "end\n"
        "print(\"two\")\n",
        "one\n42\ntwo\n");
    expect_output(
        "g = 1\n"
        "do\n"
        "  local g = 2\n"
        "  print(g)\n"
        "  g = 3\n"
        "  print(g)\n"
        "end\n"
        "print(g)\n",
        "2\n3\n1\n");
    expect_output("local x = 1\nif true then x = 2 end\nprint(x)\n", "2\n");
    expect_output("local p = print\nprint(print == p, p == nil)\n",
                  "true\tfalse\n");
}

static void test_if_statement(void) {
    expect_output(
        "local x = 2\n"
        "if x == 1 then\n"
        "  print(\"one\")\n"
        "elseif x == 2 then\n"
        "  print(\"two\")\n"
        "else\n"
        "  print(\"other\")\n"
        "end\n"
        "if false then print(\"no\") end\n"
        "if nil then\n"
        "  print(\"no\")\n"
        "elseif 0 then\n"
        "  print(\"zero is true\")\n"
        "end\n"
        "if \"\" then print(\"empty string is true\") end\n"
        "local x2 = 1\n"
        "if true then local x2 = 2 print(x2) end\n"
        "print(x2)\n"
        "if false then local y = 1 elseif y == nil then print(\"y is nil\") end\n"
        "if false then print(\"a\") elseif false then print(\"b\") else print(\"else\") end\n",
        "two\nzero is true\nempty string is true\n2\n1\ny is nil\nelse\n");
    expect_output(
        "local x = 2\n"
        "if x == 1 then print(\"a\") elseif x == 2 then print(\"b\") "
        "elseif x == 3 then print(\"c\") else print(\"d\") end\n"
        "if x == 2 then print(\"first\") elseif x == 2 then print(\"second\") end\n",
        "b\nfirst\n");
}

static void test_while_and_repeat(void) {
    expect_output(
        "local i = 0\n"
        "while i < 5 do\n"
        "  i = i + 1\n"
        "  if i == 3 then break end\n"
        "  print(i)\n"
        "end\n"
        "print(\"after\", i)\n",
        "1\n2\nafter\t3\n");
    expect_output(
        "local i = 0\n"
        "while i < 3 do\n"
        "  i = i + 1\n"
        "  local j = 0\n"
        "  while true do\n"
        "    j = j + 1\n"
        "    if j == 2 then break end\n"
        "  end\n"
        "  print(i, j)\n"
        "end\n",
        "1\t2\n2\t2\n3\t2\n");
    expect_output(
        "local i = 0\n"
        "while i < 2 do\n"
        "  i = i + 1\n"
        "  local x\n"
        "  if x == nil then print(\"fresh\", i) end\n"
        "  x = i\n"
        "end\n",
        "fresh\t1\nfresh\t2\n");
    expect_output(
        "while false do print(\"no\") end\n"
        "local n = 0\n"
        "while n < 3 do n = n + 1 end\n"
        "print(n)\n",
        "3\n");
    expect_output(
        "local i = 0\n"
        "repeat\n"
        "  i = i + 1\n"
        "  print(i)\n"
        "until i >= 3\n",
        "1\n2\n3\n");
    expect_output(
        "local n = 0\n"
        "repeat local stop = n >= 2 n = n + 1 until stop\n"
        "print(n)\n",
        "3\n");
    expect_output(
        "local i = 0\n"
        "repeat\n"
        "  i = i + 1\n"
        "  if i == 2 then break end\n"
        "until i > 10\n"
        "print(i)\n",
        "2\n");
    expect_output("local n = 0\nrepeat n = n + 1 until true\nprint(n)\n",
                  "1\n");
}

static void test_numeric_for(void) {
    expect_output(
        "for i = 1, 5 do print(i) end\n"
        "for i = 5, 1, -2 do print(i) end\n"
        "for i = 1, 10, 3 do print(i) end\n"
        "for i = 1, 0 do print(\"never\") end\n"
        "for i = 1, 3 do\n"
        "  if i == 2 then break end\n"
        "  print(\"b\", i)\n"
        "end\n"
        "print(\"done\")\n",
        "1\n2\n3\n4\n5\n5\n3\n1\n1\n4\n7\n10\nb\t1\ndone\n");
    expect_output("for x = 0, 1, 0.5 do print(x) end\n", "0\n0.5\n1\n");
    expect_output(
        "for i = 1, 2 do local i = i * 10 print(i) end\n"
        "print(i)\n"
        "for i = 1, 3 do print(i) i = 100 end\n",
        "10\n20\nnil\n1\n2\n3\n");
    expect_output(
        "local limit = 3\n"
        "for i = 1, limit do limit = 10 print(i) end\n"
        "print(limit)\n",
        "1\n2\n3\n10\n");
    expect_output(
        "for i = 1, 2 do\n"
        "  for j = 1, 2 do\n"
        "    if i == 2 and j == 2 then break end\n"
        "    print(i, j)\n"
        "  end\n"
        "end\n",
        "1\t1\n1\t2\n2\t1\n");
    expect_output(
        "for i = 1, 3 do\n"
        "  local x\n"
        "  if x == nil then print(\"fresh\", i) end\n"
        "  x = i\n"
        "end\n",
        "fresh\t1\nfresh\t2\nfresh\t3\n");
    expect_output(
        "local s = 0\n"
        "for i = 1, 100000 do\n"
        "  local x = i\n"
        "  s = s + x\n"
        "end\n"
        "print(s)\n",
        "5000050000\n");

    expect_error("for i = \"a\", 3 do end", 1, 9,
                 "'for' initial value must be a number");
    expect_error("for i = 1, \"x\" do end", 1, 12,
                 "'for' limit must be a number");
    expect_error("for i = 1, 2, nil do end", 1, 15,
                 "'for' step must be a number");
    expect_error("for i = 1, 2, 0 do end", 1, 15, "'for' step is zero");
}

static void test_return_and_break_semantics(void) {
    expect_output("do print(\"a\") return end\nprint(\"b\")\n", "a\n");
    expect_output("while true do print(\"once\") return end\nprint(\"never\")\n",
                  "once\n");
    expect_output("do return print(\"ret\") end\nprint(\"never\")\n", "ret\n");
    expect_output(
        "for i = 1, 10 do\n"
        "  if i == 3 then print(\"stop\", i) return end\n"
        "  print(i)\n"
        "end\n"
        "print(\"never\")\n",
        "1\n2\nstop\t3\n");
    expect_output(
        "local n = 0\n"
        "while true do n = n + 1 break end\n"
        "repeat n = n + 1 break until false\n"
        "for i = 1, 5 do n = n + 1 break end\n"
        "print(n)\n",
        "3\n");
    expect_error("break", 1, 1, "break outside loop");
    expect_error("if true then break end", 1, 14, "break outside loop");
    expect_error("do\n  break\nend", 2, 3, "break outside loop");
    expect_error("for i = 1, 2 do end\nbreak", 2, 1, "break outside loop");
    expect_error("while true do\n  print(\"x\")\nend\nbreak", 4, 1,
                 "break outside loop");

    {
        RunResult r = run_source("print(\"before\")\nif false then break end");
        CHECK(r.parsed);
        CHECK(!r.ok);
        CHECK_STR_EQ(r.output ? r.output : "", "");
        CHECK(r.error.line == 2 && r.error.column == 15);
        CHECK(strstr(r.error.message, "break outside loop") != NULL);
        free(r.output);
    }
}

static void test_runtime_errors(void) {
    expect_error("local x = \"a\" + 1", 1, 15,
                 "attempt to perform arithmetic on a string value");
    expect_error("print(1 + true)", 1, 9,
                 "attempt to perform arithmetic on a boolean value");
    expect_error("local x = -nil", 1, 11,
                 "attempt to perform arithmetic on a nil value");
    expect_error("print(1 < \"2\")", 1, 9,
                 "attempt to compare number with string");
    expect_error("print(nil <= nil)", 1, 11,
                 "attempt to compare nil with nil");
    expect_error("print(true < false)", 1, 12,
                 "attempt to compare boolean with boolean");
    expect_error("local x = 5\nx()", 2, 2, "attempt to call a number value");
    expect_error("foo()", 1, 4, "attempt to call a nil value");
    expect_error("(\"x\")()", 1, 6, "attempt to call a string value");
    expect_error("local x = true\nx()", 2, 2,
                 "attempt to call a boolean value");
}

static void test_functions_and_calls(void) {
    expect_output(
        "local function add(a, b) return a + b end\n"
        "function mul(a, b) return a * b end\n"
        "local sub = function(a, b) return a - b end\n"
        "print(add(2, 3), mul(4, 5), sub(10, 3))\n",
        "5\t20\t7\n");
    expect_output(
        "local function show(a, b, c) print(a, b, c) end\n"
        "show(1)\n"
        "show(1, 2, 3, 4)\n",
        "1\tnil\tnil\n1\t2\t3\n");
    expect_output(
        "local function fact(n)\n"
        "  if n <= 1 then return 1 end\n"
        "  return n * fact(n - 1)\n"
        "end\n"
        "print(fact(6))\n",
        "720\n");
    expect_output(
        "local even, odd\n"
        "function even(n) if n == 0 then return true end return odd(n - 1) end\n"
        "function odd(n) if n == 0 then return false end return even(n - 1) end\n"
        "print(even(10), odd(7), even(7))\n",
        "true\ttrue\tfalse\n");
    expect_output(
        "local function early(n) if n > 0 then return \"pos\" end return \"nonpos\" end\n"
        "local function noret() end\n"
        "local function multi(a) return a, a + 1, a + 2 end\n"
        "local first, second = multi(5)\n"
        "print(early(1), early(0), noret() == nil, first, second, multi(9))\n",
        test_mode == LIRA_EXEC_TREE ? "pos\tnonpos\ttrue\t5\tnil\t9\n"
                                    : "pos\tnonpos\ttrue\t5\t6\t9\t10\t11\n");
    expect_output(
        "local function apply(f, x) return f(x) end\n"
        "local function double(x) return x * 2 end\n"
        "print(apply(double, 21), apply(function(x) return x + 1 end, 41))\n",
        "42\t42\n");
    expect_output(
        "local function side() print(\"side\") return 1, 2 end\n"
        "local function multi() return side() end\n"
        "print(multi())\n",
        test_mode == LIRA_EXEC_TREE ? "side\n1\n" : "side\n1\t2\n");
    expect_output(
        "local function two() return 2 end\n"
        "local function g() return 1, two() end\n"
        "local function h() local s = \"x\" .. \"y\" return s, print(\"extra\") end\n"
        "print(g(), h())\n",
        "extra\n1\txy\n");
    expect_output(
        "local function named() end\n"
        "local anon = function() end\n"
        "local holder = {}\n"
        "function holder.method() end\n"
        "function holder:colon() end\n"
        "local holder2 = {}\n"
        "holder2.anon = function() end\n"
        "print(named, anon, holder.method, holder.colon, holder2.anon)\n",
        "function: named\tfunction: <anonymous>\tfunction: method\t"
        "function: colon\tfunction: <anonymous>\n");
}

static void test_closures_and_upvalues(void) {
    expect_output(
        "local function counter(start)\n"
        "  local n = start\n"
        "  return function()\n"
        "    n = n + 1\n"
        "    return n\n"
        "  end\n"
        "end\n"
        "local c1 = counter(0)\n"
        "local c2 = counter(10)\n"
        "print(c1(), c1(), c2(), c1())\n",
        "1\t2\t11\t3\n");
    expect_output(
        "local inc, get\n"
        "do\n"
        "  local n = 0\n"
        "  inc = function() n = n + 1 return n end\n"
        "  get = function() return n end\n"
        "end\n"
        "print(get(), inc(), inc(), get())\n",
        "0\t1\t2\t2\n");
    expect_output(
        "local function make()\n"
        "  local x = \"first\"\n"
        "  local function get_first() return x end\n"
        "  local x = \"second\"\n"
        "  local function get_second() return x end\n"
        "  return function() return get_first() .. \"/\" .. get_second() end\n"
        "end\n"
        "print(make()())\n",
        "first/second\n");
    expect_output(
        "local fns = {}\n"
        "for i = 1, 3 do fns[i] = function() return i end end\n"
        "print(fns[1](), fns[2](), fns[3]())\n"
        "local fs = {}\n"
        "local i = 1\n"
        "while i <= 3 do\n"
        "  local v = i * 10\n"
        "  fs[i] = function() return v end\n"
        "  i = i + 1\n"
        "end\n"
        "print(fs[1](), fs[2](), fs[3]())\n",
        "1\t2\t3\n10\t20\t30\n");
    expect_output(
        "local function make_fact()\n"
        "  local function fact(n)\n"
        "    if n <= 1 then return 1 end\n"
        "    return n * fact(n - 1)\n"
        "  end\n"
        "  return fact\n"
        "end\n"
        "local fact = make_fact()\n"
        "print(fact(5))\n",
        "120\n");
    expect_output(
        "local function adder(a)\n"
        "  return function(b) return a + b end\n"
        "end\n"
        "local add5 = adder(5)\n"
        "print(add5(3), adder(10)(4))\n",
        "8\t14\n");
    expect_output(
        "local x = \"global\"\n"
        "local function outer()\n"
        "  local x = \"outer\"\n"
        "  return function()\n"
        "    x = x .. \"!\"\n"
        "    return x\n"
        "  end\n"
        "end\n"
        "local f = outer()\n"
        "print(f(), f(), x)\n",
        "outer!\touter!!\tglobal\n");
    expect_output(
        "local function repeat_n(n, f)\n"
        "  local i = 1\n"
        "  while i <= n do\n"
        "    local current = i\n"
        "    f(current)\n"
        "    i = i + 1\n"
        "  end\n"
        "end\n"
        "local total = 0\n"
        "repeat_n(4, function(v) total = total + v end)\n"
        "print(total)\n",
        "10\n");
}

static void test_tables(void) {
    expect_output(
        "local t = {10, 20, 30, name = \"lira\", [\"key\"] = 4, "
        "[1.5] = \"half\", [true] = \"yes\"}\n"
        "print(#t, t[1], t[2], t[3], t.name, t.key, t[1.5], t[true], "
        "t[99], t.missing)\n",
        "3\t10\t20\t30\tlira\t4\thalf\tyes\tnil\tnil\n");
    expect_output(
        "local k = \"dyn\"\n"
        "local t = {10; [k] = \"v\", 20, name = \"n\",}\n"
        "print(#t, t[1], t[2], t.dyn, t.name)\n",
        "2\t10\t20\tv\tn\n");
    expect_output(
        "local t = {}\n"
        "t[1] = \"a\"; t[2] = \"b\"; t[3] = \"c\"\n"
        "print(#t, t[1], t[3])\n"
        "t[3] = nil\n"
        "print(#t, t[3])\n"
        "t[3] = \"C\"\n"
        "t[5] = \"E\"\n"
        "print(#t, t[3], t[4], t[5])\n"
        "t[4] = \"D\"\n"
        "print(#t, t[3], t[4], t[5])\n",
        "3\ta\tc\n2\tnil\n3\tC\tnil\tE\n5\tC\tD\tE\n");
    expect_output(
        "local t = {}\n"
        "t[2] = \"two\"\n"
        "t[1.5] = \"one-half\"\n"
        "t[-3] = \"neg\"\n"
        "t[2.5] = \"two-half\"\n"
        "print(#t, t[2], t[1.5], t[-3], t[2.5], t[3])\n"
        "t[1] = \"one\"\n"
        "print(#t, t[1], t[2], t[3])\n",
        "0\ttwo\tone-half\tneg\ttwo-half\tnil\n2\tone\ttwo\tnil\n");
    expect_output(
        "local t = {}\n"
        "local key = \"he\" .. \"llo\"\n"
        "t[key] = 1\n"
        "print(t.hello, t[\"hello\"], t[\"he\" .. \"llo\"])\n",
        "1\t1\t1\n");
    expect_output(
        "local t = {}\n"
        "local k1 = {}\n"
        "local k2 = {}\n"
        "local function f() end\n"
        "t[true] = \"T\"\n"
        "t[false] = \"F\"\n"
        "t[k1] = \"one\"\n"
        "t[k2] = \"two\"\n"
        "t[f] = \"fn\"\n"
        "print(t[true], t[false], t[k1], t[k2], t[{}], t[f], "
        "t[function() end])\n",
        "T\tF\tone\ttwo\tnil\tfn\tnil\n");
    expect_output(
        "local t = {a = 1, b = nil, 10, 20}\n"
        "t.a = nil\n"
        "print(t.a, t.b, #t, t[1], t[2])\n",
        "nil\tnil\t2\t10\t20\n");
    expect_output(
        "local grid = {{1, 2}, {3, 4}, meta = {name = \"g\"}}\n"
        "print(grid[1][2], grid[2][1], grid.meta.name, #grid)\n"
        "local obj = {v = 10, get = function(self) return self.v end}\n"
        "print(obj:get(), obj.get(obj))\n"
        "print(#{})\n",
        "2\t3\tg\t2\n10\t10\n0\n");
}

static void test_methods_and_function_statements(void) {
    expect_output(
        "local counter = {value = 0}\n"
        "function counter:inc(step)\n"
        "  self.value = self.value + (step or 1)\n"
        "  return self.value\n"
        "end\n"
        "function counter.add(self, n)\n"
        "  self.value = self.value + n\n"
        "  return self.value\n"
        "end\n"
        "print(counter:inc(), counter:inc(5), counter:add(4), "
        "counter.value)\n",
        "1\t6\t10\t10\n");
    expect_output(
        "local app = {math = {}}\n"
        "function app.math.square(x) return x * x end\n"
        "function app.math:describe(x) return \"sq=\" .. self.square(x) end\n"
        "print(app.math.square(6), app.math:describe(7))\n",
        "36\tsq=49\n");
    expect_output(
        "local hits = 0\n"
        "local box = {n = 5}\n"
        "function box:value() return self.n end\n"
        "local function getbox() hits = hits + 1 return box end\n"
        "print(getbox():value(), hits)\n",
        "5\t1\n");
    expect_output(
        "local t = {name = \"T\"}\n"
        "function t:collect(a, b)\n"
        "  return self.name .. \":\" .. (a or \"-\") .. \":\" .. "
        "(b or \"-\")\n"
        "end\n"
        "print(t:collect(), t:collect(\"x\"), t:collect(\"x\", \"y\", \"z\"))\n",
        "T:-:-\tT:x:-\tT:x:y\n");
    expect_output(
        "local f\n"
        "function f(x) return x + 1 end\n"
        "print(f(4))\n",
        "5\n");
}

static void test_concat_and_length(void) {
    expect_output(
        "print(\"a\" .. \"b\", \"n=\" .. 42, 1.5 .. \"!\", 1 .. 2)\n"
        "print(\"\" .. \"\", #\"hello\", #\"\", #\"a\\0b\")\n"
        "print(1 + 2 .. 3 + 4, \"a\" .. \"b\" .. \"c\", #\"hello\" + 1)\n"
        "print(0.1 + 0.2 .. \"\", 1e20 .. \"\", 1 / 3 .. \"\")\n"
        "print(\"a\" .. 1 == \"a1\", 1 .. 2 == \"12\")\n",
        "ab\tn=42\t1.5!\t12\n"
        "\t5\t0\t3\n"
        "37\tabc\t6\n"
        "0.3\t1e+20\t0.33333333333333\n"
        "true\ttrue\n");
    expect_output(
        "local t = {1, 2, 3, x = \"ignored\"}\n"
        "print(#t, #{}, #{10, 20}, #t + 1)\n"
        "t[3] = nil\n"
        "print(#t)\n"
        "local empty = {}\n"
        "print(#empty)\n",
        "3\t0\t2\t4\n2\n0\n");
}

static void test_function_runtime_errors(void) {
    expect_output(
        "local t = {}\n"
        "print(t[nil], t[0/0])\n",
        "nil\tnil\n");
    expect_error("local t = {} t[nil] = 1", 1, 15, "table index is nil");
    expect_error("local t = {} t[0/0] = 1", 1, 15, "table index is NaN");
    expect_error("local t = {[nil] = 1}", 1, 12, "table index is nil");
    expect_error("local t = {[0/0] = 1}", 1, 12, "table index is NaN");
    expect_error("print(t.x)", 1, 8, "attempt to index a nil value");
    expect_error("local t = 5 print(t[1])", 1, 20,
                 "attempt to index a number value");
    expect_error("local f = print print(f.x)", 1, 24,
                 "attempt to index a function value");
    expect_error("local x = 1 x:m()", 1, 14,
                 "attempt to index a number value");
    expect_error("local t = {} t:m()", 1, 15,
                 "attempt to call a nil value");
    expect_error("local t = {m = 1} t:m()", 1, 20,
                 "attempt to call a number value");
    expect_error("local t = {} t()", 1, 15,
                 "attempt to call a table value");
    expect_error("local x = 1 function x.y() end", 1, 13,
                 "attempt to index a number value");
    expect_error("function a.b() end", 1, 1,
                 "attempt to index a nil value");
    expect_error("print(nil .. 1)", 1, 11,
                 "attempt to concatenate a nil value");
    expect_error("print(1 .. true)", 1, 9,
                 "attempt to concatenate a boolean value");
    expect_error("print('x' .. false)", 1, 11,
                 "attempt to concatenate a boolean value");
    expect_error("print({} .. 'x')", 1, 10,
                 "attempt to concatenate a table value");
    expect_error("local function f() end print(f .. 'x')", 1, 32,
                 "attempt to concatenate a function value");
    expect_error("print(#nil)", 1, 7,
                 "attempt to get length of a nil value");
    expect_error("print(#true)", 1, 7,
                 "attempt to get length of a boolean value");
    expect_error("local t = 1 print(#t)", 1, 19,
                 "attempt to get length of a number value");
    expect_error("local function f() return f() end f()", 1, 28,
                 "stack overflow");
    /* Regression: nested expressions inside deep recursion overflowed the C
     * stack before the call depth limit was reached. */
    expect_error("local function f(n) return 1 + (1 + (1 + (1 + (1 + f(n)))))"
                 " end f(1)",
                 /* The tree-walker runs out of C stack inside the expression;
                  * the VM only has the call limit, reported at f(n). */
                 1, test_mode == LIRA_EXEC_TREE ? 48 : 53, "stack overflow");
    expect_output("local t = {} t[4294967297] = 1 t[2^53] = 2 t[1] = 3 "
                  "print(t[4294967297], t[2^53], t[1], #t)",
                  "1\t2\t3\t1\n");
    expect_output("local function f(n) if n == 0 then return 0 end "
                  "return 1 + f(n - 1) end print(f(255))",
                  "255\n");
    expect_error("local function f() break end", 1, 20,
                 "break outside loop");
    expect_error("while true do local f = function() break end end", 1, 36,
                 "break outside loop");

    {
        RunResult r = run_source("local t = {}\nprint(t, t)\n");
        CHECK(r.parsed);
        CHECK(r.ok);
        CHECK(r.output != NULL);
        if (r.output) {
            CHECK(strncmp(r.output, "table: ", 7) == 0);
            CHECK(strstr(r.output + 7, "\ttable: ") != NULL);
        }
        free(r.output);
    }
}

static void test_deferred_features(void) {
    if (test_mode != LIRA_EXEC_TREE) {
        return; /* the VM supports all of these now */
    }
    expect_error("for k, v in pairs(t) do end", 1, 1,
                 "generic for loops are not supported yet");
    expect_error("local x = ...", 1, 11,
                 "vararg expressions are not supported yet");
    expect_error("local function f() return ... end", 1, 27,
                 "vararg expressions are not supported yet");
    expect_error("local function f(...) end", 1, 1,
                 "vararg parameters are not supported yet");
    expect_error("local f = function(...) end", 1, 11,
                 "vararg parameters are not supported yet");
    expect_error("function f(a, ...) end", 1, 1,
                 "vararg parameters are not supported yet");

    {
        RunResult r = run_source("print(\"before\")\nfor k in pairs({}) do end");
        CHECK(r.parsed);
        CHECK(!r.ok);
        CHECK_STR_EQ(r.output ? r.output : "", "");
        CHECK(r.error.line == 2 && r.error.column == 1);
        CHECK(strstr(r.error.message,
                     "generic for loops are not supported yet") != NULL);
        free(r.output);
    }
    {
        RunResult r = run_source("print(\"before\")\nlocal x = ...");
        CHECK(r.parsed);
        CHECK(!r.ok);
        CHECK_STR_EQ(r.output ? r.output : "", "");
        CHECK(r.error.line == 2 && r.error.column == 11);
        CHECK(strstr(r.error.message,
                     "vararg expressions are not supported yet") != NULL);
        free(r.output);
    }
}

static void test_global_persistence(void) {
    LiraArena arena;
    LiraError error;
    LiraBlock *chunk1;
    LiraBlock *chunk2;
    FILE *tmp;
    LiraInterpreter *interp;
    char *output;

    lira_arena_init(&arena);
    lira_error_clear(&error);
    chunk1 = lira_parse("g = 10\n"
                        "function gfun(x) return x + 1 end\n"
                        "gtable = {answer = 42}\n"
                        "local hidden = 99\n"
                        "print(\"first\")\n",
                        "<test>", &arena, &error);
    chunk2 = lira_parse("print(g, hidden, gfun(4), gtable.answer)\n", "<test>",
                        &arena, &error);
    CHECK(chunk1 != NULL);
    CHECK(chunk2 != NULL);
    tmp = tmpfile();
    CHECK(tmp != NULL);
    interp = tmp ? lira_interp_new(&arena, tmp) : NULL;
    CHECK(interp != NULL);
    configure(interp);
    if (chunk1 && chunk2 && tmp && interp) {
        CHECK(lira_interp_run(interp, chunk1, &error));
        CHECK(lira_interp_run(interp, chunk2, &error));
        output = read_tmp_file(tmp);
        CHECK_STR_EQ(output ? output : "",
                     "first\n10\tnil\t5\t42\n");
        free(output);
    }
    if (interp) {
        lira_interp_free(interp);
    }
    if (tmp) {
        fclose(tmp);
    }
    lira_arena_free(&arena);
}

/* Paths where bytecode differs most from tree-walking: closing captured
 * locals on every way out of a scope, and temporaries of assignments. */
static void test_scope_exits_and_temporaries(void) {
    expect_output(
        "local f = {}\n"
        "for i = 1, 3 do local x = i * 10 f[i] = function() x = x + 1 "
        "return x end if i == 2 then break end end\n"
        "local a, b, c = 7, 8, 9\n"
        "print(f[1](), f[2](), f[1](), a, b, c)\n",
        "11\t21\t12\t7\t8\t9\n");
    expect_output(
        "local f = {} local i = 0\n"
        "repeat i = i + 1 local x = i f[i] = function() return x end "
        "until x == 3\n"
        "print(f[1](), f[2](), f[3]())\n",
        "1\t2\t3\n");
    expect_output(
        "local function outer() local x = 1 local function mid() "
        "return function() x = x + 1 return x end end local g = mid() "
        "g() return g, x end\n"
        "local g = outer() print(g())\n",
        "3\n");
    expect_output(
        "local t, i = {}, 1\n"
        "i, t[i], t.x, i = i + 1, 'a', 'b'\n"
        "print(i, t[1], t.x)\n",
        "nil\ta\tb\n");
    expect_output(
        "local a, b = 1, 2 a, b = b, a print(a, b)\n"
        "local s = 0 for i = 3, 1, -1 do for j = 1, i do "
        "if j == 2 then break end s = s + i end end print(s)\n",
        "2\t1\n6\n");
    expect_output("local x = -0.0 local y = 0 print(1 / x, 1 / y)",
                  "-inf\tinf\n");
    expect_error("local t = 1 t[print(1)] = 2", 1, 14,
                 "attempt to index a number value");
}

/* A failed run must leave escaped closures usable. */
static void test_closure_survives_error(void) {
    LiraArena arena;
    LiraError error;
    LiraBlock *first;
    LiraBlock *second;
    FILE *tmp = tmpfile();
    LiraInterpreter *interp;
    char *output;

    lira_arena_init(&arena);
    lira_error_clear(&error);
    first = lira_parse("local x = 'kept' .. 1 function get() return x end "
                       "local y = nil + 1", "<test>", &arena, &error);
    second = lira_parse("local a, b, c = 0, 0, 0 print(get())", "<test>",
                        &arena, &error);
    interp = tmp ? lira_interp_new(&arena, tmp) : NULL;
    CHECK(first && second && interp);
    if (first && second && interp) {
        configure(interp);
        CHECK(!lira_interp_run(interp, first, &error));
        lira_interp_collect_garbage(interp);
        CHECK(lira_interp_run(interp, second, &error));
        output = read_tmp_file(tmp);
        CHECK_STR_EQ(output ? output : "", "kept1\n");
        free(output);
    }
    lira_interp_free(interp);
    if (tmp) {
        fclose(tmp);
    }
    lira_arena_free(&arena);
}

/* Hot code: NaN and signed comparisons, and guards that must hand a
 * non-number back to the interpreter in the middle of a loop. */
static void test_native_paths(void) {
    expect_output("local a, b = -7, 7 print(a % b, b % -7, 6 % -4, -6 % 4, "
                  "5.5 % 2, 2^60 % 3)",
                  "-0\t0\t-2\t2\t1.5\t1\n");
    expect_output(
        "local n = 0/0\n"
        "print(n < 1, n <= 1, n > 1, n >= 1, n == n, n ~= n)\n"
        "local a, b = 2, 3\n"
        "print(a < b, a <= b, a > b, a >= b, a == b, a ~= b, -a, not a)\n"
        "print(7 // 2, -7 % 3, 2 ^ 10, 7 / 2, #'abc')\n",
        "false\tfalse\tfalse\tfalse\tfalse\ttrue\n"
        "true\ttrue\tfalse\tfalse\tfalse\ttrue\t-2\tfalse\n"
        "3\t2\t1024\t3.5\t3\n");
    expect_output(
        "local v = {1, 'a', true, false} local out = ''\n"
        "for round = 1, 3 do for i = 1, 4 do local x = v[i]\n"
        "if x == 'a' or x == 1 then out = out .. 'y' else out = out .. "
        "(x and 't' or 'f') end v[i] = x end end print(out)\n",
        "yytfyytfyytf\n");
    expect_output(
        "local s = 0 for i = 1, 0 do s = 100 end "
        "for i = 5, 1, -2 do s = s + i end "
        "for i = 0, 1, 0.25 do s = s + i end print(s)\n",
        "11.5\n");
    expect_error("local s = 0 local t = {1, 2, 'x'} "
                 "for i = 1, 3 do s = s + t[i] end", 1, 57,
                 "arithmetic on a string value");
    expect_error("local i = 1 while i < 500 do i = i + 1 "
                 "if i > 300 then local y = i < 'z' end end", 1, 68,
                 "attempt to compare number with string");
}

/* The VM and the JIT handle fields, array items, equality and constructors
 * inline, falling back to C helpers for the unusual cases. Cover both sides of
 * each of those branches. */
static void test_fast_paths(void) {
    /* Array reads and writes: in range, out of range, odd keys. */
    expect_output(
        "local t = {10, 20, 30}\n"
        "local out = ''\n"
        "for round = 1, 3 do\n"
        "  local k = {1, 3, 0, -1, 4, 1.5, 'x', 2^53}\n"
        "  for i = 1, #k do out = out .. tostring(t[k[i]]) .. ' ' end\n"
        "  out = out .. '| '\n"
        "end\n"
        "print(out)\n"
        "for i = 1, 6 do t[i] = i * 2 end\n"
        "t[2.5] = 'half' t[0] = 'zero' t[10] = 'far'\n"
        "print(#t, t[1], t[6], t[2.5], t[0], t[10], t[7])\n"
        "t[6] = nil t[5] = nil\n"
        "print(#t, t[5], t[4])\n"
        "t[5] = 'back'\n"
        "print(#t, t[5])\n",
        "10 30 nil nil nil nil nil nil | 10 30 nil nil nil nil nil nil | "
        "10 30 nil nil nil nil nil nil | \n"
        "6\t2\t12\thalf\tzero\tfar\tnil\n"
        "4\tnil\t8\n"
        "5\tback\n");
    /* Fields: missing, deleted, re-added, after a rehash, methods. */
    expect_output(
        "local p = {x = 1, y = 2}\n"
        "local function get(o) print(o.x, o.z) end\n"
        "for i = 1, 3 do get(p) end\n"
        "for i = 1, 40 do p['k' .. i] = i end\n"
        "p.x = p.x + 1\n"
        "get(p)\n"
        "p.x = nil\n"
        "get(p)\n"
        "p.x = 'again' p.z = false\n"
        "get(p)\n"
        "local obj = {n = 0}\n"
        "function obj:add(v) self.n = self.n + v return self end\n"
        "for i = 1, 50 do obj:add(i):add(1) end\n"
        "print(obj.n, obj.add == obj.add, obj.missing)\n",
        "1\tnil\n"
        "1\tnil\n"
        "1\tnil\n"
        "2\tnil\n"
        "nil\tnil\n"
        "again\tfalse\n"
        "1325\ttrue\tnil\n");
    /* Equality between every pair of types, long strings, NaN. */
    expect_output(
        "local long = 'abcdefghijklmnopqrstuvwxyz0123456789'\n"
        "local values = {1, '1', true, false, {}, long .. long, long .. "
        "long, print, 0/0}\n"
        "for i = 1, #values do\n"
        "  local row = ''\n"
        "  for j = 1, #values do\n"
        "    local a, b = values[i], values[j]\n"
        "    if a == b then row = row .. 'y' else row = row .. '.' end\n"
        "    if a ~= b then row = row .. '.' else row = row .. 'y' end\n"
        "  end\n"
        "  print(row, values[i] == nil, values[i] ~= false)\n"
        "end\n"
        "local n = 0/0\n"
        "local hits = 0\n"
        "while n < 1 do hits = 1 end\n"
        "if n >= n then hits = 2 end\n"
        "if n ~= n then hits = hits + 10 end\n"
        "print(hits)\n",
        "yy................\tfalse\ttrue\n"
        "..yy..............\tfalse\ttrue\n"
        "....yy............\tfalse\ttrue\n"
        "......yy..........\tfalse\tfalse\n"
        "........yy........\tfalse\ttrue\n"
        "..........yyyy....\tfalse\ttrue\n"
        "..........yyyy....\tfalse\ttrue\n"
        "..............yy..\tfalse\ttrue\n"
        "..................\tfalse\ttrue\n"
        "10\n");
    /* Number formatting in concatenation and tostring. */
    expect_output(
        "local v = {0, -0.0, 7, -7, 2^31, 99999999999999, -99999999999999, "
        "100000000000000,\n"
        "           -100000000000000, 2^53, 0.5, -1.25, 1e100, 1/0, -1/0}\n"
        "for i = 1, #v do print('<' .. v[i] .. '>', tostring(v[i])) end\n",
        "<0>\t0\n"
        "<-0>\t-0\n"
        "<7>\t7\n"
        "<-7>\t-7\n"
        "<2147483648>\t2147483648\n"
        "<99999999999999>\t99999999999999\n"
        "<-99999999999999>\t-99999999999999\n"
        "<1e+14>\t1e+14\n"
        "<-1e+14>\t-1e+14\n"
        "<9.007199254741e+15>\t9.007199254741e+15\n"
        "<0.5>\t0.5\n"
        "<-1.25>\t-1.25\n"
        "<1e+100>\t1e+100\n"
        "<inf>\tinf\n"
        "<-inf>\t-inf\n");
    expect_error("local t for i = 1, 3 do local x = t[i] end", 1, 36,
                 "attempt to index a nil value");
    expect_error("local t = {} for i = 1, 3 do t[nil] = i end", 1, 31,
                 "table index is nil");
    expect_error("local t = {} for i = 1, 3 do t[0/0] = i end", 1, 31,
                 "table index is NaN");
    expect_error("local t = {} local x for i = 1, 3 do x = t.a.b end", 1, 45,
                 "attempt to index a nil value");
    expect_error("local n = 5 for i = 1, 3 do n.f = i end", 1, 30,
                 "attempt to index a number value");
    expect_error("local t = {} for i = 1, 3 do t:nope() end", 1, 31,
                 "attempt to call a nil value");
    expect_error("local n = 5 for i = 1, 3 do n[i] = i end", 1, 30,
                 "attempt to index a number value");
    if (test_mode == LIRA_EXEC_TREE) {
        return;
    }
    /* Constructors with holes and multiple values. */
    expect_output(
        "local function three() return 1, nil, 3 end\n"
        "for i = 1, 3 do\n"
        "  local a = {nil, 2, nil}\n"
        "  local b = {three()}\n"
        "  local c = {three(), three()}\n"
        "  local d = {x = i, {i, i + 1}, y = {z = 'w'}}\n"
        "  print(#a, a[2], #b, b[3], #c, c[2], d.x, d[1][2], d.y.z)\n"
        "end\n",
        "0\t2\t1\t3\t2\t1\t1\t2\tw\n"
        "0\t2\t1\t3\t2\t1\t2\t3\tw\n"
        "0\t2\t1\t3\t2\t1\t3\t4\tw\n");
    /* Generic for over a mixed table. */
    expect_output(
        "local seen = 0\n"
        "for k, v in pairs({4, 5, 6, a = 7}) do seen = seen + v end\n"
        "print(seen)\n",
        "22\n");
}

/* Metatables need the VM: setmetatable refuses to run under --tree. The JIT
 * pass compiles everything on entry, so its helpers meet each metamethod. */
static void test_metatables(void) {
    if (test_mode == LIRA_EXEC_TREE) {
        expect_error("local t = setmetatable({}, {})", 1, 23,
                     "setmetatable is not supported with --tree");
        return;
    }
    /* Classes: methods through __index tables, two levels deep. */
    expect_output(
        "local A = {} A.__index = A\n"
        "function A.new(n) return setmetatable({name = n, hits = 0}, A) end\n"
        "function A:hit() self.hits = self.hits + 1 return self.name end\n"
        "local B = setmetatable({}, {__index = A}) B.__index = B\n"
        "function B:twice() self:hit() return self:hit() end\n"
        "local b = setmetatable(A.new('bo'), B)\n"
        "for i = 1, 200 do b:twice() end\n"
        "print(b:twice(), b.hits, b.nope, rawget(b, 'hit'))\n"
        "print(getmetatable(b) == B, getmetatable({}), getmetatable('s'))\n",
        "bo\t402\tnil\tnil\ntrue\tnil\tnil\n");
    /* __index functions, holes in the array part, raw access. */
    expect_output(
        "local p = setmetatable({}, {__index = function(_, k) return k end})\n"
        "local a = setmetatable({1, 2, 3}, {__index = function() return 'm' "
        "end})\n"
        "a[2] = nil\n"
        "for i = 1, 200 do\n"
        "  assert(p.x == 'x' and p[i] == i and a[1] == 1 and a[2] == 'm')\n"
        "end\n"
        "print(p.field, p[true], a[9], rawget(a, 2), #a)\n",
        "field\ttrue\tm\tnil\t3\n");
    /* __newindex is skipped for keys that exist. */
    expect_output(
        "local log, store = '', {}\n"
        "local t = setmetatable({kept = 1}, {__newindex = function(t, k, v)\n"
        "  log = log .. tostring(k) .. ';' end})\n"
        "for i = 1, 150 do t.kept = i end\n"
        "t.a = 1 t[1] = 2 t.kept = nil t.kept = 3\n"
        "local f = setmetatable({}, {__newindex = store})\n"
        "for i = 1, 150 do f['k' .. i] = i f[i] = i end\n"
        "local h = {1, 2, 3} setmetatable(h, {__newindex = function(t, k, v)\n"
        "  log = log .. 'h' .. k rawset(t, k, v) end})\n"
        "h[2] = nil h[2] = 5\n"
        "print(log, store.k150, #store, rawget(f, 1), h[2])\n",
        "a;1;kept;h2\t150\t150\tnil\t5\n");
    /* Operators, on either side. */
    expect_output(
        "local V = {}\n"
        "local function v(x) return setmetatable({x = x}, V) end\n"
        "local function x(a) if type(a) ~= 'table' then return a end "
        "return a.x end\n"
        "V.__add = function(a, b) return v(x(a) + x(b)) end\n"
        "V.__sub = function(a, b) return v(x(a) - x(b)) end\n"
        "V.__mul = function(a, b) return v(x(a) * x(b)) end\n"
        "V.__div = function(a, b) return v(x(a) / x(b)) end\n"
        "V.__mod = function(a, b) return v(x(a) % x(b)) end\n"
        "V.__idiv = function(a, b) return v(x(a) // x(b)) end\n"
        "V.__pow = function(a, b) return v(x(a) ^ x(b)) end\n"
        "V.__unm = function(a) return v(-a.x) end\n"
        "V.__len = function(a) return a.x end\n"
        "V.__eq = function(a, b) return a.x == b.x end\n"
        "V.__lt = function(a, b) return x(a) < x(b) end\n"
        "V.__le = function(a, b) return x(a) <= x(b) end\n"
        "V.__concat = function(a, b) return 'c' .. x(a) .. x(b) end\n"
        "local s = v(0)\n"
        "for i = 1, 300 do s = s + 1 end\n"
        "print((s - 1).x, (1000 - s).x, (s * 2).x, (s / 3).x, (s % 7).x)\n"
        "print((s // 7).x, (v(2) ^ 3).x, (-s).x, #s, s .. 'z', 1 .. s)\n"
        "local a, b, n = v(1), v(1), 0\n"
        "for i = 1, 300 do\n"
        "  if a == b then n = n + 1 end\n"
        "  if a ~= b or a < b or a > b then n = n + 1000 end\n"
        "  if a <= b and a >= b and a < 2 and a > 0 then n = n + 1 end\n"
        "end\n"
        "print(n, a == 1, rawequal(a, b), a == a)\n",
        "299\t700\t600\t100\t6\n42\t8\t-300\t300\tc300z\tc1300\n"
        "600\tfalse\tfalse\ttrue\n");
    /* __call, __tostring, __pairs, __metatable, ipairs with __index. */
    expect_output(
        "local c = setmetatable({n = 10}, {\n"
        "  __call = function(self, a, b) return self.n + (a or 0), b end,\n"
        "  __tostring = function(self) return 'C' .. self.n end})\n"
        "for i = 1, 200 do assert(c(i) == 10 + i) end\n"
        "print(c(), c(1, 2))\n"
        "print(c, tostring(c), string.format('%s|%4s', c, c), pcall(c, 5))\n"
        "local locked = setmetatable({}, {__metatable = 'no'})\n"
        "print(getmetatable(locked), pcall(setmetatable, locked, {}))\n"
        "local p = setmetatable({}, {__pairs = function(t)\n"
        "  return function(_, k) if not k then return 1, 'one' end end, t end})\n"
        "for k, v in pairs(p) do print(k, v) end\n"
        "for k, v in p do print(k, v) end\n"
        "local q = setmetatable({}, {__index = function(_, i)\n"
        "  if i < 3 then return i * 11 end end})\n"
        "for i, v in ipairs(q) do write(i, ':', v, ' ') end\n"
        "local n = 0\n"
        "local step = setmetatable({}, {__call = function()\n"
        "  n = n + 1 if n < 4 then return n end end})\n"
        "for i in step do write(i) end\n"
        "print(rawlen({1, 2}), rawlen('abc'))\n",
        "10\t11\t2\nC10\tC10\tC10| C10\ttrue\t15\tnil\n"
        "no\tfalse\tcannot change a protected metatable\n"
        "1\tone\n1\tone\n1:11 2:22 1232\t3\n");
    /* Errors point at the instruction that needed the metamethod. */
    expect_error("local t = setmetatable({}, {}) print(t + 1)", 1, 40,
                 "attempt to perform arithmetic on a table value");
    expect_error("local t = setmetatable({}, {}) print(t < t)", 1, 40,
                 "attempt to compare table with table");
    expect_error("local t = setmetatable({}, {__add = 5}) print(t + 1)", 1, 49,
                 "attempt to call a number value");
    expect_error("local t = {} setmetatable(t, {__index = t}) print(t.x)", 1,
                 52, "'__index' chain is too long");
    expect_error("local t = {} setmetatable(t, {__newindex = t}) t.x = 1", 1,
                 49, "'__newindex' chain is too long");
    expect_error("local t = setmetatable({}, {__index = {}}) t[nil] = 1", 1,
                 45, "table index is nil");
    expect_error("local t = {} setmetatable(t, {__index = function(_, k)\n"
                 "  return t[k] end}) print(t.x)",
                 2, 11, "stack overflow");
    expect_error("local t = setmetatable({}, {__add = function()\n"
                 "  local z z.x = 1 end})\nfor i = 1, 3 do print(t + i) end",
                 2, 12, "attempt to index a nil value");
}

/* Guards against the JIT silently never being used. */
static void test_jit_compiles_hot_code(void) {
    LiraArena arena;
    LiraError error;
    LiraBlock *chunk;
    LiraInterpreter *interp;

    lira_arena_init(&arena);
    lira_error_clear(&error);
    chunk = lira_parse("local s = 0 for i = 1, 1000 do s = s + i end",
                       "<test>", &arena, &error);
    interp = lira_interp_new(&arena, NULL);
    CHECK(chunk && interp);
    if (chunk && interp) {
        CHECK(lira_interp_run(interp, chunk, &error));
        CHECK(lira_interp_jit_compiled(interp) ==
              (lira_jit_available() ? 1u : 0u));
    }
    lira_interp_free(interp);
    lira_arena_free(&arena);
}

/* New in 0.6: multiple values, varargs, for-in, continue, compound
 * assignment and the standard library. */
static void test_language_additions(void) {
    if (test_mode == LIRA_EXEC_TREE) {
        return;
    }
    expect_output(
        "local function r() return 1, 2, 3 end\n"
        "local a, b, c, d = r() print(a, b, c, d)\n"
        "local t = {r(), r()} print(#t, t[4])\n"
        "print(r(), 'x') print((r())) print('x', r())\n"
        "local x, y = 0 x, y = r() print(x, y)\n",
        "1\t2\t3\tnil\n4\t3\n1\tx\n1\nx\t1\t2\t3\n1\t2\n");
    expect_output(
        "local function v(a, ...) local x, y = ... return a, x, y, "
        "select('#', ...), {...} end\n"
        "local a, x, y, n, t = v(1, 2, 3, 4) print(a, x, y, n, #t)\n"
        "print(select('#', v()))\n"
        "local function pass(...) return ... end\n"
        "print(pass(1, nil, 3)) print(pass())\n",
        "1\t2\t3\t3\t3\n5\n1\tnil\t3\n\n");
    expect_output(
        "local function down(n, ...) if n == 0 then return ... end "
        "local k = function() return n end "
        "return down(n - 1, k(), ...) end\n"
        "print(down(5))\n",
        "1\t2\t3\t4\t5\n");
    expect_output(
        "local t = {10, 20, 30, k = 'v'}\n"
        "for i, v in ipairs(t) do write(i, '=', v, ' ') end print()\n"
        "local n = 0 for k, v in pairs(t) do n += 1 t[k] = nil end\n"
        "print(n, next(t))\n"
        "for _, v in {4, 5} do write(v) end print()\n",
        "1=10 2=20 3=30 \n4\tnil\n45\n");
    expect_output(
        "local f = {} for i, v in ipairs({7, 8, 9}) do "
        "if v == 8 then continue end f[#f + 1] = function() return v end end\n"
        "print(#f, f[1](), f[2]())\n"
        "local s = 0 for i = 1, 10 do if i % 2 == 0 then continue end s += i end\n"
        "local j = 0 while j < 5 do j += 1 if j < 5 then continue end s += 100 end\n"
        "print(s)\n",
        "2\t7\t9\n125\n");
    expect_output(
        "local x = 10 x -= 1 x *= 2 x /= 3 x ^= 2 x %= 10 x //= 2 print(x)\n"
        "local s = 'a' s ..= 'b' .. 'c' print(s, 1 != 2)\n"
        "local calls = 0 local t = {5} local function at() calls += 1 "
        "return t end at()[1] += 1 print(t[1], calls)\n"
        "local continue = 1 continue = continue + 1 print(continue)\n",
        "3\nabc\ttrue\n6\t1\n2\n");
    expect_output(
        "print(pcall(function() return 1, 2 end))\n"
        "print(pcall(function() error('boom') end))\n"
        "local ok, e = pcall(function() error({code = 7}) end) print(ok, e.code)\n"
        "print(pcall(function() local x = nil; return x.y end))\n"
        "print(pcall(error))\n"
        "local function inf() return inf() end\n"
        "print((pcall(inf)))\n"
        "print(pcall(pcall, error, 'x'))\n",
        "true\t1\t2\nfalse\t2:29: boom\nfalse\t7\n"
        "false\t4:47: attempt to index a nil value\nfalse\tnil\n"
        "false\ntrue\tfalse\tx\n");
    expect_output(
        "local get local ok = pcall(function() local v = 'kept' "
        "get = function() return v end error('x') end)\n"
        "local a, b, c = 1, 2, 3 print(ok, get())\n",
        "false\tkept\n");
    expect_output(
        "print(type(1), type('s'), type({}), type(print), type(nil))\n"
        "print(tostring(12) .. '!', tonumber(' 0x10 '), tonumber('ff', 16), "
        "tonumber('12a'), tonumber('inf'))\n",
        "number\tstring\ttable\tfunction\tnil\n12!\t16\t255\tnil\tnil\n");
    expect_output(
        "print(math.floor(3.7), math.ceil(3.2), math.max(1, 9, 4), "
        "math.min(5, 2), math.round(2.567, 2), math.clamp(15, 0, 10))\n"
        "local r = math.random(3, 5) print(r >= 3 and r <= 5, math.pi > 3.14)\n",
        "3\t4\t9\t2\t2.57\t10\ntrue\ttrue\n");
    expect_output(
        "local s = 'Hello, World'\n"
        "print(#s, s:upper(), s:sub(1, 5), s:sub(-5), s:find('World'))\n"
        "local parts = ('a,b,,c'):split(',') print(#parts, parts[3] == '')\n"
        "print(table.concat((' x  y '):split(), '|'), ('  t '):trim() .. '.')\n"
        "print(s:replace('l', 'L'))\n"
        "print(string.format('%d|%5.2f|%-4s|%04x|%%', 42, 3.14159, 'ab', 255))\n",
        "12\tHELLO, WORLD\tHello\tWorld\t8\t12\n4\ttrue\nx|y\tt.\n"
        "HeLLo, WorLd\t3\n42| 3.14|ab  |00ff|%\n");
    expect_output(
        "local t = {5, 2, 8, 1} table.sort(t) print(table.concat(t, ' '))\n"
        "table.sort(t, function(a, b) return a > b end) "
        "print(table.concat(t, ' '))\n"
        "table.insert(t, 1, 100) table.insert(t, 0) "
        "print(table.remove(t, 1), table.remove(t), table.concat(t, ' '))\n"
        "local d = table.map(t, function(v) return v * 2 end)\n"
        "local e = table.filter(d, function(v) return v > 3 end)\n"
        "print(table.concat(e, ' '), table.reduce(t, function(a, b) "
        "return a + b end))\n"
        "print(unpack(table.slice(t, 2, 3)))\n"
        "print(table.contains(t, 8), table.index_of(t, 5), "
        "table.count({a = 1, b = 2}))\n",
        "1 2 5 8\n8 5 2 1\n100\t0\t8 5 2 1\n16 10 4\t16\n5\t2\ntrue\t2\t2\n");
    expect_error("error('bad thing')", 1, 6, "bad thing");
    expect_error("math.floor('x')", 1, 11, "number expected, got string");
    expect_error("assert(1 == 2, 'nope')", 1, 7, "nope");
    expect_error("for x in 5 do end", 1, 1, "attempt to iterate over a number");
    expect_error("table.sort({1, 'a'})", 1, 11, "attempt to compare");
    expect_error("table.map({1}, function() local x = nil + 1 end)", 1, 41,
                 "attempt to perform arithmetic");
    expect_error("repeat continue until true", 1, 8,
                 "continue is not supported in repeat-until");
}

static void test_os_realtime(void) {
    expect_output("print(type(os.sleep), type(os.key), type(os.ticks))",
                  "function\tfunction\tfunction\n");
    expect_output("local a = os.ticks() os.sleep(30) local d = os.ticks() - a "
                  "print(d >= 25, d < 2000)", "true\ttrue\n");
    expect_error("os.sleep(-1)", 1, 9, "out of range");
    expect_error("os.sleep('a')", 1, 9, "number expected");
}

static void test_buffer(void) {
    /* Function syntax works in every mode. */
    expect_output(
        "local b = buffer.new() buffer.write_u8(b, 255) "
        "buffer.write_i32(b, -2) buffer.write_f32(b, 1.5) "
        "buffer.write_f64(b, 0.1) buffer.write_string(b, 'hi') "
        "print(buffer.len(b), buffer.read_u8(b), buffer.read_i32(b), "
        "buffer.read_f32(b), buffer.read_f64(b), buffer.read_string(b))",
        "20\t255\t-2\t1.5\t0.1\thi\n");
    expect_output("local b = buffer.new(4) print(type(b), #b, buffer.len(b))",
                  "buffer\t4\t4\n");
    expect_error("buffer.new(-1)", 1, 11, "integer in");
    expect_error("local b = buffer.new(1) buffer.write_u8(b, 256)", 1, 40,
                 "integer in [0, 256)");
    expect_error("local b = buffer.new(1) buffer.write_u8(b, 1.5)", 1, 40,
                 "integer in");
    expect_error("local b = buffer.new(3) buffer.read_i32(b)", 1, 40,
                 "past the end");
    expect_error("buffer.read_u8({})", 1, 15, "buffer expected");
    if (test_mode != LIRA_EXEC_VM) {
        return;
    }
    expect_output("local b = buffer.new() b:write_u32(0x04030201) "
                  "local s = b:to_string() print(s:byte(1), s:byte(4), #s)",
                  "1\t4\t4\n");
    expect_output("local b = buffer.new() "
                  "b:write_i8(-1):write_i16(-300):write_u16(65535)"
                  ":write_i64(-5) "
                  "print(b:read_i8(), b:read_i16(), b:read_u16(), b:read_i64())",
                  "-1\t-300\t65535\t-5\n");
    expect_output("local b = buffer.from('abc') print(b:read_u8(), b:len(), "
                  "b:tell())", "97\t3\t1\t3\n");
    expect_output("local b = buffer.new() b:write_string('abcdef', 3) "
                  "b:write_string('z', 3) print(#b, b:read_string(4), "
                  "b:read_string(2) == '\\0\\0')", "6\tabcz\ttrue\n");
    expect_output("local b = buffer.new(2) b:seek_write(5) b:write_u8(9) "
                  "print(#b, b:tell()) b:seek(5) print(b:read_u8(), b:tell())",
                  "6\t0\t6\n9\t6\t5\n");
    /* Growth, collection and a hot loop through method calls. */
    expect_output("local keep = buffer.new() for i = 1, 3000 do "
                  "keep:write_i32(i) local junk = buffer.new(1000) end "
                  "local s = 0 for i = 1, 3000 do s += keep:read_i32() end "
                  "print(s, #keep)", "4501500\t12000\n");
    expect_output("local b = buffer.new(1) local t = {[b] = 1} "
                  "print(t[b], b == b, b == buffer.new(1))",
                  "1\ttrue\tfalse\n");
}

#ifdef _WIN32
#define PROBE "build\\\\bin\\\\ffiprobe.dll"
#define LIBC "msvcrt.dll"
#define SNPRINTF "_snprintf"
#else
#define PROBE "build/bin/ffiprobe.so"
#define LIBC "libc.so.6"
#define SNPRINTF "snprintf"
#endif
#define LOAD "local lib = ffi.load('" PROBE "') "

static void test_ffi(void) {
    if (test_mode != LIRA_EXEC_VM) {
        expect_error("ffi.load('x')", 1, 9, "not supported with --tree");
        return;
    }
    if (!lira_jit_available()) {
        return;
    }
    expect_output(
        LOAD "local f = lib:bind('probe_ints', 'i64', "
        "{'i32','i32','i32','i32','i32','i32','i32','i32','i32'}) "
        "print(f(1,2,3,4,5,6,7,8,9), type(f), type(lib))",
        "123456789\tfunction\tlibrary\n");
    expect_output(
        LOAD "local t = {} for i = 1, 10 do t[i] = 'f64' end "
        "print(lib:bind('probe_doubles', 'f64', t)(1,2,3,4,5,6,7,8,9,1))",
        "1234567891\n");
    expect_output(
        LOAD "print(lib:bind('probe_floats', 'f32', "
        "{'f32','f32','f32','f32','f32'})(1,2,3,4,5))", "12345\n");
    expect_output(
        LOAD "print(lib:bind('probe_mixed', 'f64', {'i32','f64','u32','f32',"
        "'i64','f64','str','f32','i32'})(1,2,3,4,5,6,'7',8,9))",
        "123456789\n");
    expect_output(
        LOAD "print(lib:bind('probe_negate', 'i32', {'i32'})(5), "
        "lib:bind('probe_u32', 'u32', {'u32'})(-1), "
        "lib:bind('probe_u32', 'i32', {'i32'})(0x80000000), "
        "lib:bind('probe_i64', 'i64', {'i64'})(-3000000000))",
        "-5\t4294967295\t-2147483648\t-6000000000\n");
    expect_output(
        LOAD "local h = lib:bind('probe_hello', 'str', {'i32'}) "
        "print(h(1), h(0))", "hello\tnil\n");
    expect_output(
        LOAD "local off = lib:bind('probe_offset', 'ptr', {'ptr','i32'}) "
        "local b = buffer.from('abcdef') local p = off(b, 2) "
        "print(ffi.string(p), ffi.string(p, 2), "
        "ffi.address(p) - ffi.address(ffi.ptr(b)), "
        "off(nil, 1) == ffi.nullptr, off(p, -2) == ffi.ptr(b), type(p))",
        "cdef\tcd\t2\ttrue\ttrue\tpointer\n");
    expect_output(
        LOAD "local b = buffer.new(4) "
        "print(lib:bind('probe_fill', 'void', {'ptr','i32'})(b, 4)) "
        "print(b:read_u32())", "\n67305985\n");
    /* 'A' + 2 * U+044F + 3 * a surrogate pair */
    expect_output(
        LOAD "local w = lib:bind('probe_wsum', 'u32', {'wstr'}) "
        "local p = lib:bind('probe_wsum', 'u32', {'ptr'}) "
        "local s = 'A\\209\\143\\240\\159\\152\\128' "
        "print(w(s), p(ffi.wstr(s)), w(nil))", "395670\t395670\t0\n");
    expect_output(
        LOAD "local t = {} for i = 1, 7 do t[i] = 'i32' end "
        "print(lib:bind('probe_alignment', 'i32', t)(1,2,3,4,5,6,7))", "0\n");
    /* A variadic C function, with a double among the variadic arguments. */
    expect_output(
        "local c = ffi.load('" LIBC "') local f = c:bind('" SNPRINTF "', 'i32', "
        "{'ptr','i64','str','f64','i32','str'}) local b = buffer.new(64) "
        "local n = f(b, 64, '%.2f/%d/%s', 2.5, 7, 'ok') "
        "print(n, b:read_string())", "9\t2.50/7/ok\n");
    /* Calls from hot code, pcall, and collection of bound functions. */
    expect_output(
        LOAD "local s = 0 for i = 1, 2000 do "
        "local f = lib:bind('probe_negate', 'i32', {'i32'}) s += f(i) end "
        "print(s) s = 0 local f = lib:bind('probe_negate', 'i32', {'i32'}) "
        "for i = 1, 100000 do s -= f(i) end print(s, select(2, pcall(f, 4)))",
        "-2001000\n5000050000\t-4\n");
    expect_error("ffi.load('no_such_library_here')", 1, 9, "cannot load");
    expect_error(LOAD "lib:bind('nope', 'void')", 1, (int)sizeof(LOAD) + 3,
                 "symbol 'nope' not found");
    expect_error(LOAD "lib:bind('probe_u32', 'int')", 1, (int)sizeof(LOAD) + 3,
                 "bad return type");
    expect_error(LOAD "lib:bind('probe_u32', 'u32', {'void'})", 1,
                 (int)sizeof(LOAD) + 3, "bad type of parameter #1");
    expect_output(
        LOAD "local f = lib:bind('probe_u32', 'u32', {'u32'}) "
        "for _, a in ipairs({{}, {1.5}, {'x'}, {1, 2}}) do "
        "print((pcall(f, unpack(a)))) end",
        "false\nfalse\nfalse\nfalse\n");
}

/* `class` builds on metatables, so it needs the VM too. */
static void test_classes(void) {
    if (test_mode == LIRA_EXEC_TREE) {
        expect_error("class A end", 1, 1,
                     "classes are not supported yet by --tree");
        return;
    }
    /* Field defaults, init, methods, inheritance and super. */
    expect_output(
        "class Entity\n"
        "  alive = true\n"
        "  tags = {}\n"
        "  function init(name) self.name = name end\n"
        "  function describe() return 'entity ' .. self.name end\n"
        "  function __tostring() return self:describe() end\n"
        "end\n"
        "class Enemy : Entity\n"
        "  hp = 100\n"
        "  function init(name, dmg) super.init(name) self.dmg = dmg end\n"
        "  function describe() return 'enemy ' .. super.describe() end\n"
        "  function hit(n) self.hp -= n end\n"
        "end\n"
        "local class Boss : Enemy\n"
        "  phase = 1\n"
        "  function hit(n) super:hit(n / 2) end\n"
        "end\n"
        "local e, b = Enemy('orc', 5), Boss('dragon', 50)\n"
        "for i = 1, 5 do e:hit(2) b:hit(4) end\n"
        "print(e, e.hp, e.dmg, e.alive, e.phase, getmetatable(e) == Enemy)\n"
        "print(b, b.hp, b.phase, b.tags == e.tags, rawget(Boss, 'phase'))\n",
        "enemy entity orc\t90\t5\ttrue\tnil\ttrue\n"
        "enemy entity dragon\t90\t1\tfalse\tnil\n");
    /* A class without init or defaults; a class is a table. */
    expect_output(
        "class P end local p = P(1, 2) print(getmetatable(p) == P, "
        "getmetatable(P), next(p), type(P), type(p))\n"
        "class Q : P end print(getmetatable(getmetatable(Q())).__index == P)\n",
        "true\tnil\tnil\ttable\ttable\ntrue\n");
    /* Metamethods declared in a class are inherited. */
    expect_output(
        "class Vec\n"
        "  function init(x) self.x = x end\n"
        "  function __add(o) return Vec(self.x + o.x) end\n"
        "  function __eq(o) return self.x == o.x end\n"
        "  function __lt(o) return self.x < o.x end\n"
        "  function __len() return self.x end\n"
        "  function __call(k) return self.x * k end\n"
        "end\n"
        "class Sub : Vec end\n"
        "local s = Sub(1) + Sub(2)\n"
        "print(s.x, s == Vec(3), Sub(1) < Sub(2), #Sub(9), Sub(4)(10), "
        "getmetatable(s) == Vec)\n",
        "3\ttrue\ttrue\t9\t40\ttrue\n");
    /* Constructing from a constructor does not use the C stack. */
    expect_output(
        "class Node\n"
        "  function init(n) self.n = n if n > 0 then self.next = Node(n - 1) "
        "end end\n"
        "end\n"
        "class Deep : Node x = 1 end\n"
        "local function len(node) local c = 0 while node do c += 1 "
        "node = node.next end return c end\n"
        "print(len(Node(3000)), len(Deep(2000)))\n",
        "3001\t2001\n");
    /* Hot construction, with and without defaults. */
    expect_output(
        "class A function init(v) self.v = v end end\n"
        "class B : A k = 2 end\n"
        "local sum = 0\n"
        "for i = 1, 20000 do sum += A(i).v + B(i).k end\n"
        "print(sum)\n",
        "200050000\n");
    /* Varargs, several classes from one function, captured loop locals. */
    expect_output(
        "class V function init(...) self.n = select('#', ...) end end\n"
        "local function make(step)\n"
        "  local class C\n"
        "    n = step\n"
        "    function add() self.n += step return self end\n"
        "  end\n"
        "  return C\n"
        "end\n"
        "local A, B = make(1), make(10)\n"
        "print(V(1, nil, 3).n, A():add().n, B():add().n, A == B)\n"
        "local made = {}\n"
        "for i = 1, 3 do local class K v = i w = self.v * 2 end made[i] = K "
        "end\n"
        "print(made[1]().w, made[2]().w, made[3]().w)\n",
        "3\t2\t20\tfalse\n2\t4\t6\n");
    /* super is the parent of the class being written. */
    expect_output(
        "class A function who() return 'A' .. self.v end "
        "function pair(x, y) return x, y end end\n"
        "class B : A v = 1 function who() local f = function() "
        "return super.who() end return 'B' .. f() end\n"
        "  function pair(...) return super.pair(...) end end\n"
        "class C : B function who() return 'C' .. super.who() end end\n"
        "print(C():who(), B():pair(1, 2))\n",
        "CBA1\t1\t2\n");
    /* Literal defaults are copied in; computed ones run as code. Either way
     * the nearest declaration wins and instances do not share them. */
    expect_output(
        "class A x = 1 y = 'a' z = -2 t = false end\n"
        "class B : A y = 'b' w = {} end\n"
        "class C : B x = 3 end\n"
        "class D : A x = 4 z = nil end\n"
        "class E : D v = 5 end\n"
        "class F : A x = 9 extra = 'f' end\n"
        "local function show(o) print(o.x, o.y, o.z, o.t, o.v, o.extra) end\n"
        "local a = A() a.x = 100\n"
        "for _ = 1, 200 do A() B() C() D() E() F() end\n"
        "show(A()) show(B()) show(C()) show(D()) show(E()) show(F())\n"
        "print(B().w ~= B().w, C().w ~= nil)\n",
        "1\ta\t-2\tfalse\tnil\tnil\n"
        "1\tb\t-2\tfalse\tnil\tnil\n"
        "3\tb\t-2\tfalse\tnil\tnil\n"
        "4\ta\tnil\tfalse\tnil\tnil\n"
        "4\ta\tnil\tfalse\t5\tnil\n"
        "9\ta\t-2\tfalse\tnil\tf\n"
        "true\ttrue\n");
    /* Instances that outgrow their defaults, or drop them. */
    expect_output(
        "class G a = 1 b = 2\n"
        "  function init(n) self.a = nil for i = 1, n do self['k' .. i] = i "
        "end end\n"
        "end\n"
        "local function count(o) local c = 0 for _ in pairs(o) do c += 1 end "
        "return c end\n"
        "print(count(G(100)), count(G(0)), count(G(3)), G(2).b)\n",
        "101\t1\t4\t2\n");
    /* `class` and `super` are still ordinary names elsewhere. */
    expect_output(
        "local class = 5 local super = 3 print(class + super)\n"
        "class = print class 's'\n",
        "8\ns\n");
    /* init may be added later, be a builtin, or come from __index. */
    expect_output(
        "class L end function L.init(self, v) self.v = v end print(L(7).v)\n"
        "class N end N.init = rawset print(type(N('k', 1).k), N('k', 2).k)\n"
        "class I x = 4 end setmetatable(I, {__index = function(_, k)\n"
        "  if k == 'init' then return function(s) s.y = s.x end end end})\n"
        "print(I().y)\n"
        "class R function init() return 99 end end print(type(R()))\n"
        "print(pcall(function() return R().nope.x end))\n"
        "print((pcall(R)))\n",
        "7\nnumber\t2\n4\ntable\n"
        "false\t7:39: attempt to index a nil value\ntrue\n");
    expect_error("class A : missing end", 1, 1,
                 "class parent must be a table, got nil");
    expect_error("class A : A end", 1, 1, "class parent must be a table");
    expect_error("class A function f() return super.f() end end", 1, 29,
                 "'super' used in a class that has no parent");
    expect_error("class B end class A : B function f() super() end end", 1, 43,
                 "call the parent's method as super.name(...)");
    expect_error("class B end class A : B function f() super = 1 end end", 1,
                 38, "cannot assign to 'super'");
    expect_error("class A end A.init = 5 A()", 1, 25,
                 "attempt to call a number value");
    expect_error("class A function init() A() end end A()", 1, 26,
                 "stack overflow");
    expect_error("class A end A.init = A A()", 1, 25, "stack overflow");
}

int main(void) {
    int pass;
    for (pass = 0; pass < 3; pass++) {
        test_mode = pass == 2 ? LIRA_EXEC_TREE : LIRA_EXEC_VM;
        test_jit = pass == 1;
        test_value_api();
        test_print_and_numbers();
        test_arithmetic_and_logic();
        test_scopes_and_assignment();
        test_if_statement();
        test_while_and_repeat();
        test_numeric_for();
        test_return_and_break_semantics();
        test_runtime_errors();
        test_functions_and_calls();
        test_closures_and_upvalues();
        test_tables();
        test_methods_and_function_statements();
        test_concat_and_length();
        test_function_runtime_errors();
        test_deferred_features();
        test_global_persistence();
        test_scope_exits_and_temporaries();
        test_closure_survives_error();
        test_native_paths();
        test_fast_paths();
        test_metatables();
        test_classes();
        test_language_additions();
        test_os_realtime();
        test_buffer();
        test_ffi();
    }
    test_jit_compiles_hot_code();
    return test_summary("test_interp");
}
