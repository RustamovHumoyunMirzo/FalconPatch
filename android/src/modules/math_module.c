/*
 * FalconPatch "math" Lua extension.
 *
 * Game-math helpers for inspecting and debugging games at runtime: scalar
 * interpolation and clamping, 3D vector algebra, and 4x4 matrix projection used
 * to turn world coordinates into screen pixels (the pure-math core behind
 * `unity3d.worldToScreen`). Everything here is self-contained and needs no
 * scripting backend, so it works in any injected process.
 */
#include "fp_internal.h"

#include <lauxlib.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FP_DEG2RAD (M_PI / 180.0)
#define FP_RAD2DEG (180.0 / M_PI)
#define FP_EPSILON 1e-6

/* ---- Vector helpers -------------------------------------------------- */

static double field_number(lua_State *state, int index, const char *key) {
    double value = 0.0;
    lua_getfield(state, index, key);
    if (lua_isnumber(state, -1)) {
        value = (double)lua_tonumber(state, -1);
    }
    lua_pop(state, 1);
    return value;
}

static void read_vec3(lua_State *state, int index, double v[3]) {
    luaL_checktype(state, index, LUA_TTABLE);
    v[0] = field_number(state, index, "x");
    v[1] = field_number(state, index, "y");
    v[2] = field_number(state, index, "z");
}

static void push_vec3(lua_State *state, double x, double y, double z) {
    lua_createtable(state, 0, 3);
    lua_pushnumber(state, (lua_Number)x);
    lua_setfield(state, -2, "x");
    lua_pushnumber(state, (lua_Number)y);
    lua_setfield(state, -2, "y");
    lua_pushnumber(state, (lua_Number)z);
    lua_setfield(state, -2, "z");
}

/* ---- Scalars --------------------------------------------------------- */

static int lua_math_clamp(lua_State *state) {
    double v = luaL_checknumber(state, 1);
    double lo = luaL_checknumber(state, 2);
    double hi = luaL_checknumber(state, 3);
    if (lo > hi) {
        double tmp = lo;
        lo = hi;
        hi = tmp;
    }
    if (v < lo) {
        v = lo;
    } else if (v > hi) {
        v = hi;
    }
    lua_pushnumber(state, (lua_Number)v);
    return 1;
}

static int lua_math_clamp01(lua_State *state) {
    double v = luaL_checknumber(state, 1);
    lua_pushnumber(state, (lua_Number)(v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v)));
    return 1;
}

static int lua_math_lerp(lua_State *state) {
    double a = luaL_checknumber(state, 1);
    double b = luaL_checknumber(state, 2);
    double t = luaL_checknumber(state, 3);
    lua_pushnumber(state, (lua_Number)(a + (b - a) * t));
    return 1;
}

static int lua_math_inverse_lerp(lua_State *state) {
    double a = luaL_checknumber(state, 1);
    double b = luaL_checknumber(state, 2);
    double v = luaL_checknumber(state, 3);
    if (fabs(b - a) < FP_EPSILON) {
        lua_pushnumber(state, 0.0);
    } else {
        double t = (v - a) / (b - a);
        lua_pushnumber(state, (lua_Number)(t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t)));
    }
    return 1;
}

static int lua_math_remap(lua_State *state) {
    double v = luaL_checknumber(state, 1);
    double in_lo = luaL_checknumber(state, 2);
    double in_hi = luaL_checknumber(state, 3);
    double out_lo = luaL_checknumber(state, 4);
    double out_hi = luaL_checknumber(state, 5);
    double t = fabs(in_hi - in_lo) < FP_EPSILON ? 0.0 : (v - in_lo) / (in_hi - in_lo);
    lua_pushnumber(state, (lua_Number)(out_lo + (out_hi - out_lo) * t));
    return 1;
}

static int lua_math_sign(lua_State *state) {
    double v = luaL_checknumber(state, 1);
    lua_pushnumber(state, (lua_Number)(v > 0.0 ? 1.0 : (v < 0.0 ? -1.0 : 0.0)));
    return 1;
}

static int lua_math_round(lua_State *state) {
    lua_pushnumber(state, (lua_Number)round(luaL_checknumber(state, 1)));
    return 1;
}

static int lua_math_fract(lua_State *state) {
    double v = luaL_checknumber(state, 1);
    lua_pushnumber(state, (lua_Number)(v - floor(v)));
    return 1;
}

static int lua_math_approx(lua_State *state) {
    double a = luaL_checknumber(state, 1);
    double b = luaL_checknumber(state, 2);
    double eps = luaL_optnumber(state, 3, FP_EPSILON);
    lua_pushboolean(state, fabs(a - b) <= eps);
    return 1;
}

static int lua_math_smoothstep(lua_State *state) {
    double edge0 = luaL_checknumber(state, 1);
    double edge1 = luaL_checknumber(state, 2);
    double x = luaL_checknumber(state, 3);
    double t;
    if (fabs(edge1 - edge0) < FP_EPSILON) {
        lua_pushnumber(state, (lua_Number)(x < edge0 ? 0.0 : 1.0));
        return 1;
    }
    t = (x - edge0) / (edge1 - edge0);
    t = t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
    lua_pushnumber(state, (lua_Number)(t * t * (3.0 - 2.0 * t)));
    return 1;
}

static int lua_math_repeat(lua_State *state) {
    double t = luaL_checknumber(state, 1);
    double length = luaL_checknumber(state, 2);
    if (fabs(length) < FP_EPSILON) {
        lua_pushnumber(state, 0.0);
        return 1;
    }
    lua_pushnumber(state, (lua_Number)(t - floor(t / length) * length));
    return 1;
}

static int lua_math_ping_pong(lua_State *state) {
    double t = luaL_checknumber(state, 1);
    double length = luaL_checknumber(state, 2);
    double r;
    if (fabs(length) < FP_EPSILON) {
        lua_pushnumber(state, 0.0);
        return 1;
    }
    r = t - floor(t / (2.0 * length)) * (2.0 * length);
    lua_pushnumber(state, (lua_Number)(r <= length ? r : 2.0 * length - r));
    return 1;
}

static int lua_math_move_toward(lua_State *state) {
    double current = luaL_checknumber(state, 1);
    double target = luaL_checknumber(state, 2);
    double max_delta = luaL_checknumber(state, 3);
    double diff = target - current;
    if (fabs(diff) <= max_delta) {
        lua_pushnumber(state, (lua_Number)target);
    } else {
        lua_pushnumber(state, (lua_Number)(current + (diff > 0.0 ? 1.0 : -1.0) * max_delta));
    }
    return 1;
}

static int lua_math_wrap_angle(lua_State *state) {
    double deg = luaL_checknumber(state, 1);
    deg = fmod(deg + 180.0, 360.0);
    if (deg < 0.0) {
        deg += 360.0;
    }
    lua_pushnumber(state, (lua_Number)(deg - 180.0));
    return 1;
}

static int lua_math_deg2rad(lua_State *state) {
    lua_pushnumber(state, (lua_Number)(luaL_checknumber(state, 1) * FP_DEG2RAD));
    return 1;
}

static int lua_math_rad2deg(lua_State *state) {
    lua_pushnumber(state, (lua_Number)(luaL_checknumber(state, 1) * FP_RAD2DEG));
    return 1;
}

/* ---- Vectors --------------------------------------------------------- */

static int lua_math_vec3(lua_State *state) {
    push_vec3(state, luaL_optnumber(state, 1, 0.0), luaL_optnumber(state, 2, 0.0),
              luaL_optnumber(state, 3, 0.0));
    return 1;
}

static int lua_math_add(lua_State *state) {
    double a[3];
    double b[3];
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    push_vec3(state, a[0] + b[0], a[1] + b[1], a[2] + b[2]);
    return 1;
}

static int lua_math_sub(lua_State *state) {
    double a[3];
    double b[3];
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    push_vec3(state, a[0] - b[0], a[1] - b[1], a[2] - b[2]);
    return 1;
}

static int lua_math_scale(lua_State *state) {
    double a[3];
    double s = luaL_checknumber(state, 2);
    read_vec3(state, 1, a);
    push_vec3(state, a[0] * s, a[1] * s, a[2] * s);
    return 1;
}

static int lua_math_dot(lua_State *state) {
    double a[3];
    double b[3];
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    lua_pushnumber(state, (lua_Number)(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]));
    return 1;
}

static int lua_math_cross(lua_State *state) {
    double a[3];
    double b[3];
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    push_vec3(state, a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
              a[0] * b[1] - a[1] * b[0]);
    return 1;
}

static int lua_math_length(lua_State *state) {
    double a[3];
    read_vec3(state, 1, a);
    lua_pushnumber(state, (lua_Number)sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]));
    return 1;
}

static int lua_math_distance(lua_State *state) {
    double a[3];
    double b[3];
    double dx;
    double dy;
    double dz;
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    dx = a[0] - b[0];
    dy = a[1] - b[1];
    dz = a[2] - b[2];
    lua_pushnumber(state, (lua_Number)sqrt(dx * dx + dy * dy + dz * dz));
    return 1;
}

static int lua_math_normalize(lua_State *state) {
    double a[3];
    double len;
    read_vec3(state, 1, a);
    len = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (len < FP_EPSILON) {
        push_vec3(state, 0.0, 0.0, 0.0);
    } else {
        push_vec3(state, a[0] / len, a[1] / len, a[2] / len);
    }
    return 1;
}

static int lua_math_lerp_vec(lua_State *state) {
    double a[3];
    double b[3];
    double t = luaL_checknumber(state, 3);
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    push_vec3(state, a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
              a[2] + (b[2] - a[2]) * t);
    return 1;
}

static int lua_math_angle(lua_State *state) {
    double a[3];
    double b[3];
    double la;
    double lb;
    double d;
    double c;
    read_vec3(state, 1, a);
    read_vec3(state, 2, b);
    la = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    lb = sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    if (la < FP_EPSILON || lb < FP_EPSILON) {
        lua_pushnumber(state, 0.0);
        return 1;
    }
    d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    c = d / (la * lb);
    c = c < -1.0 ? -1.0 : (c > 1.0 ? 1.0 : c);
    lua_pushnumber(state, (lua_Number)(acos(c) * FP_RAD2DEG));
    return 1;
}

/* ---- Matrices and projection ----------------------------------------- */

/* Reads a 16-element column-major 4x4 matrix (Unity Matrix4x4 layout, element
 * (row, col) at index col*4 + row) from an array table at `index`. */
static void read_matrix(lua_State *state, int index, double m[16]) {
    int i;
    luaL_checktype(state, index, LUA_TTABLE);
    for (i = 0; i < 16; i++) {
        lua_geti(state, index, i + 1);
        m[i] = lua_isnumber(state, -1) ? (double)lua_tonumber(state, -1) : 0.0;
        lua_pop(state, 1);
    }
}

static void mat_mul_vec4(const double m[16], double x, double y, double z,
                         double w, double out[4]) {
    out[0] = m[0] * x + m[4] * y + m[8] * z + m[12] * w;
    out[1] = m[1] * x + m[5] * y + m[9] * z + m[13] * w;
    out[2] = m[2] * x + m[6] * y + m[10] * z + m[14] * w;
    out[3] = m[3] * x + m[7] * y + m[11] * z + m[15] * w;
}

static int lua_math_mat_mul_vec4(lua_State *state) {
    double m[16];
    double out[4];
    read_matrix(state, 1, m);
    mat_mul_vec4(m, luaL_checknumber(state, 2), luaL_checknumber(state, 3),
                 luaL_checknumber(state, 4), luaL_optnumber(state, 5, 1.0), out);
    lua_pushnumber(state, (lua_Number)out[0]);
    lua_pushnumber(state, (lua_Number)out[1]);
    lua_pushnumber(state, (lua_Number)out[2]);
    lua_pushnumber(state, (lua_Number)out[3]);
    return 4;
}

/*
 * project(matrix16, x, y, z, screenWidth, screenHeight[, flipY])
 *
 * Multiplies a world point by a 4x4 view-projection matrix and maps the clip
 * coordinates to screen pixels. Returns screenX, screenY, and the clip-space w
 * (the camera-space depth): w > 0 means the point is in front of the camera,
 * w <= 0 means it is behind and the screen coordinates are not meaningful.
 * Pass flipY = true for top-left-origin pixel space (Android overlays); omit it
 * for Unity's bottom-left-origin screen space.
 */
static int lua_math_project(lua_State *state) {
    double m[16];
    double clip[4];
    double width;
    double height;
    int flip_y;
    double ndc_x;
    double ndc_y;

    read_matrix(state, 1, m);
    mat_mul_vec4(m, luaL_checknumber(state, 2), luaL_checknumber(state, 3),
                 luaL_checknumber(state, 4), 1.0, clip);
    width = luaL_checknumber(state, 5);
    height = luaL_checknumber(state, 6);
    flip_y = lua_toboolean(state, 7);

    if (fabs(clip[3]) < FP_EPSILON) {
        lua_pushnil(state);
        lua_pushnil(state);
        lua_pushnumber(state, (lua_Number)clip[3]);
        return 3;
    }
    ndc_x = clip[0] / clip[3];
    ndc_y = clip[1] / clip[3];
    lua_pushnumber(state, (lua_Number)((ndc_x * 0.5 + 0.5) * width));
    if (flip_y) {
        lua_pushnumber(state, (lua_Number)((1.0 - (ndc_y * 0.5 + 0.5)) * height));
    } else {
        lua_pushnumber(state, (lua_Number)((ndc_y * 0.5 + 0.5) * height));
    }
    lua_pushnumber(state, (lua_Number)clip[3]);
    return 3;
}

int fp_open_math_module(lua_State *state) {
    static const luaL_Reg functions[] = {
        {"clamp", lua_math_clamp},
        {"clamp01", lua_math_clamp01},
        {"lerp", lua_math_lerp},
        {"inverseLerp", lua_math_inverse_lerp},
        {"remap", lua_math_remap},
        {"sign", lua_math_sign},
        {"round", lua_math_round},
        {"fract", lua_math_fract},
        {"approx", lua_math_approx},
        {"smoothstep", lua_math_smoothstep},
        {"repeatv", lua_math_repeat},
        {"pingpong", lua_math_ping_pong},
        {"moveToward", lua_math_move_toward},
        {"wrapAngle", lua_math_wrap_angle},
        {"deg2rad", lua_math_deg2rad},
        {"rad2deg", lua_math_rad2deg},
        {"vec3", lua_math_vec3},
        {"add", lua_math_add},
        {"sub", lua_math_sub},
        {"scale", lua_math_scale},
        {"dot", lua_math_dot},
        {"cross", lua_math_cross},
        {"length", lua_math_length},
        {"distance", lua_math_distance},
        {"normalize", lua_math_normalize},
        {"lerpVec", lua_math_lerp_vec},
        {"angle", lua_math_angle},
        {"matMulVec4", lua_math_mat_mul_vec4},
        {"project", lua_math_project},
        {NULL, NULL}
    };

    luaL_newlib(state, functions);
    lua_pushnumber(state, (lua_Number)M_PI);
    lua_setfield(state, -2, "PI");
    lua_pushnumber(state, (lua_Number)FP_DEG2RAD);
    lua_setfield(state, -2, "DEG2RAD");
    lua_pushnumber(state, (lua_Number)FP_RAD2DEG);
    lua_setfield(state, -2, "RAD2DEG");
    lua_pushnumber(state, (lua_Number)FP_EPSILON);
    lua_setfield(state, -2, "EPSILON");
    return 1;
}
