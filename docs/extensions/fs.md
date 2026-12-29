# Filesystem Module

Device-side filesystem access for the patched app. Every call runs **inside the
host app process on the Android device or emulator** - never on the developer's
build machine - so it sees exactly what the app can see under its own uid: the
app's private data directory, cache, code cache, and any external or shared
storage the app has been granted.

```lua
local fs = require("fs")
```

Operations return a value or `nil`/`false` on failure (missing file, permission
denied, etc.) instead of raising, so a bad path never crashes the host. Paths
are plain POSIX device paths. Prefer the app-scoped directory helpers over
hardcoding `/data/data/<pkg>`, which is wrong under multi-user or isolated
profiles.

## App directories

These are resolved by the Android framework for this exact app and user, and
each returns an absolute path string or `nil`.

| Function | Directory |
| --- | --- |
| `filesDir()` | `Context.getFilesDir()` - private persistent files |
| `cacheDir()` | `Context.getCacheDir()` - private cache |
| `codeCacheDir()` | `Context.getCodeCacheDir()` |
| `dataDir()` | the app's `ApplicationInfo.dataDir` root |
| `externalDir()` / `externalFilesDir()` | `getExternalFilesDir(null)` (may be `nil`) |
| `externalCacheDir()` | `getExternalCacheDir()` (may be `nil`) |
| `obbDir()` | `getObbDir()` - expansion files |
| `packageCodePath()` | path to the app's base APK |
| `cwd()` | the process working directory |

```lua
local dir = fs.filesDir()
fs.write(fs.join(dir, "falconpatch-test.txt"), "hello from the device\n")
```

## Queries

### `exists(path)` · `isFile(path)` · `isDir(path)`

Booleans. `isFile`/`isDir` also return `false` when the path does not exist.

### `size(path)` → integer | nil

Byte size, or `nil` if the path cannot be stat'd.

### `mtime(path)` → integer | nil

Last-modified time in epoch seconds.

### `stat(path)` → table | nil

`{ size, mtime, mode, isDir, isFile, isLink, readable, writable }`. `mode` is
the permission bits (octal), `readable`/`writable` reflect `access()`.

## Listing

### `list(path)` → array | nil

Entry names in a directory (excluding `.` and `..`), or `nil` if it cannot be
opened.

### `listPaths(path)` → array | nil

Same entries as full paths joined to `path`.

```lua
for _, name in ipairs(fs.list(fs.filesDir()) or {}) do
    fpatch.log(4, name)
end
```

## Reading

### `read(path)` / `readBytes(path)` → string | nil

Reads the whole file as a Lua string (binary-safe; Lua strings hold arbitrary
bytes). Files larger than 256 MiB return `nil`.

### `lines(path)` → array | nil

The file split into lines with trailing `\r`/`\n` removed.

## Writing

### `write(path, data)` → bool

Writes `data` (any Lua string, including binary), truncating an existing file.

### `writeBytes(path, data)` → bool

Alias of `write`.

### `append(path, data)` → bool

Appends `data`, creating the file if needed.

## Management

### `mkdir(path)` → bool

Creates a single directory (success if it already exists).

### `mkdirs(path)` → bool

Creates `path` and every missing parent.

### `remove(path)` → bool

Unlinks a file.

### `rmdir(path)` → bool

Removes an empty directory.

### `removeAll(path)` → bool

Recursively deletes a file or directory tree (depth-bounded at 64). Use with
care - it follows the app's own permissions.

### `rename(from, to)` / `move(from, to)` → bool

Renames or moves within the same filesystem.

### `copy(from, to)` → bool

Streams `from` to `to` in chunks.

### `chmod(path, mode)` → bool

Sets permission bits, e.g. `fs.chmod(p, 0x1ed)` for `0755`.

## Path helpers

Pure string helpers (no filesystem access):

- `basename(path)` - final component.
- `dirname(path)` - everything before the final component (`"."` / `"/"` edge cases).
- `ext(path)` - extension without the dot, or `""`.
- `join(a, b, ...)` - joins parts with single `/` separators.
- `absolute(path)` / `realpath(path)` - resolves symlinks and `.`/`..` via `realpath`, or `nil`.

## Example: dump an app's saved preferences

```lua
local fs = require("fs")

local shared = fs.join(fs.dataDir(), "shared_prefs")
if fs.isDir(shared) then
    for _, name in ipairs(fs.list(shared)) do
        local body = fs.read(fs.join(shared, name))
        fpatch.log(4, name .. " (" .. #body .. " bytes)")
    end
end
```

---

[< Memory Module](memory.md) | [Extensions Index](README.md)
