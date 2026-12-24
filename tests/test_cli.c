#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define LIRA_BIN "build\\bin\\lira.exe"
#define CLI_OUT "build\\test_cli_out.tmp"
#define CLI_ERR "build\\test_cli_err.tmp"
#define CLI_SCRIPT "build\\test_cli_script.lira"
#define CLI_DUMP "build\\test_cli_dump.lira"
#define CLI_STDIN "build\\test_cli_stdin.lira"
#define CLI_RUNTIME_ERR "build\\test_cli_runtime.lira"
#define CLI_MISSING "build\\test_cli_missing.lira"
#define CLI_HELLO "scripts\\hello.lira"
#define CLI_EXPRESSIONS "examples\\expressions.lira"
#define CLI_OBJECTS "scripts\\objects.lira"
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#define LIRA_BIN "build/bin/lira"
#define CLI_OUT "build/test_cli_out.tmp"
#define CLI_ERR "build/test_cli_err.tmp"
#define CLI_SCRIPT "build/test_cli_script.lira"
#define CLI_DUMP "build/test_cli_dump.lira"
#define CLI_STDIN "build/test_cli_stdin.lira"
#define CLI_RUNTIME_ERR "build/test_cli_runtime.lira"
#define CLI_MISSING "build/test_cli_missing.lira"
#define CLI_HELLO "scripts/hello.lira"
#define CLI_EXPRESSIONS "examples/expressions.lira"
#define CLI_OBJECTS "scripts/objects.lira"
#endif

#include "test_util.h"

static int write_file(const char *path, const char *content) {
    FILE *file = fopen(path, "wb");
    size_t length = strlen(content);
    int ok;
    if (!file) {
        return 0;
    }
    ok = fwrite(content, 1u, length, file) == length;
    if (fclose(file) != 0) {
        ok = 0;
    }
    return ok;
}

static int read_file(const char *path, char *buffer, size_t buffer_size) {
    FILE *file = fopen(path, "rb");
    size_t read;
    size_t i;
    size_t out = 0;
    if (!file || !buffer || buffer_size == 0) {
        if (file) {
            fclose(file);
        }
        return 0;
    }
    read = fread(buffer, 1u, buffer_size - 1u, file);
    fclose(file);
    /* Normalize CRLF from Windows text-mode stdout to LF. */
    for (i = 0; i < read; i++) {
        if (buffer[i] == '\r' && i + 1u < read && buffer[i + 1u] == '\n') {
            continue;
        }
        buffer[out++] = buffer[i];
    }
    buffer[out] = '\0';
    return 1;
}

static int run_cli(const char *args, char *out, size_t out_size, char *err,
                   size_t err_size) {
    char command[4096];
    int written;
    int status;
    int exit_code = -1;
    if (out && out_size > 0) {
        out[0] = '\0';
    }
    if (err && err_size > 0) {
        err[0] = '\0';
    }
    written = snprintf(command, sizeof command, "%s %s > %s 2> %s", LIRA_BIN,
                       args, CLI_OUT, CLI_ERR);
    if (written < 0 || (size_t)written >= sizeof command) {
        return -1;
    }
    status = system(command);
    if (status == -1) {
        return -1;
    }
#ifdef _WIN32
    exit_code = status;
#else
    if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
    }
#endif
    if (out && out_size > 0 && !read_file(CLI_OUT, out, out_size)) {
        out[0] = '\0';
    }
    if (err && err_size > 0 && !read_file(CLI_ERR, err, err_size)) {
        err[0] = '\0';
    }
    remove(CLI_OUT);
    remove(CLI_ERR);
    return exit_code;
}

static void test_cli_execute_inline(void) {
    char out[4096];
    char err[4096];
    int code = run_cli("-e \"print(6 * 7)\"", out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out, "42\n");
    CHECK_STR_EQ(err, "");

    code = run_cli("--version", out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK(strstr(out, "0.7.0") != NULL);
    CHECK(strstr(out, "0.7.0") != NULL);
    CHECK_STR_EQ(err, "");

    code = run_cli("--help", out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK(strstr(out, "Usage: lira") != NULL);
    CHECK(strstr(out, "0.7.0") != NULL);
    CHECK_STR_EQ(err, "");
}

static void test_cli_jit_options(void) {
    char out[4096];
    char err[4096];
    CHECK(run_cli("--no-jit --jit-stats -e \"local s = 0 for i = 1, 500 do "
                  "s = s + i end print(s)\"",
                  out, sizeof out, err, sizeof err) == 0);
    CHECK(strstr(out, "125250") != NULL);
    CHECK(strstr(err, "jit: 0 function(s)") != NULL);
}

static void test_cli_sample_scripts(void) {
    char out[4096];
    char err[4096];
    int code = run_cli(CLI_HELLO, out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out,
                 "Hello from Lira!\n"
                 "sum(fib(1..10)) =\t143\n"
                 "values:\t1\t2\t3\n");
    CHECK_STR_EQ(err, "");

    code = run_cli(CLI_EXPRESSIONS, out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out, "55\t3\t4\t11\n");
    CHECK_STR_EQ(err, "");

    code = run_cli(CLI_OBJECTS, out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out,
                 "Alice: 100\n"
                 "deposit:\t150\tafter:\tAlice: 150\n"
                 "item\t1\tpen\n"
                 "item\t2\tbook\n"
                 "item\t3\tlamp\n"
                 "Lira tags:\t3\tfast\t3\n");
    CHECK_STR_EQ(err, "");
}

static void test_cli_execute_file(void) {
    char out[4096];
    char err[4096];
    const char *script =
        "local sum = 0\n"
        "for i = 1, 5 do\n"
        "  sum = sum + i\n"
        "end\n"
        "if sum == 15 then\n"
        "  print(\"sum\", sum)\n"
        "else\n"
        "  print(\"bad\")\n"
        "end\n";
    int code;
    CHECK(write_file(CLI_SCRIPT, script));
    code = run_cli(CLI_SCRIPT, out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out, "sum\t15\n");
    CHECK_STR_EQ(err, "");
    remove(CLI_SCRIPT);
}

static void test_cli_stdin(void) {
    char out[4096];
    char err[4096];
    int code;
    CHECK(write_file(CLI_STDIN,
                     "local x = 4\nif x % 2 == 0 then print(\"even\") end\n"));
    code = run_cli("- < " CLI_STDIN, out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out, "even\n");
    CHECK_STR_EQ(err, "");
    remove(CLI_STDIN);
}

static void test_cli_dump_modes(void) {
    char out[4096];
    char err[4096];
    int code = run_cli("--dump-ast -e \"return 1 + 2 * 3\"", out, sizeof out,
                       err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out,
                 "(chunk\n"
                 "  (return (values (binary + (number 1) (binary * (number 2) (number 3)))))\n"
                 ")\n");
    CHECK_STR_EQ(err, "");

    CHECK(write_file(CLI_DUMP, "print(123)\n"));
    code = run_cli("--dump-ast " CLI_DUMP, out, sizeof out, err, sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out,
                 "(chunk\n"
                 "  (call (name print) (args (number 123)))\n"
                 ")\n");
    CHECK_STR_EQ(err, "");
    remove(CLI_DUMP);

    code = run_cli("--tokens -e \"local x = 1\"", out, sizeof out, err,
                   sizeof err);
    CHECK(code == 0);
    CHECK(strstr(out, "local") != NULL);
    CHECK(strstr(out, "number") != NULL);
    CHECK(strstr(out, "end of file") != NULL);
    CHECK_STR_EQ(err, "");
}

static void test_cli_errors(void) {
    char out[4096];
    char err[4096];
    int code = run_cli("-e \"if true then\"", out, sizeof out, err, sizeof err);
    CHECK(code == 1);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "<command>:1:13: error: expected 'end'") != NULL);

    code = run_cli("-e \"print(1 + nil)\"", out, sizeof out, err, sizeof err);
    CHECK(code == 1);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "<command>:1:9: error: attempt to perform arithmetic on a nil value") != NULL);

    code = run_cli("-e \"local t = {} t[nil] = 1\"", out, sizeof out, err,
                   sizeof err);
    CHECK(code == 1);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "<command>:1:15: error: table index is nil") != NULL);

    code = run_cli("--tree -e \"for k in pairs({}) do end\"", out, sizeof out, err,
                   sizeof err);
    CHECK(code == 1);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "generic for loops are not supported yet by --tree") != NULL);

    CHECK(write_file(CLI_RUNTIME_ERR,
                     "local x = 1\nprint(x + nil)\n"));
    code = run_cli(CLI_RUNTIME_ERR, out, sizeof out, err, sizeof err);
    CHECK(code == 1);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "test_cli_runtime.lira:2:9: error: attempt to perform arithmetic on a nil value") != NULL);
    remove(CLI_RUNTIME_ERR);

    remove(CLI_MISSING);
    code = run_cli(CLI_MISSING, out, sizeof out, err, sizeof err);
    CHECK(code == 2);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "cannot read") != NULL);

    /* Regression: an embedded NUL byte silently truncated the script. */
    {
        FILE *file = fopen(CLI_RUNTIME_ERR, "wb");
        CHECK(file != NULL);
        if (file) {
            fwrite("print(1)\0print(2)\n", 1u, 18u, file);
            fclose(file);
        }
        code = run_cli(CLI_RUNTIME_ERR, out, sizeof out, err, sizeof err);
        CHECK(code == 2);
        CHECK_STR_EQ(out, "");
        CHECK(strstr(err, "contains a NUL byte") != NULL);
        remove(CLI_RUNTIME_ERR);
    }

    code = run_cli("--no-such-option", out, sizeof out, err, sizeof err);
    CHECK(code == 2);
    CHECK_STR_EQ(out, "");
    CHECK(strstr(err, "unknown option") != NULL);
}

static void test_cli_key_from_stdin(void) {
    char out[4096];
    char err[4096];
    int code;
    /* Redirected input: os.key() reads it byte by byte, then returns nil. */
    CHECK(write_file(CLI_SCRIPT,
                     "local t = {} for i = 1, 20 do local k = os.key() "
                     "if k then t[#t + 1] = k end end "
                     "print(table.concat(t, ','))\n"));
    CHECK(write_file(CLI_STDIN, "a \xd1\x8f\n"));
    code = run_cli(CLI_SCRIPT " < " CLI_STDIN, out, sizeof out, err,
                   sizeof err);
    CHECK(code == 0);
    CHECK_STR_EQ(out, "a, ,\xd1\x8f,enter\n");
    remove(CLI_SCRIPT);
    remove(CLI_STDIN);
}

#ifdef _WIN32
#define MAKE_DIR(p) _mkdir(p)
#define REMOVE_DIR(p) _rmdir(p)
#else
#define MAKE_DIR(p) mkdir(p, 0777)
#define REMOVE_DIR(p) rmdir(p)
#endif

#define MOD_DIR "build/modtest"
#define MOD_PKG "build/modtest/game"

static void run_main(const char *code_text, int want_code, const char *want_out,
                     const char *want_err) {
    char out[4096];
    char err[4096];
    int code;
    CHECK(write_file(MOD_DIR "/main.lira", code_text));
    code = run_cli(MOD_DIR "/main.lira", out, sizeof out, err, sizeof err);
    CHECK(code == want_code);
    CHECK_STR_EQ(out, want_out);
    if (want_err) {
        CHECK(strstr(err, want_err) != NULL);
        if (!strstr(err, want_err)) {
            fprintf(stderr, "  stderr was: %s\n", err);
        }
    } else {
        CHECK_STR_EQ(err, "");
    }
}

static void test_cli_require(void) {
    static const char *const files[][2] = {
        {MOD_PKG "/player.lira",
         "local name = ...\n"
         "print('loading ' .. name)\n"
         "local P = { hp = 100 }\n"
         "function P.hit(n) P.hp -= n return P.hp end\n"
         "function P.boom() local x = nil return x.y end\n"
         "return P\n"},
        {MOD_DIR "/quiet.lira", "\xEF\xBB\xBF" "side = 7\n"},
        {MOD_DIR "/keep_long_name.lira", "saved = ...\n"},
        {MOD_DIR "/a.lira", "return require('b')\n"},
        {MOD_DIR "/b.lira", "return require('a')\n"},
        {MOD_DIR "/broken.lira", "local = 1\n"},
        {MOD_DIR "/thrower.lira", "error({ code = 42 })\n"},
        {MOD_DIR "/main.lira", ""}};
    size_t i;
    MAKE_DIR(MOD_DIR);
    MAKE_DIR(MOD_PKG);
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        CHECK(write_file(files[i][0], files[i][1]));
    }
    run_main("local P = require('game.player')\n"
             "P.hit(30)\n"
             "print(require('game.player').hp, package.loaded['game.player'] == P)\n",
             0, "loading game.player\n70\ttrue\n", NULL);
    run_main("print(require('game/player.lira').hp)\n", 0,
             "loading game/player.lira\n100\n", NULL);
    run_main("print(require('quiet'), side, require('quiet'))\n", 0,
             "true\t7\ttrue\n", NULL);
    /* `...` must survive after the string that named the module is gone. */
    run_main("do require('keep' .. '_long_name') end\n"
             "package.loaded['keep' .. '_long_name'] = nil\n"
             "for i = 1, 20000 do local t = { 'junk' .. i } end\n"
             "print(saved)\n",
             0, "keep_long_name\n", NULL);
    run_main("require('a')\n", 1, "", "circular require: a -> b -> a");
    run_main("print((pcall(require, 'a')))\nprint((pcall(require, 'a')))\n", 0,
             "false\nfalse\n", NULL);
    run_main("require('nope')\n", 1, "", "module 'nope' not found");
    run_main("require('broken')\n", 1, "", "broken.lira:1:7:");
    run_main("local ok, e = pcall(require, 'thrower') print(ok, e.code)\n", 0,
             "false\t42\n", NULL);
    /* Errors point into the module, also for calls made later. */
    run_main("local P = require('game.player')\nP.boom()\n", 1,
             "loading game.player\n", "player.lira:5:");
    run_main("local P = require('game.player')\n"
             "local ok, e = pcall(P.boom)\n"
             "print(e:contains('player.lira:5:'))\n"
             "local x = nil print(x.y)\n",
             1, "loading game.player\ntrue\n", "main.lira:4:");
    /* JIT: a hot loop that loads a module adding new globals. */
    run_main("local s = 0\n"
             "for i = 1, 500 do s += i if i == 300 then require('quiet') end end\n"
             "print(s, side)\n",
             0, "125250\t7\n", NULL);
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        remove(files[i][0]);
    }
    REMOVE_DIR(MOD_PKG);
    REMOVE_DIR(MOD_DIR);
}

int main(void) {
    test_cli_execute_inline();
    test_cli_execute_file();
    test_cli_sample_scripts();
    test_cli_key_from_stdin();
    test_cli_require();
    test_cli_jit_options();
    test_cli_stdin();
    test_cli_dump_modes();
    test_cli_errors();
    remove(CLI_OUT);
    remove(CLI_ERR);
    return test_summary("test_cli");
}
