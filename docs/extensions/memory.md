# Memory Module

In-process memory tools for inspecting and editing a running app: enumerate
loaded modules and their base addresses, read and write typed values and byte
ranges, follow pointer chains, change page protection, and scan modules for
byte-pattern signatures to find offsets.

```lua
local memory = require("memory")
```

Reads and writes go through `/proc/self/mem`, so an invalid address returns
`nil`/`false` instead of crashing the host process. All addresses and values
are Lua integers.

## Modules

### `modules()`

Returns an array of loaded modules. Each entry is a table with `name`
(basename), `path` (full path), `base` (lowest mapped address), and `size`
(span in bytes).

### `module(name)`

Returns the module table (same fields as above) for the first module whose
basename contains `name`, or `nil`.

### `base(name)`

Returns the base address of the matching module, or `nil`. Alias: `moduleBase`.

```lua
local libil2cpp = memory.base("libil2cpp.so")
if libil2cpp then
    fpatch.log(4, string.format("il2cpp @ 0x%X", libil2cpp))
end
```

## Reading

| Function | Returns |
| --- | --- |
| `read(addr, len)` / `readBytes(addr, len)` | A Lua string of `len` bytes, or `nil`. |
| `readCString(addr [, max])` | A NUL-terminated string (default max 256). |
| `readU8/U16/U32/U64(addr)` | Unsigned integer of that width. |
| `readI8/I16/I32/I64(addr)` | Signed integer of that width. |
| `readFloat(addr)` / `readDouble(addr)` | Floating-point value. |
| `readPointer(addr)` | A pointer-sized integer (4 or 8 bytes by ABI). |

Each returns `nil` when the address is not readable.

## Writing

| Function | Description |
| --- | --- |
| `write(addr, str)` / `writeBytes(addr, str)` | Writes a byte string. |
| `writeU8/U16/U32/U64(addr, value)` | Writes an unsigned integer. |
| `writeFloat(addr, value)` / `writeDouble(addr, value)` | Writes a float/double. |
| `writePointer(addr, value)` | Writes a pointer-sized integer. |

Each returns `true` on success, `false` otherwise.

```lua
local hp = memory.base("libgame.so") + 0x1A2B3C
fpatch.log(4, "hp = " .. tostring(memory.readI32(hp)))
memory.writeU32(hp, 9999) -- writeU32 stores the raw 32 bits (signed or not)
```

## Pointer chains

### `resolve(base, offsets)` / `pointerChain(base, offsets)`

Follows a classic offset path. For every offset except the last, reads a
pointer at `current + offset`; the last offset is added **without**
dereferencing, yielding the final address. Returns `nil` if any dereference
fails.

```lua
-- base -> [+0x10] -> [+0x28] -> +0x40 (final field address)
local addr = memory.resolve(memory.base("libgame.so") + 0x9C40, {0x10, 0x28, 0x40})
if addr then
    memory.writeFloat(addr, 100.0)
end
```

### `offset(addr, delta)`

Returns `addr + delta`. A convenience for building addresses without integer
overflow surprises in call sites.

## Page protection

### `protect(addr, len, prot)`

Changes page protection over the range covering `[addr, addr+len)`, aligning
down to the page boundary (`mprotect`). Returns `true` on success. Protection
flag constants are exposed on the module:

| Constant | Meaning |
| --- | --- |
| `memory.READ` | readable |
| `memory.WRITE` | writable |
| `memory.EXEC` | executable |
| `memory.READ_WRITE` | read + write |
| `memory.ALL` | read + write + execute |

```lua
-- Make a code page writable before patching an instruction.
memory.protect(target, 4, memory.ALL)
memory.writeBytes(target, "\x1F\x20\x03\xD5") -- AArch64 NOP
```

## Signature scanning

### `scan(module|nil, pattern [, limit])` / `aob(...)`

Searches readable memory for a byte signature and returns an array of match
addresses (up to `limit`, default 64). `pattern` is space-separated hex bytes
where `??` (or `?`) is a wildcard, e.g. `"48 8B ?? C3"`. Pass a module name to
restrict the search to that module's readable segments, or `nil` to scan every
readable mapping.

```lua
local hits = memory.scan("libil2cpp.so", "55 48 89 E5 ?? ?? ?? ?? C3", 8)
for _, addr in ipairs(hits) do
    fpatch.log(4, string.format("match @ 0x%X", addr))
end
```

> Scanning all of memory can be slow; prefer scanning a specific module and a
> distinctive pattern, and keep `limit` small when you only need the first hit.

---

[< Extension index](README.md)
