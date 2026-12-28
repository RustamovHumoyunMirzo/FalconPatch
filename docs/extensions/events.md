# Events Module

Load the module before using it:

```lua
local events = require("events")
```

The Java bootstrap records activity lifecycle events and selected runtime
actions in a small FIFO queue.

## `poll()`

Returns the next event string, or `nil` when the queue is empty.

```lua
while true do
    local event = events.poll()
    if not event then break end
    fpatch.log(4, event)
end
```

## `drain()`

Returns all currently queued events as an array.

```lua
for _, event in ipairs(events.drain()) do
    fpatch.log(4, event)
end
```

## `emit(event)`

Adds a custom event string to the same queue and returns `true` when submitted.

```lua
events.emit("smoke:started")
```

Common event prefixes include `activity:`, `ui:`, and `intent:`.

## Lifecycle Events

The bootstrap emits Android lifecycle and memory callbacks as method-named
events, in addition to the legacy `activity:*` events. Each carries a payload
after a colon.

| Event | Payload | Source callback |
| --- | --- | --- |
| `onCreate` | activity class name | `Activity.onCreate` |
| `onStart` | activity class name | `Activity.onStart` |
| `onResume` | activity class name | `Activity.onResume` |
| `onPause` | activity class name | `Activity.onPause` |
| `onStop` | activity class name | `Activity.onStop` |
| `onSaveInstanceState` | activity class name | `Activity.onSaveInstanceState` |
| `onDestroy` | activity class name | `Activity.onDestroy` |
| `onLowMemory` | *(none)* | `ComponentCallbacks2.onLowMemory` |
| `onTrimMemory` | trim level (int) | `ComponentCallbacks2.onTrimMemory` |
| `onConfigurationChanged` | orientation (int) | `ComponentCallbacks2.onConfigurationChanged` |

### `on(name, fn)`

Registers a handler for an event base name (the part before the first `:`).
Multiple handlers per name are supported; each runs in registration order.

### `pump([max])`

Polls up to `max` queued events (default 256), dispatching each to the handlers
registered with `on` or the named helpers below. The payload (text after the
first `:`) is passed as the handler's single argument, or `nil` when there is
none. Returns the number of events processed. Call it from your main loop.
Alias: `dispatch([max])`.

### Named helpers

Each takes a single handler function and registers it for the matching event:
`onCreate`, `onStart`, `onResume`, `onPause`, `onStop`, `onSaveInstanceState`,
`onDestroy`, `onLowMemory`, `onTrimMemory`, `onConfigurationChanged`. Past-tense
aliases (`onCreated`, `onStarted`, `onResumed`, `onPaused`, `onStopped`,
`onDestroyed`) map to the same events.

```lua
local events = require("events")

events.onStarted(function(activity)
    fpatch.log(4, "started: " .. (activity or "?"))
end)

events.onTrimMemory(function(level)
    fpatch.log(5, "trim memory, level " .. tostring(level))
end)

events.on("intent:deeplink", function(data)
    fpatch.log(4, "deeplink: " .. tostring(data))
end)

-- Drive dispatch once per tick of your script's loop or timer:
events.pump()
```

> Note: `pump` consumes events from the same queue as `poll`/`drain`. Use one
> dispatch style per loop so handlers and manual polling do not race for events.

## Element Events

Register UI element events from the events module. Pass a handle returned from
`overlay:addButton`, `overlay:addCheckbox`, `overlay:addText`, or
`overlay:addWebView`.

| Function | Trigger |
| --- | --- |
| `onClick(element, event_name)` | click/tap |
| `onDown(element, event_name)` | touch press |
| `onUp(element, event_name)` | touch release/cancel |
| `onDrag(element, event_name)` | touch move |
| `onHover(element, event_name)` | pointer hover |

The event name is optional. If omitted, FalconPatch emits a default
`ui:<kind>:<element_id>` event. Touch, drag, and hover events append coordinate
data.

```lua
local ui = require("ui")
local events = require("events")

local overlay = ui.addOverlay()
local button = overlay:addButton("Refresh")
button:setCornerRadius(8)
events.onClick(button, "debug:refresh")

for _, event in ipairs(events.drain()) do
    if event == "debug:refresh" then
        fpatch.log(4, "refresh requested")
    end
end
```

---

[< Extension index](README.md)
