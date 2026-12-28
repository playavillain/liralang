**English** · [Русский](LIBRARY.ru.md)

# Lira: library and language extensions

A tour of the main functions: `examples/stdlib.lira`.

## Basics

| Function | Description |
|---|---|
| `print(...)`, `write(...)` | output; `write` adds no tabs or newline |
| `input([prompt])` | a line from the keyboard, or `nil` at end of input |
| `type(v)`, `tostring(v)`, `tonumber(v [, base])` | types and conversions |
| `error(v)`, `assert(v [, message])`, `pcall(f, ...)` | errors |
| `pairs(t)`, `ipairs(t)`, `next(t [, k])` | iteration; `for k, v in t do` also works |
| `select(n, ...)`, `unpack(t [, i, j])` | multiple values |

## math

`floor ceil abs sqrt sin cos tan asin acos atan exp log pow fmod min max sign`,
`round(x [, digits])`, `clamp(x, low, high)`, `random([m [, n]])`,
`randomseed(n)`, `pi`, `huge`.

## string (also as methods: `s:upper()`)

`len sub upper lower rep reverse byte char format trim`,
`find(s, text [, from])`, `replace(s, what, with)`, `split(s [, separator])`,
`contains`, `starts_with`, `ends_with`.

`find` and `replace` search for plain text; there are no patterns, `gsub`,
`match` or `gmatch`. Lengths and positions count bytes, and `upper`/`lower`
change ASCII letters only.

## table

`insert remove concat sort unpack pack keys values count contains index_of`,
`reverse slice copy map filter reduce`.

`sort` is stable. `map`, `filter`, `reduce` and `reverse` leave the source list
unchanged.

## os and file

`os.time()` returns Unix seconds. `os.clock()` is processor time (it does not
advance during sleep on Linux), so use `os.ticks()` in a game loop.

| Function | Description |
|---|---|
| `os.ticks()` | monotonic milliseconds from an arbitrary origin |
| `os.sleep(ms)` | pause; uses a 1 ms timer on Windows |
| `os.key()` | the pressed key or `nil`, without waiting for Enter |

`os.key()` returns a character (`"w"`, `" "`) or a name: `up down left right
home end pageup pagedown insert delete enter tab backspace escape f1`…`f12`,
`ctrl+a`…`ctrl+z` (and `alt+x` on Linux). It reports presses, not state: a
console cannot tell whether a key is held or released. On Linux and macOS the
first call turns off echo and line editing; they are restored on exit and
before `input()`.

```lua
local x = 0
while true do
    local key = os.key()
    if key == "escape" then break end
    if key == "left" then x -= 1 elseif key == "right" then x += 1 end
    write("\rx = " .. x .. "   ")
    os.sleep(16)
end
```

`file.read(path)`, `file.write(path, text)`, `file.append(path, text)`,
`file.exists(path)`. On failure, reading and writing return `nil, message`.

## Modules: require

```lua
-- game/player.lira
local Player = { hp = 100 }
return Player

-- main.lira
local Player = require("game.player")
```

- Dots in a name separate directories and `.lira` is appended. A name with `/`,
  `\` or a `.lira` suffix is used as a path.
- The script's directory is searched first, then the working directory.
- A module runs once. Its `return` value (or `true`) is kept in
  `package.loaded[name]`; set it to `nil` to load the module again.
- Inside a module, `...` is the name it was requested by.
- Globals are shared with the script.
- A cycle is an error: `circular require: a -> b -> a`.
- Errors report the module's file and line.

## buffer

Mutable bytes with separate read and write cursors. Offsets count **from 0**;
values are little-endian.

| Function | Description |
|---|---|
| `buffer.new([size])` | `size` zero bytes, cursors at 0 |
| `buffer.from(s)` | a copy of a string; write cursor at the end |
| `b:write_T(v)` / `b:read_T()` | `T`: `u8 i8 u16 i16 u32 i32 i64 f32 f64 ptr` |
| `b:write_string(s)` | the bytes and `\0` |
| `b:write_string(s, n)` | exactly `n` bytes, truncated or zero-padded |
| `b:read_string([n])` | up to `\0` (or the end), or exactly `n` bytes |
| `b:seek(pos)` | moves both cursors; also `seek_read`, `seek_write` |
| `b:tell()` | read position, write position |
| `b:len()`, `#b` | size |
| `b:to_string()` | all bytes as a string |

`write_*` return the buffer, so calls chain. Writing past the end grows the
buffer. Reading past the end, or writing a number outside the type's range, is
an error. `i64` is exact only up to 2^53. The size limit is 256 MiB.

## bit

`bit.band bor bxor bnot lshift rshift`: 32-bit operations, unsigned results.

## ffi

> A signature cannot be checked: a wrong type or a bad pointer crashes the
> whole process, and `pcall` cannot catch it.

```lua
local lib = ffi.load("user32.dll")           -- .so / .dylib elsewhere
local fn = lib:bind("MessageBoxW", "i32", {"ptr", "wstr", "wstr", "u32"})
fn(nil, "Text", "Title", 0)
```

| Type | From Lira | To Lira |
|---|---|---|
| `void` | — | nothing (result only) |
| `i32`, `u32` | integer from -2^31 to 2^32-1, or boolean | number |
| `i64` | integer | number (exact up to 2^53) |
| `f32`, `f64` | number | number |
| `str` | string or `nil` | a copy of the string, or `nil` |
| `wstr` | string (converted to UTF-16) or `nil` | not supported |
| `ptr` | pointer, `buffer` or `nil` | pointer |

| Function | Description |
|---|---|
| `lib:bind(name, result [, {params}])` | a library function, up to 16 parameters |
| `ffi.bind(pointer, result [, {…}])` | a function at an address (`wglGetProcAddress`) |
| `ffi.nullptr`, `ffi.os` | null pointer; `"windows"`, `"linux"`, `"macos"` |
| `ffi.ptr(n \| buffer)` | a pointer from a number or buffer |
| `ffi.address(p)` | the address as a number |
| `ffi.string(p [, n])` | a copy of a string in C memory |
| `ffi.wstr(s)` | a UTF-16 buffer, for when C keeps the pointer |

- A `NULL` pointer equals `ffi.nullptr` but **not** `nil`, and is truthy.
- On Windows prefer `W` functions with `wstr`: `A` functions expect the system
  code page, not UTF-8.
- A buffer that C writes into must already be large enough. Its address changes
  when it grows. `str` and `wstr` arguments live only for the call.
- A pointer does not keep its buffer alive: while C uses an address from
  `ffi.ptr(b)`, `ffi.wstr(s)` or `write_ptr`, keep the buffer in a variable.
- Structures by value and C-to-Lira callbacks are not supported.
- x86_64 only (Windows x64 and System V).

## Metatables

`setmetatable`, `getmetatable`, `rawget`, `rawset`, `rawequal` and `rawlen`
work as in Lua 5.4. Metamethods: `__index`, `__newindex`, `__call`,
`__tostring`, `__len`, `__eq`, `__lt`, `__le`, `__concat`, `__add`, `__sub`,
`__mul`, `__div`, `__idiv`, `__mod`, `__pow`, `__unm`, `__pairs` and
`__metatable`. A class looks as it does in Lua:

```lua
local Enemy = {}
Enemy.__index = Enemy
function Enemy.new(hp) return setmetatable({hp = hp}, Enemy) end
function Enemy:hit(damage) self.hp -= damage end
```

Differences from Lua: only tables have metatables; `__gc`, `__close`, `__mode`
and `__name` are not supported; `table.*` functions read and write lists
directly, without metamethods; a metamethod that keeps triggering another one
stops with "stack overflow" after about 150 levels. Not available under
`--tree`.

## Classes

```lua
class Entity
  alive = true            -- field defaults
  tags = {}               -- a new table for every object

  function init(name)     -- the constructor
    self.name = name
  end

  function describe()
    return "entity " .. self.name
  end

  function __tostring()
    return self:describe()
  end
end

class Enemy : Entity
  hp = 100

  function init(name, damage)
    super.init(name)
    self.damage = damage
  end

  function describe()
    return "enemy " .. super.describe()
  end
end

local orc = Enemy("orc", 5)
print(orc, orc.hp)        -- enemy entity orc   100
```

- `class Name`, `class Name : Parent` or `local class Name`. As with
  `function Name`, a `class` without `local` assigns a global, unless a local
  of that name is in scope.
- The body holds methods (`function name(...) ... end`) and field defaults
  (`name = value`). Methods receive `self` without declaring it.
- Calling the class makes an object: the defaults are set (the parent's first,
  then the class's own, in order), then `init` gets the arguments. A default may
  read `self`. What `init` returns is ignored.
- `super.name(...)` or `super:name(...)` calls the parent's method on the
  current object.
- Metamethods are methods with their usual names: `__add`, `__eq`,
  `__tostring` and so on. A subclass gets those its parent has when the
  subclass is declared. `__index` belongs to the class itself.
- A class is a table and is the metatable of its objects:
  `getmetatable(orc) == Enemy`. Members can be added later
  (`function Enemy:roar() ... end`, `Enemy.count = 0`).
- `class` and `super` are not reserved words; `super` means the parent only
  inside a class body.

Not available under `--tree`.

## Language extensions over the core

- classes, described above;
- multiple returns, `...`, `for ... in`;
- `+= -= *= /= //= %= ^= ..=`;
- `continue` (except in `repeat ... until`);
- `!=` as a synonym for `~=`.

These, as well as `require`, `ffi` and `buffer:method()` calls, work in the
normal mode and with the JIT, but not under `--tree`.

## Missing compared with Lua

Coroutines, string patterns, `goto` and bitwise operators (use `bit`).
