# Lira

**English** · [Русский](README.ru.md)

Lira is a small scripting language written in C99, close to Lua 5.1 in syntax,
with a bytecode VM, a mark-and-sweep garbage collector, an x86_64 JIT and a
built-in FFI. It has no dependencies beyond the C runtime and the system
loader.

```lua
local function counter()
  local n = 0
  return function()
    n += 1
    return n
  end
end

local next_id = counter()
print(next_id(), next_id())        --> 1   2

local hero = { name = "Lira", hp = 100 }
for key, value in pairs(hero) do
  print(key, value)
end
```

## Features

- Functions and closures, tables, method calls, multiple returns, varargs
- Metatables and metamethods, as in Lua
- Classes with inheritance, `super` and field defaults
- Compound assignment (`+=`, `..=`, …), `continue`, `!=`
- Bytecode VM with a JIT for hot code on x86_64 (Windows and System V)
- Standard library: `math`, `string`, `table`, `os`, `file`, `bit`
- Modules with `require`
- Binary data with `buffer`
- Calling C libraries (`.dll`, `.so`) with `ffi`
- Non-blocking keyboard input and millisecond timers

Not supported: coroutines, string patterns, `goto` and bitwise operators (use
`bit`).

The full reference is in [LIBRARY.md](LIBRARY.md).

## Building

You need a C99 compiler (gcc) and GNU make.

```sh
make            # build/bin/lira
make test       # build and run all tests
make bench      # compare the tree-walker, the VM and the JIT
```

On Windows use MinGW-w64 and `mingw32-make` in place of `make`.

## Usage

```sh
build/bin/lira script.lira
build/bin/lira -e "print(2 + 3 * 4)"
```

| Option | Effect |
|---|---|
| `-e <code>` | run code from the command line |
| `-` | read the script from standard input |
| `--no-jit` | run on the VM without generating machine code |
| `--jit-stats` | report how many functions were compiled |
| `--tree` | use the older tree-walking interpreter (core language only) |
| `--dump-ast`, `--tokens` | print the syntax tree or tokens without running |
| `--version`, `--help` | |

## Calling C

```lua
local user32 = ffi.load("user32.dll")
local message_box = user32:bind("MessageBoxW", "i32",
                                {"ptr", "wstr", "wstr", "u32"})
message_box(nil, "Hello from Lira", "Lira", 0)
```

See [examples/ffi_msgbox.lira](examples/ffi_msgbox.lira) and
[examples/ffi_window.lira](examples/ffi_window.lira), an OpenGL window written
entirely in Lira.

**Security.** A script has the same access to files and native code as the user
who runs it, and a wrong `ffi` signature crashes the process. Lira is not a
sandbox: do not run scripts you do not trust.

## Layout

| Path | Contents |
|---|---|
| `include/`, `src/` | lexer, parser, compiler, VM, JIT, GC, libraries, CLI |
| `tests/` | unit and command-line tests |
| `examples/`, `scripts/` | sample programs |
| `benchmarks/` | benchmark scripts and [results](benchmarks/RESULTS.md) |

## License

[MIT](LICENSE)
