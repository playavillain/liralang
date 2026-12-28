# Benchmarks: tree-walker, bytecode VM, JIT

Run with `make bench` (`mingw32-make bench` on Windows). Best of three.
Measured on Linux x86_64, gcc 13.3.0, `-O2`; numbers differ between machines.

| Script | What it stresses | tree, s | VM, s | JIT, s | JIT vs VM |
|---|---|---|---|---|---|
| fib.lira | recursive calls | 0.402 | 0.070 | 0.059 | 1.2x |
| primes.lira | nested loops, arithmetic | 2.409 | 0.467 | 0.110 | 4.2x |
| loop.lira | numeric loop | 2.760 | 0.617 | 0.125 | 4.9x |
| tables.lira | tables and GC | 0.204 | 0.062 | 0.044 | 1.4x |
| fields.lira | field reads and writes | 1.072 | 0.176 | 0.035 | 5.1x |
| methods.lira | method calls | 0.454 | 0.078 | 0.041 | 1.9x |
| calls.lira | function calls | 0.692 | 0.100 | 0.065 | 1.5x |
| records.lira | building small tables | 0.199 | 0.064 | 0.043 | 1.5x |
| strings.lira | string building | 0.095 | 0.046 | 0.038 | 1.2x |
| objects.lira | metatables: methods, operators | - | 0.121 | 0.073 | 1.7x |
| classes.lira | classes: construction, inheritance, `super` | - | 0.150 | 0.120 | 1.2x |

The JIT compiles arithmetic, branches, loops, field and array access and table
constructors. Calls, returns, closures, string concatenation, metamethods that
run Lira code and most garbage collection work still run in the VM's C code, so
the JIT helps little where they dominate. `-` marks a script the tree-walker
cannot run.
