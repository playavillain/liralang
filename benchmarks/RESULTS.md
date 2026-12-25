# Benchmarks: tree-walker, bytecode VM, JIT

Run with `make bench` (`mingw32-make bench` on Windows). Best of three.
Measured on Linux x86_64, gcc 13.3.0, `-O2`; numbers differ between machines.

| Script | What it stresses | tree, s | VM, s | JIT, s | JIT vs VM |
|---|---|---|---|---|---|
| fib.lira | recursive calls | 0.342 | 0.057 | 0.053 | 1.1x |
| primes.lira | nested loops, arithmetic | 2.102 | 0.325 | 0.092 | 3.5x |
| loop.lira | numeric loop | 2.447 | 0.502 | 0.109 | 4.6x |
| tables.lira | tables and GC | 0.173 | 0.052 | 0.040 | 1.3x |
| fields.lira | field reads and writes | 0.940 | 0.151 | 0.067 | 2.3x |
| methods.lira | method calls | 0.423 | 0.068 | 0.047 | 1.4x |
| calls.lira | function calls | 0.673 | 0.073 | 0.057 | 1.3x |
| records.lira | building small tables | 0.177 | 0.050 | 0.037 | 1.4x |
| strings.lira | string building | 0.080 | 0.038 | 0.038 | 1.0x |

The JIT compiles arithmetic, branches, loops, field and array access and table
constructors. Calls, returns, closures, string concatenation and most garbage
collection work still run in the VM's C code, so the JIT helps little where
they dominate.
