# Unity3D Module

A runtime inspector for Unity games on Android. It attaches to whichever
scripting backend the game ships - **IL2CPP** (`libil2cpp.so`) or **Mono**
(`libmono*.so`) - through the backend's public embedding API and exposes it to
Lua. Use it to read the Unity version, **enumerate assemblies, classes, fields
and methods**, resolve classes, read and write fields, invoke methods,
instantiate objects, find every live instance of a type, walk the GameObject
hierarchy and transforms, control the GC, and project world coordinates to the
screen.

It targets the full, documented IL2CPP C API (the same `il2cpp_*` embedding
surface shipped in modern Unity, up to and including Unity 6 / metadata v39) and
the symmetric parts of the Mono API, resolving each function lazily so anything
a given build omits simply degrades to `nil`/`false`.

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
| `class(...)` | alias for `findClass` |
| `method(class, name, argc)` | method handle `{name, params, static, returnType, ...}` |
| `field(class, name)` | field handle `{name, offset, type, typeName, static, ...}` |

Functions that take a *class* accept either a class handle or a
`"Namespace.Class"` string directly, so you can skip the `findClass` step.

## Reflection and enumeration

Explore an unfamiliar game by listing what its assemblies actually contain -
this is how you discover real class, field and method names to target.

```lua
-- Find candidate classes by substring, then dump one:
for _, c in ipairs(unity.classes("Player", 50)) do
    fpatch.log(4, (c.namespace ~= "" and c.namespace .. "." or "") .. c.name)
end

local info = unity.dump("PlayerController")   -- class info + all fields + methods
fpatch.log(4, ("%s : %s  size=%d  fields=%d")
    :format(info.name, info.parent or "?", info.size, #info.fields))
for _, f in ipairs(info.fields) do
    fpatch.log(4, ("  +0x%X %-20s %s%s")
        :format(f.offset, f.name, f.typeName or "?", f.static and " [static]" or ""))
end
```

| Function | Result |
| --- | --- |
| `assemblies()` / `images()` | array of `{ name, image }` for every loaded assembly |
| `classes([filter] [, limit] [, imageName])` | class handles, filtered by name/namespace substring (default limit 2000) |
| `fields(class)` | array of field handles (name, offset, type, typeName, static) |
| `methods(class)` | array of method handles (name, params, static, returnType) |
| `classInfo(class)` | `{ name, namespace, parent, image, size, valueType, enum, ptr }` |
| `dump(class)` | `classInfo` plus `fields` and `methods` arrays |

> `classes()` with no filter can return tens of thousands of entries in a large
> game; always pass a `filter` and/or `imageName` (for example
> `unity.classes("Enemy", 100, "Assembly-CSharp.dll")`) to keep it fast.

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
| `findObjectsOfType(class)` | every live instance of a type, as object handles |
| `objectName(handle)` | `UnityEngine.Object.name` of a handle |
| `getComponent(gameObject, class)` | a component on a GameObject, or `nil` |

`players()` is a convenience over `GameObject.FindGameObjectsWithTag`. For
multiplayer characters, tag remote avatars in the game (or query a networking
component's roster through `findClass`/`invoke`) and pass that tag.

`findObjectsOfType` is the most useful discovery tool on a real game: pass any
`MonoBehaviour` class (handle or `"Namespace.Class"` string) to get every active
instance in the scene. It prefers Unity 6's
`Object.FindObjectsByType(Type, FindObjectsSortMode)` and falls back to the
older `Object.FindObjectsOfType(Type)` automatically.

```lua
local hp = unity.field("EnemyController", "health")
for _, e in ipairs(unity.findObjectsOfType("EnemyController")) do
    unity.setField(e, hp, 1)
end
```

### GameObject hierarchy

| Function | Result |
| --- | --- |
| `childCount(gameObjectOrTransform)` | number of child transforms |
| `child(parent, index)` | the child Transform at a 0-based index |
| `children(parent)` | array of child Transform handles |
| `parent(transform)` | the parent Transform handle, or `nil` |

These accept either a GameObject or a Transform; a GameObject is resolved to its
Transform automatically.

## Object model

Create and interrogate managed objects directly through the backend.

| Function | Result |
| --- | --- |
| `new(class)` | a new, initialized instance (`il2cpp_object_new` + `runtime_object_init`) |
| `typeOf(class)` | the `System.Type` object for a class (for `GetComponent`/`FindObjectsOfType`) |
| `sizeOf(class)` | the instance size in bytes |
| `unbox(object)` | a `valueptr` handle to a boxed value type's inline data |
| `staticData(class)` | the integer address of the class's static field storage |

`staticData` pairs with the [`memory`](memory.md) module: add a static field's
`offset` to this base to read or write a static without a managed call.

## Garbage collector and debugger

Freezing the GC keeps object addresses stable while you scan or patch, which
matters on a moving/compacting collector.

| Function | Result |
| --- | --- |
| `gcDisable()` | pause GC collection (IL2CPP); returns `true` when applied |
| `gcEnable()` | resume GC collection |
| `gcCollect([generation])` | force a collection (default: all generations) |
| `debuggerAttached()` | `true` when a managed debugger is attached |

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
