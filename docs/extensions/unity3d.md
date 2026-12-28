# Unity3D Module

A runtime inspector for Unity games on Android. It attaches to whichever
scripting backend the game ships - **IL2CPP** (`libil2cpp.so`) or **Mono**
(`libmono*.so`) - through the backend's public embedding API and exposes it to
Lua. Use it to read the Unity version, resolve classes, read and write fields,
invoke methods, walk transforms, locate player objects, and project world
coordinates to the screen.

```lua
local unity = require("unity3d")
```

This is a tool for developers testing and debugging **their own** games and
anti-cheat, without rebuilding the APK. Scripts shipped through `fpatch inject`
run at process start, so they can read or seed values before the game's own code
observes them - the "pre-runtime injection" workflow is simply an injected Lua
script that calls `setField(...)` early (see [Pre-runtime injection](#pre-runtime-injection)).

Every function degrades gracefully: in a non-Unity process `available()` returns
`false` and the resolver functions return `nil`.

## Backend and version

```lua
if unity.available() then
    local info = unity.info()
    fpatch.log(4, ("Unity %s on %s"):format(info.version or "?", info.backend or "?"))
end
```

| Function | Result |
| --- | --- |
| `available()` | `true` when a Unity scripting backend was attached |
| `backend()` | `"il2cpp"`, `"mono"`, or `nil` |
| `unityVersion()` | version string from `Application.unityVersion`, or `nil` |
| `info()` | table `{ engine, backend, version, runtime? }` |

The Unity version, scripting backend, and engine presence can also be read
**statically from the APK** with `fpatch inspect` - see the `Engine` section of
its report - which needs no device.

## Handles

Classes, methods, fields, and managed objects are represented as opaque Lua
handle tables. Treat them as tokens: pass them back to the module, do not build
them yourself. A `nil` handle means resolution failed.

- `pointer(handle)` - the native address as an integer.
- `wrap(address)` - wrap a raw integer address as an object handle.
- `isNull(handle)` - `true` when the handle is nil or points at null.

## Classes, methods, fields

```lua
local player = unity.findClass("", "PlayerController")   -- namespace, class
local health = unity.field(player, "health")             -- field handle
local takeDamage = unity.method(player, "TakeDamage", 1) -- method, 1 argument
```

| Function | Result |
| --- | --- |
| `findClass(namespace, class)` | class handle (searches every loaded image) |
| `findClass("Namespace.Class")` | same, with a single dotted argument |
| `method(class, name, argc)` | method handle for the given argument count |
| `field(class, name)` | field handle carrying its offset, type, and class |

## Reading and writing fields

`getField(obj, field)` and `setField(obj, field, value)` read and write a field.
Pass the object handle as `obj`, or `nil` for a **static** field.

```lua
-- Instance field on a specific object:
local hp = unity.getField(playerObj, health)
unity.setField(playerObj, health, 999)

-- Static field (obj = nil):
local instance = unity.getField(nil, unity.field(gameManager, "Instance"))
```

Values marshal by the field's managed type: booleans, 8/16/32/64-bit integers,
floats and doubles become Lua numbers/booleans; `string` fields become Lua
strings; reference types become object handles. A value-type field (for example
`Vector3`) returns a `valueptr` handle - read it with `readVector3` /
`readFloat`. Writing value-type fields is not supported (write their numeric
components through the owning component's API instead).

## Invoking methods

```lua
unity.invoke(takeDamage, playerObj, { 25 })   -- playerObj.TakeDamage(25)
local name = unity.readString(unity.invoke(getName, playerObj))
```

`invoke(method, obj [, args])` calls a method (`obj = nil` for static methods).
Arguments marshal by Lua type: integers as 32-bit int, numbers as 32-bit float,
booleans as a byte, strings as managed strings, handles by pointer. The managed
return value comes back as an object handle (or `nil`); interpret value-type
returns with the unbox/read helpers:

| Function | Result |
| --- | --- |
| `readString(handle)` | a managed string handle as a Lua string |
| `newString(text)` | a managed string handle from a Lua string |
| `className(handle)` | the runtime class name of an object |
| `readFloat(handle [, index])` | a float from a boxed object or `valueptr` |
| `readVector3(handle)` | `{x, y, z}` from a boxed `Vector3` or `valueptr` |
| `readVector4(handle)` | `{x, y, z, w}` (also for `Quaternion`) |

## Objects, transforms, and players

```lua
local players = unity.players()        -- GameObjects tagged "Player"
for _, go in ipairs(players) do
    local t = unity.transform(go)
    fpatch.log(4, ("player at %.1f, %.1f, %.1f")
        :format(t.position.x, t.position.y, t.position.z))
end

local boss = unity.find("Boss")        -- GameObject.Find by name
```

| Function | Result |
| --- | --- |
| `transform(handle)` | `{ position, rotation, scale }` from a GameObject/Transform |
| `players([tag])` | handles to every GameObject with `tag` (default `"Player"`) |
| `find(name)` | `GameObject.Find(name)` handle, or `nil` |

`players()` is a convenience over `GameObject.FindGameObjectsWithTag`. For
multiplayer characters, tag remote avatars in the game (or query a networking
component's roster through `findClass`/`invoke`) and pass that tag.

## World-to-screen and conversions

```lua
local cam = unity.mainCamera()
local sx, sy, visible = unity.worldToScreen(cam, pos.x, pos.y, pos.z)
if visible then
    -- draw an overlay marker at sx, sy
end
```

| Function | Result |
| --- | --- |
| `mainCamera()` | handle to `Camera.main`, or `nil` |
| `worldToScreen(camera, x, y, z)` | `screenX, screenY, visible` via `Camera.WorldToScreenPoint` |
| `unitsToMeters(units [, scale])` | Unity units scaled to meters (default scale `1`) |
| `metersToUnits(meters [, scale])` | meters back to Unity units |
| `convert(value, fromScale, toScale)` | rescale a value between two unit systems |

`worldToScreen` uses the game's own camera. When you already hold a
view-projection matrix, project without a managed call using
[`math.project`](math.md).

## Pre-runtime injection

FalconPatch patches an APK in place with `fpatch inject` - it never rebuilds from
source. An injected Lua script runs at process start, so it can set values
before the game reads them:

```lua
-- seed.lua, shipped via `fpatch inject`
local unity = require("unity3d")
if unity.available() then
    local cfg = unity.findClass("", "GameConfig")
    unity.setField(nil, unity.field(cfg, "cheatsEnabled"), true)
end
```

## Backend notes

Field offsets, array layouts, and the boxed value-type layout follow the
documented, stable IL2CPP and Mono ABIs, selected by pointer width at runtime.
Managed calls run on the attached thread; call them from a backend-aware context
(for example in response to an `events` tick) rather than before the game's
runtime has started. All managed interaction requires `available()` to be true.

---

[< Extension index](README.md)
