# Math Module

Game-math helpers for inspecting and debugging games at runtime. The module is
self-contained: it needs no scripting backend and works in any injected
process.

```lua
local math3d = require("math")
```

The Lua name `math` is already taken by the standard library, so bind the module
to a different local (for example `math3d` or `m`). Requiring it does not replace
Lua's built-in `math`.

## Scalars

| Function | Result |
| --- | --- |
| `clamp(v, lo, hi)` | `v` constrained to `[lo, hi]` |
| `clamp01(v)` | `v` constrained to `[0, 1]` |
| `lerp(a, b, t)` | linear interpolation `a + (b - a) * t` |
| `inverseLerp(a, b, v)` | the `t` in `[0, 1]` for `v` between `a` and `b` |
| `remap(v, inLo, inHi, outLo, outHi)` | rescale `v` from one range to another |
| `sign(v)` | `-1`, `0`, or `1` |
| `round(v)` | nearest integer |
| `fract(v)` | fractional part |
| `approx(a, b [, eps])` | `true` when `|a - b| <= eps` (default `1e-6`) |
| `smoothstep(edge0, edge1, x)` | smooth Hermite interpolation |
| `repeatv(t, length)` | wrap `t` into `[0, length)` (Unity `Mathf.Repeat`) |
| `pingpong(t, length)` | bounce `t` between `0` and `length` |
| `moveToward(current, target, maxDelta)` | step toward `target` by at most `maxDelta` |
| `wrapAngle(deg)` | wrap degrees into `(-180, 180]` |
| `deg2rad(deg)`, `rad2deg(rad)` | angle conversions |

## Vectors

Vectors are plain tables with `x`, `y`, `z` number fields; missing fields read
as `0`.

```lua
local a = math3d.vec3(1, 2, 3)
local b = math3d.vec3(4, 5, 6)
local mid = math3d.lerpVec(a, b, 0.5)
local dist = math3d.distance(a, b)
```

| Function | Result |
| --- | --- |
| `vec3(x, y, z)` | a new vector table |
| `add(a, b)`, `sub(a, b)` | component-wise sum/difference |
| `scale(v, s)` | `v` scaled by scalar `s` |
| `dot(a, b)` | dot product |
| `cross(a, b)` | cross product vector |
| `length(v)` | magnitude |
| `distance(a, b)` | distance between points |
| `normalize(v)` | unit vector (zero vector when `v` is near zero) |
| `lerpVec(a, b, t)` | per-component interpolation |
| `angle(a, b)` | angle between vectors in degrees |

## Matrices and projection

`matMulVec4(matrix, x, y, z [, w])` multiplies a column-major 4x4 matrix (Unity
`Matrix4x4` layout, element `(row, col)` at index `col*4 + row`, given as a
16-element array table) by a vector and returns `x, y, z, w`.

`project(matrix, x, y, z, screenWidth, screenHeight [, flipY])` multiplies a
world point by a view-projection matrix and maps the clip coordinates to screen
pixels. It returns `screenX, screenY, w`:

- `w` is the clip-space w (camera depth). `w > 0` means the point is in front of
  the camera; `w <= 0` means it is behind and the pixel coordinates are not
  meaningful (returned as `nil, nil, w`).
- Pass `flipY = true` for top-left-origin pixel space (Android overlays); omit
  it for Unity's bottom-left-origin screen space.

```lua
-- mvp is the camera's (projection * worldToCamera) matrix as 16 numbers.
local sx, sy, w = math3d.project(mvp, pos.x, pos.y, pos.z, 1080, 2340, true)
if w and w > 0 then
    overlay:position(sx, sy)
end
```

This is the pure-math core behind [`unity3d.worldToScreen`](unity3d.md); use it
when you already hold a view-projection matrix and want projection without a
managed call.

## Constants

`PI`, `DEG2RAD`, `RAD2DEG`, and `EPSILON` are available as fields on the module
table.

---

[< Extension index](README.md)
