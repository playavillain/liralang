/* Times each script on the tree-walker, the VM and the VM with JIT (best of 3, CPU time).
 * Run from the project root: make bench */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "arena.h"
#include "interp.h"
#include "jit.h"
#include "parser.h"

static double run(const char *source, LiraExecMode mode, int jit, FILE *out) {
    LiraArena arena;
    LiraError error;
    LiraBlock *chunk;
    LiraInterpreter *interp;
    clock_t start;
    double seconds;

    lira_arena_init(&arena);
    lira_error_clear(&error);
    chunk = lira_parse(source, "<bench>", &arena, &error);
    interp = lira_interp_new(&arena, out);
    if (!chunk || !interp) {
        fprintf(stderr, "setup failed: %s\n", error.message);
        exit(1);
    }
    lira_interp_set_mode(interp, mode);
    lira_interp_set_jit(interp, jit, LIRA_JIT_THRESHOLD);
    start = clock();
    if (!lira_interp_run(interp, chunk, &error)) {
        fprintf(stderr, "run failed: %s\n", error.message);
        exit(1);
    }
    seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    lira_interp_free(interp);
    lira_arena_free(&arena);
    return seconds;
}

int main(void) {
    static const char *const names[] = {"fib",    "primes",  "loop",
                                        "tables", "fields",  "methods",
                                        "calls",  "records", "strings",
                                        "objects", "classes"};
    size_t n;
    printf("%-8s %9s %9s %9s %11s\n", "script", "tree, s", "vm, s", "jit, s",
           "jit vs vm");
    for (n = 0; n < sizeof names / sizeof names[0]; n++) {
        char path[64];
        static char source[4096];
        double best[3] = {1e30, 1e30, 1e30};
        size_t length;
        FILE *file;
        FILE *out = tmpfile();
        int i;
        int mode;
        int tree;
        snprintf(path, sizeof path, "benchmarks/%s.lira", names[n]);
        file = fopen(path, "rb");
        if (!file || !out) {
            fprintf(stderr, "cannot open %s\n", path);
            return 1;
        }
        length = fread(source, 1, sizeof source - 1, file);
        source[length] = '\0';
        fclose(file);
        /* Metatables and classes need the VM. */
        tree = !strstr(source, "setmetatable") && !strstr(source, "\nclass ");
        for (i = 0; i < 3; i++) {
            for (mode = tree ? 0 : 1; mode < 3; mode++) {
                double s = run(source, mode ? LIRA_EXEC_VM : LIRA_EXEC_TREE,
                               mode == 2, out);
                if (s < best[mode]) {
                    best[mode] = s;
                }
            }
        }
        fclose(out);
        if (tree) {
            printf("%-8s %9.3f", names[n], best[0]);
        } else {
            printf("%-8s %9s", names[n], "-");
        }
        printf(" %9.3f %9.3f %10.2fx\n", best[1], best[2],
               best[1] / (best[2] > 0 ? best[2] : 1e-9));
    }
    return 0;
}
