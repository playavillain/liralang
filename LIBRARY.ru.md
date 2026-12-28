[English](LIBRARY.md)

# Lira: библиотека и расширения языка

Обзорный пример со всеми группами функций — `examples/stdlib.lira`.

## Базовые

| Функция | Что делает |
|---|---|
| `print(...)`, `write(...)` | вывод; `write` без табуляций и перевода строки |
| `input([подсказка])` | строка с клавиатуры или `nil` в конце ввода |
| `type(v)`, `tostring(v)`, `tonumber(v [, основание])` | типы и преобразования |
| `error(v)`, `assert(v [, сообщение])`, `pcall(f, ...)` | ошибки |
| `pairs(t)`, `ipairs(t)`, `next(t [, k])` | обход таблиц; можно и `for k, v in t do` |
| `select(n, ...)`, `unpack(t [, i, j])` | работа с несколькими значениями |

## math

`floor ceil abs sqrt sin cos tan asin acos atan exp log pow fmod min max sign`,
`round(x [, знаков])`, `clamp(x, от, до)`, `random([m [, n]])`,
`randomseed(n)`, `pi`, `huge`.

## string (работает и как метод: `s:upper()`)

`len sub upper lower rep reverse byte char format trim`,
`find(s, текст [, с])`, `replace(s, что, чем)`, `split(s [, разделитель])`,
`contains`, `starts_with`, `ends_with`.

`find` и `replace` ищут обычный текст. Шаблонов Lua, `gsub`, `match` и
`gmatch` пока нет. Длина и позиции считаются в байтах: русская буква в UTF-8
занимает два, а `upper`/`lower` меняют только латиницу.

## table

`insert remove concat sort unpack pack keys values count contains index_of`,
`reverse slice copy map filter reduce`.

`sort` устойчивый. `map`, `filter`, `reduce` и `reverse` исходный список не
меняют.

## os и file

`os.time()` — секунды Unix. `os.clock()` — процессорное время (на Linux не
растёт во время сна), поэтому для игрового цикла берите `os.ticks()`.

| Функция | Что делает |
|---|---|
| `os.ticks()` | миллисекунды монотонных часов; начало отсчёта произвольное |
| `os.sleep(ms)` | пауза; на Windows включается таймер 1 мс |
| `os.key()` | нажатая клавиша без Enter или `nil`, не ждёт |

`os.key()` возвращает символ (`"w"`, `" "`, `"я"`) или имя: `up down left
right home end pageup pagedown insert delete enter tab backspace escape
f1`…`f12`, `ctrl+a`…`ctrl+z` (на Linux ещё `alt+x`). Это нажатия, а не
состояние: «клавиша удерживается» и «отпущена» консоль не сообщает (для окна
есть `GetAsyncKeyState` через `ffi`). На Linux/macOS первый вызов отключает эхо
и построчный ввод; они возвращаются при выходе и перед `input()`.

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


`file.read(путь)`, `file.write(путь, текст)`, `file.append(путь, текст)`,
`file.exists(путь)`. При неудаче чтение и запись возвращают `nil, сообщение`.
Скрипт имеет доступ к тем же файлам, что и запустивший его пользователь,
поэтому чужие скрипты запускать не стоит.

## Модули: require

```lua
-- game/player.lira
local Player = { hp = 100 }
return Player

-- main.lira
local Player = require("game.player")
```

- Точки в имени — разделители каталогов; `.lira` добавляется сам. Имя с `/`,
  `\` или окончанием `.lira` считается путём и берётся как есть.
- Сначала ищется рядом с запущенным скриптом, потом в рабочем каталоге.
- Модуль выполняется один раз. Значение берётся из `return`, без него —
  `true`, и хранится в `package.loaded[имя]`. Присвоив `nil`, модуль можно
  загрузить заново.
- Внутри модуля `...` равно имени, с которым его запросили.
- Глобальные переменные общие со скриптом.
- Циклический импорт — ошибка `circular require: a -> b -> a`.
- Ошибки указывают файл и строку модуля.

## buffer

Изменяемые байты. Два курсора — чтения и записи; смещения считаются **с 0**;
порядок байтов little-endian.

| Функция | Что делает |
|---|---|
| `buffer.new([size])` | `size` нулевых байтов, курсоры в 0 |
| `buffer.from(s)` | копия строки; курсор записи в конце |
| `b:write_T(v)` / `b:read_T()` | `T`: `u8 i8 u16 i16 u32 i32 i64 f32 f64 ptr` |
| `b:write_string(s)` | байты и `\0` |
| `b:write_string(s, n)` | ровно `n` байт: обрезает или дополняет нулями |
| `b:read_string([n])` | до `\0` (или конца), либо ровно `n` байт |
| `b:seek(pos)` | оба курсора; есть `seek_read`, `seek_write` |
| `b:tell()` | позиция чтения, позиция записи |
| `b:len()`, `#b` | размер |
| `b:to_string()` | все байты строкой |

`write_*` возвращают буфер, поэтому вызовы можно сцеплять. Запись за концом
увеличивает буфер. Чтение за концом и число вне диапазона типа — ошибка.
`i64` точен только до 2^53. Предел — 256 МБ.

## bit

`bit.band bor bxor bnot lshift rshift`, 32 бита, результат беззнаковый.

## ffi

> Сигнатуру проверить нечем: неверный тип или лишний указатель уронят весь
> процесс, `pcall` не поможет. Скрипт с `ffi` может всё то же, что обычная
> программа, поэтому чужие скрипты не запускайте.

```lua
local lib = ffi.load("user32.dll")           -- .so / .dylib на других ОС
local fn = lib:bind("MessageBoxW", "i32", {"ptr", "wstr", "wstr", "u32"})
fn(nil, "Текст", "Заголовок", 0)
```

| Тип | Из Lira | В Lira |
|---|---|---|
| `void` | — | ничего (только результат) |
| `i32`, `u32` | целое от -2^31 до 2^32-1 или boolean | число |
| `i64` | целое | число (точно до 2^53) |
| `f32`, `f64` | число | число |
| `str` | строка или `nil` | копия строки или `nil` |
| `wstr` | строка (станет UTF-16) или `nil` | не поддерживается |
| `ptr` | указатель, `buffer` или `nil` | указатель |

| Функция | Что делает |
|---|---|
| `lib:bind(имя, результат [, {параметры}])` | функция из библиотеки, до 16 параметров |
| `ffi.bind(указатель, результат [, {…}])` | функция по адресу (`wglGetProcAddress`) |
| `ffi.nullptr`, `ffi.os` | нулевой указатель; `"windows"`, `"linux"`, `"macos"` |
| `ffi.ptr(n \| buffer)` | указатель из числа или буфера |
| `ffi.address(p)` | адрес числом |
| `ffi.string(p [, n])` | копия строки из памяти C |
| `ffi.wstr(s)` | буфер с UTF-16, когда C хранит указатель |

- Указатель `NULL` равен `ffi.nullptr`, но **не** `nil` и в `if` истинен.
- В Windows берите `W`-функции с `wstr`: `A`-функции понимают не UTF-8, а
  кодовую страницу системы.
- Буфер, в который пишет C, заранее нужного размера: `buffer.new(64)`. Его
  адрес меняется при росте, поэтому не растите буфер, пока C хранит указатель.
  `str` и `wstr` живут только на время вызова.
- Указатель не удерживает буфер: пока C пользуется адресом из `ffi.ptr(b)`,
  `ffi.wstr(s)` или `write_ptr`, держите сам буфер в переменной, иначе сборщик
  мусора его освободит.
- Структуры по значению и callback из C в Lira не поддерживаются.
- Только x86_64 (Windows x64 и System V).

Примеры: `examples/ffi_msgbox.lira`, `examples/ffi_window.lira` (окно и
OpenGL).

## Метатаблицы

`setmetatable`, `getmetatable`, `rawget`, `rawset`, `rawequal` и `rawlen`
работают как в Lua 5.4. Метаметоды: `__index`, `__newindex`, `__call`,
`__tostring`, `__len`, `__eq`, `__lt`, `__le`, `__concat`, `__add`, `__sub`,
`__mul`, `__div`, `__idiv`, `__mod`, `__pow`, `__unm`, `__pairs` и
`__metatable`. Класс пишется так же, как в Lua:

```lua
local Enemy = {}
Enemy.__index = Enemy
function Enemy.new(hp) return setmetatable({hp = hp}, Enemy) end
function Enemy:hit(damage) self.hp -= damage end
```

Отличия от Lua: метатаблицы есть только у таблиц; `__gc`, `__close`, `__mode`
и `__name` не поддерживаются; функции `table.*` читают и пишут список напрямую,
без метаметодов; цепочка метаметодов, вызывающих друг друга, обрывается с
ошибкой "stack overflow" примерно на 150 уровнях. Под `--tree` не работают.

## Классы

```lua
class Entity
  alive = true            -- значения полей по умолчанию
  tags = {}               -- своя таблица у каждого объекта

  function init(name)     -- конструктор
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

- `class Имя`, `class Имя : Родитель` или `local class Имя`. Как и
  `function Имя`, `class` без `local` присваивает глобальную переменную, если
  в области видимости нет локальной с таким именем.
- В теле класса — методы (`function имя(...) ... end`) и значения полей по
  умолчанию (`имя = значение`). `self` в методах объявлять не нужно.
- Вызов класса создаёт объект: сначала значения полей (сперва родителя, затем
  свои, по порядку), потом `init` получает аргументы. В значении по умолчанию
  можно читать `self`. То, что возвращает `init`, отбрасывается.
- `super.имя(...)` или `super:имя(...)` вызывает метод родителя для текущего
  объекта.
- Метаметоды пишутся как методы с обычными именами: `__add`, `__eq`,
  `__tostring` и так далее. Наследник получает те, что есть у родителя в момент
  объявления наследника. `__index` класс занимает сам.
- Класс — это таблица, и она же метатаблица своих объектов:
  `getmetatable(orc) == Enemy`. Поля и методы можно добавить позже
  (`function Enemy:roar() ... end`, `Enemy.count = 0`).
- `class` и `super` не зарезервированы; `super` означает родителя только в
  теле класса.

Под `--tree` не работают.

## Расширения языка

- классы, описаны выше;
- множественные возвраты, `...`, `for ... in`;
- `+= -= *= /= //= %= ^= ..=`;
- `continue` (кроме `repeat ... until`);
- `!=` как синоним `~=`.

Всё это, а также `require`, `ffi` и вызовы вида `b:метод()` для буферов,
работает в обычном режиме и с JIT, но не в старом `--tree`.

## Чего ещё нет по сравнению с Lua

Корутин, шаблонов строк, `goto` и побитовых операторов (вместо них есть `bit`).
