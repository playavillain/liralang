# Benchmarks: tree-walker, bytecode VM, JIT

Run with `make bench` (`mingw32-make bench` on Windows). Best of three.
Measured on Linux x86_64, gcc 13.3.0, `-O2`; numbers differ between machines.

| Script | What it stresses | tree, s | VM, s | JIT, s | JIT vs VM |
|---|---|---|---|---|---|
| fib.lira | recursive calls | 0.451 | 0.076 | 0.067 | 1.1x |
| primes.lira | nested loops, arithmetic | 2.692 | 0.472 | 0.109 | 4.3x |
| loop.lira | numeric loop | 3.117 | 0.629 | 0.138 | 4.6x |
| tables.lira | tables and GC | 0.195 | 0.064 | 0.042 | 1.5x |
| fields.lira | field reads and writes | 1.125 | 0.185 | 0.032 | 5.8x |
| methods.lira | method calls | 0.514 | 0.087 | 0.046 | 1.9x |
| calls.lira | function calls | 0.774 | 0.098 | 0.071 | 1.4x |
| records.lira | building small tables | 0.228 | 0.068 | 0.049 | 1.4x |
| strings.lira | string building | 0.099 | 0.050 | 0.042 | 1.2x |
| objects.lira | metatables: methods, operators | - | 0.128 | 0.084 | 1.5x |

The JIT compiles arithmetic, branches, loops, field and array access and table
constructors. Calls, returns, closures, string concatenation, metamethods that
run Lira code and most garbage collection work still run in the VM's C code, so
the JIT helps little where they dominate. `-` marks a script the tree-walker
cannot run.
