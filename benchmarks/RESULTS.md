# Benchmarks: tree-walker, bytecode VM, JIT

Run with `make bench` (`mingw32-make bench` on Windows). Best of three.
Measured on Linux x86_64, gcc 13.3.0, `-O2`; numbers differ between machines.

| Script | What it stresses | tree, s | VM, s | JIT, s | JIT vs VM |
|---|---|---|---|---|---|
| fib.lira | recursive calls | 0.601 | 0.105 | 0.095 | 1.1x |
| primes.lira | nested loops, arithmetic | 3.331 | 0.651 | 0.158 | 4.1x |
| loop.lira | numeric loop | 3.621 | 0.718 | 0.146 | 4.9x |
| tables.lira | tables and GC | 0.305 | 0.125 | 0.131 | 1.0x |

The JIT helps little where calls, table allocation and garbage collection
dominate, because those stay in the VM's C code.
