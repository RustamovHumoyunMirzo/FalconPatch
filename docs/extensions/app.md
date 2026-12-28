# App Module

Load the module before using it:

```lua
local app = require("app")
```

## `package_name()`

Returns the patched app package name, or `nil` when Android context is
unavailable.

## `sdk_int()`

Returns `android.os.Build.VERSION.SDK_INT`, or `nil` when JNI is unavailable.
Alias: `sdkInt()`.

## `ndk_int()`

Returns the device API level read natively from the `ro.build.version.sdk`
system property, without going through JNI. Falls back to the NDK compile-time
`__ANDROID_API__` level when the property cannot be read. Use this when you need
the SDK level from native code paths or before the JNI bridge is ready.
Alias: `ndkInt()`.

## `current_activity()`

Returns the class name of the foreground activity tracked by the bootstrap, or
`nil` when no activity is resumed.

## `foreground()`

Returns `true` when a foreground activity is known.

```lua
if app.foreground() then
    fpatch.log(4, "activity: " .. (app.current_activity() or "unknown"))
end
```

## `activity_list()`

Returns an array of the fully-qualified activity class names declared in the
patched app's manifest, or an empty table when the information is unavailable.
Aliases: `activityList()`, `activities()`.

```lua
for _, name in ipairs(app.activity_list()) do
    fpatch.log(4, "activity: " .. name)
end
```

## `finishActivity()`

Finishes the current foreground activity on the UI thread. Returns `true` on
success, `false` when no activity is tracked. Alias: `finish()`.

## `finishAffinity()`

Finishes the current activity and all activities below it in the same task
(`Activity.finishAffinity()`), effectively closing the task. Returns `true` on
success, `false` when no activity is tracked.

## `createWindow([title])`

Creates a floating window (a `Dialog` hosted on the current activity) and
returns a **window object** whose content panel accepts the same elements as a
UI overlay. Returns `nil` when no activity is available.

```lua
local win = app.createWindow("Trainer")
local status = win:addText("Ready")
win:addButton("Enable"):onClick("on_enable")
win:addSwitch("God mode"):onClick("on_god")
win:show()

-- later
status:text("Running")
win:setTitle("Trainer (active)")
win:close()
```

Aliases: `app.window(...)` for `createWindow`.

### Window object

| Method | Description |
| --- | --- |
| `win:addButton(text)` | Adds a button; returns an element handle. |
| `win:addText(text)` | Adds a label; returns an element handle. |
| `win:addSwitch(text)` / `win:addToggle(text)` | Adds a switch. |
| `win:addCheckbox(text)` | Adds a checkbox. |
| `win:addList(text)` | Adds a list element. |
| `win:show()` / `win:hide()` | Shows or hides the window. |
| `win:close()` / `win:remove()` | Dismisses the window and removes its elements. |
| `win:title(text)` / `win:setTitle(text)` | Updates the window title. |
| `win:activity()` | Returns the host activity class name. |
| `win.id` | The numeric overlay id (shared with the `ui` element system). |

### Element handle

Elements returned by the `add*` methods expose:

| Method | Description |
| --- | --- |
| `el:set(key, value)` | Sets any element property (string/int/float/bool chosen by value type). |
| `el:text(value)` / `el:setText(value)` | Sets the element text. |
| `el:checked(value)` / `el:setChecked(value)` | Sets the checked/on state. |
| `el:onClick(name)` | Binds a click to the named event (handle with `events`). |
| `el.id` | The numeric element id. |

---

[< Extension index](README.md)
