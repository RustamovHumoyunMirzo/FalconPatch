/*
 * FalconPatch "unity3d" Lua extension.
 *
 * A runtime inspector for Unity games on Android. It attaches to whichever
 * scripting backend the game ships - IL2CPP (libil2cpp.so) or Mono
 * (libmono*.so) - through the backend's public embedding API, resolved lazily
 * with dlsym so the module stays inert in non-Unity processes. From Lua a dev
 * can read the Unity version, resolve classes/methods/fields by name, read and
 * write instance and static fields, invoke methods, walk transforms, locate
 * player objects by tag, and project world coordinates to screen pixels.
 *
 * It is a debugging tool for developers testing their own games and
 * anti-cheat: every entry point degrades to nil/false when no backend is
 * present, and nothing here depends on rebuilding the APK - scripts shipped
 * through `fpatch inject` run at process start and can seed values before the
 * game's own code observes them.
 *
 * The field/offset and array layouts follow the documented, stable IL2CPP and
 * Mono ABIs and are selected by pointer width at runtime.
 */
#include "fp_internal.h"

#include <dlfcn.h>
#include <lauxlib.h>
#include <stdint.h>
#include <string.h>

/* MonoTypeEnum / Il2CppTypeEnum values (shared between both backends). */
#define FP_T_BOOLEAN 0x02
#define FP_T_CHAR 0x03
#define FP_T_I1 0x04
#define FP_T_U1 0x05
#define FP_T_I2 0x06
#define FP_T_U2 0x07
#define FP_T_I4 0x08
#define FP_T_U4 0x09
#define FP_T_I8 0x0a
#define FP_T_U8 0x0b
#define FP_T_R4 0x0c
#define FP_T_R8 0x0d
#define FP_T_STRING 0x0e
#define FP_T_PTR 0x0f
#define FP_T_VALUETYPE 0x11
#define FP_T_CLASS 0x12
#define FP_T_OBJECT 0x1c
#define FP_T_SZARRAY 0x1d

#define FP_UNITY_MAX_IMAGES 512
#define FP_UNITY_MAX_ARRAY 8192
#define FP_UNITY_MAX_ARGS 8

typedef enum {
    FP_UNITY_NONE = 0,
    FP_UNITY_MONO = 1,
    FP_UNITY_IL2CPP = 2
} FpUnityBackend;

typedef struct {
    FpUnityBackend backend;
    int engine_present;
    int initialized;
    void *domain;

    /* IL2CPP embedding API. */
    void *(*il2cpp_domain_get)(void);
    void *(*il2cpp_thread_attach)(void *domain);
    void **(*il2cpp_domain_get_assemblies)(void *domain, size_t *size);
    void *(*il2cpp_assembly_get_image)(void *assembly);
    void *(*il2cpp_class_from_name)(void *image, const char *ns, const char *name);
    const char *(*il2cpp_class_get_name)(void *klass);
    void *(*il2cpp_class_get_method_from_name)(void *klass, const char *name, int argc);
    void *(*il2cpp_class_get_field_from_name)(void *klass, const char *name);
    size_t (*il2cpp_field_get_offset)(void *field);
    void (*il2cpp_field_static_get_value)(void *field, void *out);
    void (*il2cpp_field_static_set_value)(void *field, void *value);
    void *(*il2cpp_field_get_type)(void *field);
    int (*il2cpp_type_get_type)(void *type);
    void *(*il2cpp_runtime_invoke)(void *method, void *obj, void **params, void **exc);
    void *(*il2cpp_object_get_class)(void *obj);
    void *(*il2cpp_string_new)(const char *str);
    uint16_t *(*il2cpp_string_chars)(void *str);
    int (*il2cpp_string_length)(void *str);
    uint32_t (*il2cpp_array_length)(void *array);

    /* Mono embedding API. */
    void *(*mono_get_root_domain)(void);
    void *(*mono_thread_attach)(void *domain);
    void (*mono_assembly_foreach)(void *func, void *user);
    void *(*mono_assembly_get_image)(void *assembly);
    void *(*mono_class_from_name)(void *image, const char *ns, const char *name);
    const char *(*mono_class_get_name)(void *klass);
    void *(*mono_class_get_method_from_name)(void *klass, const char *name, int argc);
    void *(*mono_class_get_field_from_name)(void *klass, const char *name);
    uint32_t (*mono_field_get_offset)(void *field);
    void (*mono_field_get_value)(void *obj, void *field, void *out);
    void (*mono_field_set_value)(void *obj, void *field, void *value);
    void (*mono_field_static_get_value)(void *vtable, void *field, void *out);
    void (*mono_field_static_set_value)(void *vtable, void *field, void *value);
    void *(*mono_field_get_type)(void *field);
    int (*mono_type_get_type)(void *type);
    void *(*mono_class_vtable)(void *domain, void *klass);
    void *(*mono_runtime_invoke)(void *method, void *obj, void **params, void **exc);
    void *(*mono_object_get_class)(void *obj);
    void *(*mono_string_new)(void *domain, const char *text);
    char *(*mono_string_to_utf8)(void *str);
    void (*mono_free)(void *ptr);
    const char *(*mono_get_runtime_build_info)(void);
} FpUnity;

static FpUnity g_unity;
static void *g_mono_images[FP_UNITY_MAX_IMAGES];
static size_t g_mono_image_count;

#define FP_RESOLVE(handle, field, name) \
    do { *(void **)(&g_unity.field) = dlsym((handle), (name)); } while (0)

static void *open_library(const char *name) {
    void *handle = dlopen(name, RTLD_NOW | RTLD_NOLOAD);
    if (!handle) {
        handle = dlopen(name, RTLD_NOW);
    }
    return handle;
}

static void mono_image_collector(void *assembly, void *user) {
    void *image;
    (void)user;
    if (!g_unity.mono_assembly_get_image || g_mono_image_count >= FP_UNITY_MAX_IMAGES) {
        return;
    }
    image = g_unity.mono_assembly_get_image(assembly);
    if (image) {
        g_mono_images[g_mono_image_count++] = image;
    }
}

static void resolve_il2cpp(void *handle) {
    FP_RESOLVE(handle, il2cpp_domain_get, "il2cpp_domain_get");
    FP_RESOLVE(handle, il2cpp_thread_attach, "il2cpp_thread_attach");
    FP_RESOLVE(handle, il2cpp_domain_get_assemblies, "il2cpp_domain_get_assemblies");
    FP_RESOLVE(handle, il2cpp_assembly_get_image, "il2cpp_assembly_get_image");
    FP_RESOLVE(handle, il2cpp_class_from_name, "il2cpp_class_from_name");
    FP_RESOLVE(handle, il2cpp_class_get_name, "il2cpp_class_get_name");
    FP_RESOLVE(handle, il2cpp_class_get_method_from_name, "il2cpp_class_get_method_from_name");
    FP_RESOLVE(handle, il2cpp_class_get_field_from_name, "il2cpp_class_get_field_from_name");
    FP_RESOLVE(handle, il2cpp_field_get_offset, "il2cpp_field_get_offset");
    FP_RESOLVE(handle, il2cpp_field_static_get_value, "il2cpp_field_static_get_value");
    FP_RESOLVE(handle, il2cpp_field_static_set_value, "il2cpp_field_static_set_value");
    FP_RESOLVE(handle, il2cpp_field_get_type, "il2cpp_field_get_type");
    FP_RESOLVE(handle, il2cpp_type_get_type, "il2cpp_type_get_type");
    FP_RESOLVE(handle, il2cpp_runtime_invoke, "il2cpp_runtime_invoke");
    FP_RESOLVE(handle, il2cpp_object_get_class, "il2cpp_object_get_class");
    FP_RESOLVE(handle, il2cpp_string_new, "il2cpp_string_new");
    FP_RESOLVE(handle, il2cpp_string_chars, "il2cpp_string_chars");
    FP_RESOLVE(handle, il2cpp_string_length, "il2cpp_string_length");
    FP_RESOLVE(handle, il2cpp_array_length, "il2cpp_array_length");

    if (g_unity.il2cpp_domain_get && g_unity.il2cpp_class_from_name) {
        g_unity.backend = FP_UNITY_IL2CPP;
        g_unity.domain = g_unity.il2cpp_domain_get();
        if (g_unity.il2cpp_thread_attach && g_unity.domain) {
            g_unity.il2cpp_thread_attach(g_unity.domain);
        }
    }
}

static void resolve_mono(void *handle) {
    FP_RESOLVE(handle, mono_get_root_domain, "mono_get_root_domain");
    FP_RESOLVE(handle, mono_thread_attach, "mono_thread_attach");
    FP_RESOLVE(handle, mono_assembly_foreach, "mono_assembly_foreach");
    FP_RESOLVE(handle, mono_assembly_get_image, "mono_assembly_get_image");
    FP_RESOLVE(handle, mono_class_from_name, "mono_class_from_name");
    FP_RESOLVE(handle, mono_class_get_name, "mono_class_get_name");
    FP_RESOLVE(handle, mono_class_get_method_from_name, "mono_class_get_method_from_name");
    FP_RESOLVE(handle, mono_class_get_field_from_name, "mono_class_get_field_from_name");
    FP_RESOLVE(handle, mono_field_get_offset, "mono_field_get_offset");
    FP_RESOLVE(handle, mono_field_get_value, "mono_field_get_value");
    FP_RESOLVE(handle, mono_field_set_value, "mono_field_set_value");
    FP_RESOLVE(handle, mono_field_static_get_value, "mono_field_static_get_value");
    FP_RESOLVE(handle, mono_field_static_set_value, "mono_field_static_set_value");
    FP_RESOLVE(handle, mono_field_get_type, "mono_field_get_type");
    FP_RESOLVE(handle, mono_type_get_type, "mono_type_get_type");
    FP_RESOLVE(handle, mono_class_vtable, "mono_class_vtable");
    FP_RESOLVE(handle, mono_runtime_invoke, "mono_runtime_invoke");
    FP_RESOLVE(handle, mono_object_get_class, "mono_object_get_class");
    FP_RESOLVE(handle, mono_string_new, "mono_string_new");
    FP_RESOLVE(handle, mono_string_to_utf8, "mono_string_to_utf8");
    FP_RESOLVE(handle, mono_free, "mono_free");
    FP_RESOLVE(handle, mono_get_runtime_build_info, "mono_get_runtime_build_info");

    if (g_unity.mono_get_root_domain && g_unity.mono_class_from_name) {
        g_unity.backend = FP_UNITY_MONO;
        g_unity.domain = g_unity.mono_get_root_domain();
        if (g_unity.mono_thread_attach && g_unity.domain) {
            g_unity.mono_thread_attach(g_unity.domain);
        }
        if (g_unity.mono_assembly_foreach) {
            g_mono_image_count = 0;
            g_unity.mono_assembly_foreach((void *)mono_image_collector, NULL);
        }
    }
}

static void ensure_initialized(void) {
    void *handle;
    static const char *mono_names[] = {
        "libmono.so", "libmonobdwgc-2.0.so", "libmonosgen-2.0.so", NULL
    };
    int i;

    if (g_unity.initialized) {
        return;
    }
    g_unity.initialized = 1;

    if (open_library("libunity.so")) {
        g_unity.engine_present = 1;
    }

    handle = open_library("libil2cpp.so");
    if (handle) {
        g_unity.engine_present = 1;
        resolve_il2cpp(handle);
        if (g_unity.backend == FP_UNITY_IL2CPP) {
            return;
        }
    }
    for (i = 0; mono_names[i]; i++) {
        handle = open_library(mono_names[i]);
        if (handle) {
            g_unity.engine_present = 1;
            resolve_mono(handle);
            if (g_unity.backend == FP_UNITY_MONO) {
                return;
            }
        }
    }
}

/* ---- Handle helpers -------------------------------------------------- */

static void push_handle(lua_State *state, const char *kind, void *ptr) {
    if (!ptr) {
        lua_pushnil(state);
        return;
    }
    lua_createtable(state, 0, 2);
    lua_pushstring(state, kind);
    lua_setfield(state, -2, "kind");
    lua_pushlightuserdata(state, ptr);
    lua_setfield(state, -2, "ptr");
}

static void *handle_ptr(lua_State *state, int index) {
    void *ptr;
    if (lua_isnoneornil(state, index)) {
        return NULL;
    }
    luaL_checktype(state, index, LUA_TTABLE);
    lua_getfield(state, index, "ptr");
    ptr = lua_touserdata(state, -1);
    lua_pop(state, 1);
    return ptr;
}

static int handle_field_int(lua_State *state, int index, const char *key, int fallback) {
    int value = fallback;
    lua_getfield(state, index, key);
    if (lua_isinteger(state, -1)) {
        value = (int)lua_tointeger(state, -1);
    }
    lua_pop(state, 1);
    return value;
}

/* ---- Class / method / field resolution ------------------------------- */

static void *find_class(const char *ns, const char *name) {
    void *klass = NULL;

    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_domain_get_assemblies) {
        size_t count = 0;
        void **assemblies = g_unity.il2cpp_domain_get_assemblies(g_unity.domain, &count);
        size_t i;
        for (i = 0; assemblies && i < count; i++) {
            void *image = g_unity.il2cpp_assembly_get_image(assemblies[i]);
            if (image) {
                klass = g_unity.il2cpp_class_from_name(image, ns, name);
                if (klass) {
                    return klass;
                }
            }
        }
    } else if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_class_from_name) {
        size_t i;
        for (i = 0; i < g_mono_image_count; i++) {
            klass = g_unity.mono_class_from_name(g_mono_images[i], ns, name);
            if (klass) {
                return klass;
            }
        }
    }
    return NULL;
}

static void *resolve_method(void *klass, const char *name, int argc) {
    if (!klass) {
        return NULL;
    }
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_class_get_method_from_name) {
        return g_unity.il2cpp_class_get_method_from_name(klass, name, argc);
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_class_get_method_from_name) {
        return g_unity.mono_class_get_method_from_name(klass, name, argc);
    }
    return NULL;
}

static void *resolve_field(void *klass, const char *name) {
    if (!klass) {
        return NULL;
    }
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_class_get_field_from_name) {
        return g_unity.il2cpp_class_get_field_from_name(klass, name);
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_class_get_field_from_name) {
        return g_unity.mono_class_get_field_from_name(klass, name);
    }
    return NULL;
}

static int field_type_enum(void *field) {
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_field_get_type &&
        g_unity.il2cpp_type_get_type) {
        void *type = g_unity.il2cpp_field_get_type(field);
        return type ? g_unity.il2cpp_type_get_type(type) : 0;
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_field_get_type &&
        g_unity.mono_type_get_type) {
        void *type = g_unity.mono_field_get_type(field);
        return type ? g_unity.mono_type_get_type(type) : 0;
    }
    return 0;
}

static size_t field_offset(void *field) {
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_field_get_offset) {
        return g_unity.il2cpp_field_get_offset(field);
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_field_get_offset) {
        return (size_t)g_unity.mono_field_get_offset(field);
    }
    return 0;
}

/* ---- Managed strings ------------------------------------------------- */

static void utf16_to_utf8(const uint16_t *src, int len, luaL_Buffer *buffer) {
    int i;
    for (i = 0; i < len; i++) {
        uint32_t cp = src[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < len &&
            src[i + 1] >= 0xDC00u && src[i + 1] <= 0xDFFFu) {
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (src[i + 1] - 0xDC00u);
            i++;
        }
        if (cp < 0x80u) {
            luaL_addchar(buffer, (char)cp);
        } else if (cp < 0x800u) {
            luaL_addchar(buffer, (char)(0xC0u | (cp >> 6)));
            luaL_addchar(buffer, (char)(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            luaL_addchar(buffer, (char)(0xE0u | (cp >> 12)));
            luaL_addchar(buffer, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
            luaL_addchar(buffer, (char)(0x80u | (cp & 0x3Fu)));
        } else {
            luaL_addchar(buffer, (char)(0xF0u | (cp >> 18)));
            luaL_addchar(buffer, (char)(0x80u | ((cp >> 12) & 0x3Fu)));
            luaL_addchar(buffer, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
            luaL_addchar(buffer, (char)(0x80u | (cp & 0x3Fu)));
        }
    }
}

static int push_managed_string(lua_State *state, void *str) {
    if (!str) {
        lua_pushnil(state);
        return 1;
    }
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_string_chars) {
        uint16_t *chars = g_unity.il2cpp_string_chars(str);
        int len;
        luaL_Buffer buffer;
        if (g_unity.il2cpp_string_length) {
            len = g_unity.il2cpp_string_length(str);
        } else {
            /* length int32 lives right after the object header. */
            len = *(int32_t *)((char *)str + 2 * sizeof(void *));
        }
        if (!chars || len < 0 || len > (1 << 20)) {
            lua_pushnil(state);
            return 1;
        }
        luaL_buffinit(state, &buffer);
        utf16_to_utf8(chars, len, &buffer);
        luaL_pushresult(&buffer);
        return 1;
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_string_to_utf8) {
        char *utf8 = g_unity.mono_string_to_utf8(str);
        if (!utf8) {
            lua_pushnil(state);
            return 1;
        }
        lua_pushstring(state, utf8);
        if (g_unity.mono_free) {
            g_unity.mono_free(utf8);
        }
        return 1;
    }
    lua_pushnil(state);
    return 1;
}

static void *new_managed_string(const char *text) {
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_string_new) {
        return g_unity.il2cpp_string_new(text ? text : "");
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_string_new) {
        return g_unity.mono_string_new(g_unity.domain, text ? text : "");
    }
    return NULL;
}

/* ---- Metadata -------------------------------------------------------- */

static int lua_unity_available(lua_State *state) {
    ensure_initialized();
    lua_pushboolean(state, g_unity.engine_present && g_unity.backend != FP_UNITY_NONE);
    return 1;
}

static const char *backend_name(void) {
    switch (g_unity.backend) {
        case FP_UNITY_IL2CPP:
            return "il2cpp";
        case FP_UNITY_MONO:
            return "mono";
        default:
            return NULL;
    }
}

static int lua_unity_backend(lua_State *state) {
    const char *name;
    ensure_initialized();
    name = backend_name();
    if (name) {
        lua_pushstring(state, name);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

/* Invokes a static no-argument getter and returns its managed-string result. */
static void *invoke_static_string_getter(const char *ns, const char *klass_name,
                                         const char *method_name) {
    void *klass = find_class(ns, klass_name);
    void *method = resolve_method(klass, method_name, 0);
    void *exc = NULL;
    if (!method) {
        return NULL;
    }
    if (g_unity.backend == FP_UNITY_IL2CPP) {
        return g_unity.il2cpp_runtime_invoke(method, NULL, NULL, &exc);
    }
    if (g_unity.backend == FP_UNITY_MONO) {
        return g_unity.mono_runtime_invoke(method, NULL, NULL, &exc);
    }
    return NULL;
}

static int lua_unity_version(lua_State *state) {
    void *result;
    ensure_initialized();
    if (g_unity.backend == FP_UNITY_NONE) {
        lua_pushnil(state);
        return 1;
    }
    /* UnityEngine.Application.get_unityVersion() returns a managed string. */
    result = invoke_static_string_getter("UnityEngine", "Application", "get_unityVersion");
    return push_managed_string(state, result);
}

static int lua_unity_info(lua_State *state) {
    const char *name;
    ensure_initialized();
    lua_createtable(state, 0, 4);
    lua_pushboolean(state, g_unity.engine_present);
    lua_setfield(state, -2, "engine");
    name = backend_name();
    if (name) {
        lua_pushstring(state, name);
    } else {
        lua_pushnil(state);
    }
    lua_setfield(state, -2, "backend");
    lua_unity_version(state);
    lua_setfield(state, -2, "version");
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_get_runtime_build_info) {
        lua_pushstring(state, g_unity.mono_get_runtime_build_info());
        lua_setfield(state, -2, "runtime");
    }
    return 1;
}

/* ---- Class / method / field Lua API ---------------------------------- */

static int lua_unity_find_class(lua_State *state) {
    const char *ns = luaL_checkstring(state, 1);
    const char *name = luaL_optstring(state, 2, NULL);
    void *klass;
    ensure_initialized();
    if (!name) {
        /* Allow "Namespace.Class" as a single argument. */
        const char *dot = strrchr(ns, '.');
        if (dot) {
            lua_pushlstring(state, ns, (size_t)(dot - ns));
            name = dot + 1;
            ns = lua_tostring(state, -1);
        } else {
            name = ns;
            ns = "";
        }
    }
    klass = find_class(ns, name);
    push_handle(state, "class", klass);
    return 1;
}

static int lua_unity_method(lua_State *state) {
    void *klass = handle_ptr(state, 1);
    const char *name = luaL_checkstring(state, 2);
    int argc = (int)luaL_optinteger(state, 3, 0);
    ensure_initialized();
    push_handle(state, "method", resolve_method(klass, name, argc));
    return 1;
}

static int lua_unity_field(lua_State *state) {
    void *klass = handle_ptr(state, 1);
    const char *name = luaL_checkstring(state, 2);
    void *field;
    ensure_initialized();
    field = resolve_field(klass, name);
    if (!field) {
        lua_pushnil(state);
        return 1;
    }
    lua_createtable(state, 0, 5);
    lua_pushstring(state, "field");
    lua_setfield(state, -2, "kind");
    lua_pushlightuserdata(state, field);
    lua_setfield(state, -2, "ptr");
    lua_pushlightuserdata(state, klass);
    lua_setfield(state, -2, "class");
    lua_pushinteger(state, (lua_Integer)field_offset(field));
    lua_setfield(state, -2, "offset");
    lua_pushinteger(state, field_type_enum(field));
    lua_setfield(state, -2, "type");
    return 1;
}

/* ---- Field read / write ---------------------------------------------- */

static void push_typed_value(lua_State *state, int type, const void *data) {
    switch (type) {
        case FP_T_BOOLEAN:
            lua_pushboolean(state, *(const uint8_t *)data != 0);
            break;
        case FP_T_I1:
            lua_pushinteger(state, *(const int8_t *)data);
            break;
        case FP_T_U1:
            lua_pushinteger(state, *(const uint8_t *)data);
            break;
        case FP_T_CHAR:
        case FP_T_U2:
            lua_pushinteger(state, *(const uint16_t *)data);
            break;
        case FP_T_I2:
            lua_pushinteger(state, *(const int16_t *)data);
            break;
        case FP_T_I4:
            lua_pushinteger(state, *(const int32_t *)data);
            break;
        case FP_T_U4:
            lua_pushinteger(state, *(const uint32_t *)data);
            break;
        case FP_T_I8:
            lua_pushinteger(state, (lua_Integer)*(const int64_t *)data);
            break;
        case FP_T_U8:
            lua_pushinteger(state, (lua_Integer)*(const uint64_t *)data);
            break;
        case FP_T_R4:
            lua_pushnumber(state, (lua_Number)*(const float *)data);
            break;
        case FP_T_R8:
            lua_pushnumber(state, (lua_Number)*(const double *)data);
            break;
        case FP_T_STRING:
            push_managed_string(state, *(void *const *)data);
            break;
        default:
            push_handle(state, "object", *(void *const *)data);
            break;
    }
}

static int lua_unity_get_field(lua_State *state) {
    void *obj = handle_ptr(state, 1);
    void *field = handle_ptr(state, 2);
    int type;
    ensure_initialized();
    if (!field) {
        lua_pushnil(state);
        return 1;
    }
    type = handle_field_int(state, 2, "type", 0);

    if (obj) {
        size_t offset = (size_t)handle_field_int(state, 2, "offset", 0);
        const void *data = (const char *)obj + offset;
        if (type == FP_T_VALUETYPE) {
            push_handle(state, "valueptr", (void *)data);
        } else {
            push_typed_value(state, type, data);
        }
        return 1;
    }

    /* Static field. */
    {
        unsigned char buffer[16];
        memset(buffer, 0, sizeof(buffer));
        if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_field_static_get_value) {
            g_unity.il2cpp_field_static_get_value(field, buffer);
        } else if (g_unity.backend == FP_UNITY_MONO &&
                   g_unity.mono_field_static_get_value && g_unity.mono_class_vtable) {
            void *klass;
            void *vtable;
            lua_getfield(state, 2, "class");
            klass = lua_touserdata(state, -1);
            lua_pop(state, 1);
            vtable = klass ? g_unity.mono_class_vtable(g_unity.domain, klass) : NULL;
            if (!vtable) {
                lua_pushnil(state);
                return 1;
            }
            g_unity.mono_field_static_get_value(vtable, field, buffer);
        } else {
            lua_pushnil(state);
            return 1;
        }
        push_typed_value(state, type, buffer);
        return 1;
    }
}

static void write_typed_value(lua_State *state, int value_index, int type, void *data) {
    switch (type) {
        case FP_T_BOOLEAN:
            *(uint8_t *)data = (uint8_t)lua_toboolean(state, value_index);
            break;
        case FP_T_I1:
            *(int8_t *)data = (int8_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_U1:
            *(uint8_t *)data = (uint8_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_CHAR:
        case FP_T_U2:
            *(uint16_t *)data = (uint16_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_I2:
            *(int16_t *)data = (int16_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_I4:
            *(int32_t *)data = (int32_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_U4:
            *(uint32_t *)data = (uint32_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_I8:
            *(int64_t *)data = (int64_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_U8:
            *(uint64_t *)data = (uint64_t)luaL_checkinteger(state, value_index);
            break;
        case FP_T_R4:
            *(float *)data = (float)luaL_checknumber(state, value_index);
            break;
        case FP_T_R8:
            *(double *)data = (double)luaL_checknumber(state, value_index);
            break;
        case FP_T_STRING:
            *(void **)data = lua_isstring(state, value_index)
                ? new_managed_string(lua_tostring(state, value_index))
                : handle_ptr(state, value_index);
            break;
        default:
            *(void **)data = handle_ptr(state, value_index);
            break;
    }
}

static int lua_unity_set_field(lua_State *state) {
    void *obj = handle_ptr(state, 1);
    void *field = handle_ptr(state, 2);
    int type;
    ensure_initialized();
    if (!field) {
        lua_pushboolean(state, 0);
        return 1;
    }
    type = handle_field_int(state, 2, "type", 0);
    if (type == FP_T_VALUETYPE) {
        lua_pushboolean(state, 0);
        return 1;
    }

    if (obj) {
        size_t offset = (size_t)handle_field_int(state, 2, "offset", 0);
        write_typed_value(state, 3, type, (char *)obj + offset);
        lua_pushboolean(state, 1);
        return 1;
    }

    {
        unsigned char buffer[16];
        memset(buffer, 0, sizeof(buffer));
        write_typed_value(state, 3, type, buffer);
        if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_field_static_set_value) {
            g_unity.il2cpp_field_static_set_value(field, buffer);
            lua_pushboolean(state, 1);
            return 1;
        }
        if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_field_static_set_value &&
            g_unity.mono_class_vtable) {
            void *klass;
            void *vtable;
            lua_getfield(state, 2, "class");
            klass = lua_touserdata(state, -1);
            lua_pop(state, 1);
            vtable = klass ? g_unity.mono_class_vtable(g_unity.domain, klass) : NULL;
            if (vtable) {
                g_unity.mono_field_static_set_value(vtable, field, buffer);
                lua_pushboolean(state, 1);
                return 1;
            }
        }
        lua_pushboolean(state, 0);
        return 1;
    }
}

/* ---- Method invocation ----------------------------------------------- */

static void *runtime_invoke(void *method, void *obj, void **params, void **exc) {
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_runtime_invoke) {
        return g_unity.il2cpp_runtime_invoke(method, obj, params, exc);
    }
    if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_runtime_invoke) {
        return g_unity.mono_runtime_invoke(method, obj, params, exc);
    }
    return NULL;
}

/*
 * invoke(method, obj|nil [, argsTable])
 *
 * Reference-type arguments (strings, handles) are passed by pointer;
 * value-type arguments are passed by address. Lua integers marshal as 32-bit
 * int, Lua numbers as 32-bit float, Lua booleans as a byte - the common Unity
 * cases. The managed return value is returned as an object handle (use the
 * unbox helpers), or nil.
 */
static int lua_unity_invoke(lua_State *state) {
    void *method = handle_ptr(state, 1);
    void *obj = handle_ptr(state, 2);
    void *params[FP_UNITY_MAX_ARGS];
    union {
        int32_t i;
        float f;
        uint8_t b;
    } storage[FP_UNITY_MAX_ARGS];
    void *strings[FP_UNITY_MAX_ARGS];
    int argc = 0;
    void *exc = NULL;
    void *result;

    ensure_initialized();
    if (!method) {
        lua_pushnil(state);
        return 1;
    }
    if (lua_istable(state, 3)) {
        int n = (int)lua_rawlen(state, 3);
        int i;
        if (n > FP_UNITY_MAX_ARGS) {
            n = FP_UNITY_MAX_ARGS;
        }
        for (i = 0; i < n; i++) {
            lua_geti(state, 3, i + 1);
            if (lua_type(state, -1) == LUA_TBOOLEAN) {
                storage[argc].b = (uint8_t)lua_toboolean(state, -1);
                params[argc] = &storage[argc].b;
            } else if (lua_isinteger(state, -1)) {
                storage[argc].i = (int32_t)lua_tointeger(state, -1);
                params[argc] = &storage[argc].i;
            } else if (lua_isnumber(state, -1)) {
                storage[argc].f = (float)lua_tonumber(state, -1);
                params[argc] = &storage[argc].f;
            } else if (lua_isstring(state, -1)) {
                strings[argc] = new_managed_string(lua_tostring(state, -1));
                params[argc] = strings[argc];
            } else if (lua_istable(state, -1)) {
                params[argc] = handle_ptr(state, -1);
            } else {
                params[argc] = NULL;
            }
            lua_pop(state, 1);
            argc++;
        }
    }
    result = runtime_invoke(method, obj, argc ? params : NULL, &exc);
    if (exc) {
        lua_pushnil(state);
        lua_pushstring(state, "managed exception");
        return 2;
    }
    push_handle(state, "object", result);
    return 1;
}

/* ---- Object helpers -------------------------------------------------- */

static int lua_unity_class_name(lua_State *state) {
    void *obj = handle_ptr(state, 1);
    void *klass = NULL;
    const char *name = NULL;
    ensure_initialized();
    if (!obj) {
        lua_pushnil(state);
        return 1;
    }
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_object_get_class) {
        klass = g_unity.il2cpp_object_get_class(obj);
        name = klass ? g_unity.il2cpp_class_get_name(klass) : NULL;
    } else if (g_unity.backend == FP_UNITY_MONO && g_unity.mono_object_get_class) {
        klass = g_unity.mono_object_get_class(obj);
        name = klass ? g_unity.mono_class_get_name(klass) : NULL;
    }
    if (name) {
        lua_pushstring(state, name);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

static int lua_unity_read_string(lua_State *state) {
    void *obj = handle_ptr(state, 1);
    ensure_initialized();
    return push_managed_string(state, obj);
}

static int lua_unity_new_string(lua_State *state) {
    const char *text = luaL_checkstring(state, 1);
    ensure_initialized();
    push_handle(state, "object", new_managed_string(text));
    return 1;
}

static int lua_unity_pointer(lua_State *state) {
    void *ptr = handle_ptr(state, 1);
    lua_pushinteger(state, (lua_Integer)(uintptr_t)ptr);
    return 1;
}

static int lua_unity_wrap(lua_State *state) {
    uintptr_t address = (uintptr_t)luaL_checkinteger(state, 1);
    push_handle(state, "object", (void *)address);
    return 1;
}

static int lua_unity_is_null(lua_State *state) {
    lua_pushboolean(state, handle_ptr(state, 1) == NULL);
    return 1;
}

/* Returns the address a handle refers to, skipping the object header for a
 * boxed object ("object" kind) so inline value-type data can be read. */
static const char *value_data(lua_State *state, int index) {
    void *ptr = handle_ptr(state, index);
    const char *base = (const char *)ptr;
    if (!base) {
        return NULL;
    }
    lua_getfield(state, index, "kind");
    if (lua_tostring(state, -1) && strcmp(lua_tostring(state, -1), "object") == 0) {
        base += 2 * sizeof(void *);
    }
    lua_pop(state, 1);
    return base;
}

static int lua_unity_read_float(lua_State *state) {
    const char *data = value_data(state, 1);
    int offset = (int)luaL_optinteger(state, 2, 0);
    if (!data) {
        lua_pushnil(state);
        return 1;
    }
    lua_pushnumber(state, (lua_Number)*(const float *)(data + offset * (int)sizeof(float)));
    return 1;
}

static int push_floats(lua_State *state, int index, int count) {
    const char *data = value_data(state, index);
    int i;
    if (!data) {
        lua_pushnil(state);
        return 1;
    }
    lua_createtable(state, 0, count);
    for (i = 0; i < count; i++) {
        static const char *keys[] = {"x", "y", "z", "w"};
        lua_pushnumber(state, (lua_Number)((const float *)data)[i]);
        lua_setfield(state, -2, keys[i]);
    }
    return 1;
}

static int lua_unity_read_vector3(lua_State *state) {
    ensure_initialized();
    return push_floats(state, 1, 3);
}

static int lua_unity_read_vector4(lua_State *state) {
    ensure_initialized();
    return push_floats(state, 1, 4);
}

/* ---- Transforms ------------------------------------------------------ */

/* Invokes a no-arg getter on obj and returns the boxed value-type result. */
static void *invoke_getter(const char *ns, const char *klass_name,
                           const char *method_name, void *obj) {
    void *klass = find_class(ns, klass_name);
    void *method = resolve_method(klass, method_name, 0);
    void *exc = NULL;
    if (!method) {
        return NULL;
    }
    return runtime_invoke(method, obj, NULL, &exc);
}

static void push_boxed_vec3(lua_State *state, void *boxed, const char *key) {
    if (!boxed) {
        return;
    }
    {
        const float *data = (const float *)((char *)boxed + 2 * sizeof(void *));
        lua_createtable(state, 0, 3);
        lua_pushnumber(state, (lua_Number)data[0]);
        lua_setfield(state, -2, "x");
        lua_pushnumber(state, (lua_Number)data[1]);
        lua_setfield(state, -2, "y");
        lua_pushnumber(state, (lua_Number)data[2]);
        lua_setfield(state, -2, "z");
        lua_setfield(state, -2, key);
    }
}

static void push_boxed_quat(lua_State *state, void *boxed, const char *key) {
    if (!boxed) {
        return;
    }
    {
        const float *data = (const float *)((char *)boxed + 2 * sizeof(void *));
        lua_createtable(state, 0, 4);
        lua_pushnumber(state, (lua_Number)data[0]);
        lua_setfield(state, -2, "x");
        lua_pushnumber(state, (lua_Number)data[1]);
        lua_setfield(state, -2, "y");
        lua_pushnumber(state, (lua_Number)data[2]);
        lua_setfield(state, -2, "z");
        lua_pushnumber(state, (lua_Number)data[3]);
        lua_setfield(state, -2, "w");
        lua_setfield(state, -2, key);
    }
}

/*
 * transform(handle) - reads world position, rotation and lossy scale from a
 * GameObject or Transform handle by invoking UnityEngine.Transform getters.
 */
static int lua_unity_transform(lua_State *state) {
    void *obj = handle_ptr(state, 1);
    void *transform;
    ensure_initialized();
    if (!obj || g_unity.backend == FP_UNITY_NONE) {
        lua_pushnil(state);
        return 1;
    }
    /* A GameObject exposes get_transform; a Transform returns itself. */
    transform = invoke_getter("UnityEngine", "GameObject", "get_transform", obj);
    if (!transform) {
        transform = obj;
    }
    lua_createtable(state, 0, 3);
    push_boxed_vec3(state, invoke_getter("UnityEngine", "Transform", "get_position", transform),
                    "position");
    push_boxed_quat(state, invoke_getter("UnityEngine", "Transform", "get_rotation", transform),
                    "rotation");
    push_boxed_vec3(state, invoke_getter("UnityEngine", "Transform", "get_lossyScale", transform),
                    "scale");
    return 1;
}

/* ---- Scene / player discovery ---------------------------------------- */

static uint32_t array_length(void *array) {
    if (!array) {
        return 0;
    }
    if (g_unity.backend == FP_UNITY_IL2CPP && g_unity.il2cpp_array_length) {
        return g_unity.il2cpp_array_length(array);
    }
    /* max_length sits three pointers into both Il2CppArray and MonoArray. */
    return (uint32_t)*(uintptr_t *)((char *)array + 3 * sizeof(void *));
}

static void push_object_array(lua_State *state, void *array) {
    uint32_t length = array_length(array);
    void **elements;
    uint32_t i;

    lua_newtable(state);
    if (!array || length == 0) {
        return;
    }
    if (length > FP_UNITY_MAX_ARRAY) {
        length = FP_UNITY_MAX_ARRAY;
    }
    /* Reference elements begin four pointers into the array object. */
    elements = (void **)((char *)array + 4 * sizeof(void *));
    for (i = 0; i < length; i++) {
        push_handle(state, "object", elements[i]);
        lua_seti(state, -2, (lua_Integer)i + 1);
    }
}

/*
 * players([tag]) - returns handles to every GameObject carrying a tag (default
 * "Player") via UnityEngine.GameObject.FindGameObjectsWithTag.
 */
static int lua_unity_players(lua_State *state) {
    const char *tag = luaL_optstring(state, 1, "Player");
    void *klass;
    void *method;
    void *tag_string;
    void *params[1];
    void *exc = NULL;
    void *array;

    ensure_initialized();
    if (g_unity.backend == FP_UNITY_NONE) {
        lua_newtable(state);
        return 1;
    }
    klass = find_class("UnityEngine", "GameObject");
    method = resolve_method(klass, "FindGameObjectsWithTag", 1);
    tag_string = new_managed_string(tag);
    if (!method || !tag_string) {
        lua_newtable(state);
        return 1;
    }
    params[0] = tag_string;
    array = runtime_invoke(method, NULL, params, &exc);
    if (exc) {
        lua_newtable(state);
        return 1;
    }
    push_object_array(state, array);
    return 1;
}

/*
 * find(name) - UnityEngine.GameObject.Find(string), returning a handle or nil.
 */
static int lua_unity_find(lua_State *state) {
    const char *name = luaL_checkstring(state, 1);
    void *klass;
    void *method;
    void *name_string;
    void *params[1];
    void *exc = NULL;

    ensure_initialized();
    klass = find_class("UnityEngine", "GameObject");
    method = resolve_method(klass, "Find", 1);
    name_string = new_managed_string(name);
    if (!method || !name_string) {
        lua_pushnil(state);
        return 1;
    }
    params[0] = name_string;
    push_handle(state, "object", runtime_invoke(method, NULL, params, &exc));
    return 1;
}

/* ---- Camera / projection --------------------------------------------- */

static int lua_unity_main_camera(lua_State *state) {
    ensure_initialized();
    push_handle(state, "object",
                invoke_static_string_getter("UnityEngine", "Camera", "get_main"));
    return 1;
}

/*
 * worldToScreen(camera, x, y, z) - invokes Camera.WorldToScreenPoint with the
 * world point and returns screenX, screenY, visible. visible is true when the
 * point is in front of the camera (returned z > 0).
 */
static int lua_unity_world_to_screen(lua_State *state) {
    void *camera = handle_ptr(state, 1);
    float point[3];
    void *klass;
    void *method;
    void *params[1];
    void *exc = NULL;
    void *result;
    const float *screen;

    ensure_initialized();
    if (!camera || g_unity.backend == FP_UNITY_NONE) {
        lua_pushnil(state);
        return 1;
    }
    point[0] = (float)luaL_checknumber(state, 2);
    point[1] = (float)luaL_checknumber(state, 3);
    point[2] = (float)luaL_checknumber(state, 4);
    klass = find_class("UnityEngine", "Camera");
    method = resolve_method(klass, "WorldToScreenPoint", 1);
    if (!method) {
        lua_pushnil(state);
        return 1;
    }
    params[0] = point;
    result = runtime_invoke(method, camera, params, &exc);
    if (!result || exc) {
        lua_pushnil(state);
        return 1;
    }
    screen = (const float *)((char *)result + 2 * sizeof(void *));
    lua_pushnumber(state, (lua_Number)screen[0]);
    lua_pushnumber(state, (lua_Number)screen[1]);
    lua_pushboolean(state, screen[2] > 0.0f);
    return 3;
}

/* ---- Unit conversions ------------------------------------------------ */

static int lua_unity_units_to_meters(lua_State *state) {
    double units = luaL_checknumber(state, 1);
    double scale = luaL_optnumber(state, 2, 1.0);
    lua_pushnumber(state, (lua_Number)(units * scale));
    return 1;
}

static int lua_unity_meters_to_units(lua_State *state) {
    double meters = luaL_checknumber(state, 1);
    double scale = luaL_optnumber(state, 2, 1.0);
    lua_pushnumber(state, (lua_Number)(scale == 0.0 ? 0.0 : meters / scale));
    return 1;
}

static int lua_unity_convert(lua_State *state) {
    double value = luaL_checknumber(state, 1);
    double from_scale = luaL_checknumber(state, 2);
    double to_scale = luaL_checknumber(state, 3);
    lua_pushnumber(state, (lua_Number)(to_scale == 0.0 ? 0.0 : value * from_scale / to_scale));
    return 1;
}

int fp_open_unity3d_module(lua_State *state) {
    static const luaL_Reg functions[] = {
        {"available", lua_unity_available},
        {"backend", lua_unity_backend},
        {"unityVersion", lua_unity_version},
        {"info", lua_unity_info},
        {"findClass", lua_unity_find_class},
        {"method", lua_unity_method},
        {"field", lua_unity_field},
        {"getField", lua_unity_get_field},
        {"setField", lua_unity_set_field},
        {"invoke", lua_unity_invoke},
        {"className", lua_unity_class_name},
        {"readString", lua_unity_read_string},
        {"newString", lua_unity_new_string},
        {"pointer", lua_unity_pointer},
        {"wrap", lua_unity_wrap},
        {"isNull", lua_unity_is_null},
        {"readFloat", lua_unity_read_float},
        {"readVector3", lua_unity_read_vector3},
        {"readVector4", lua_unity_read_vector4},
        {"transform", lua_unity_transform},
        {"players", lua_unity_players},
        {"find", lua_unity_find},
        {"mainCamera", lua_unity_main_camera},
        {"worldToScreen", lua_unity_world_to_screen},
        {"unitsToMeters", lua_unity_units_to_meters},
        {"metersToUnits", lua_unity_meters_to_units},
        {"convert", lua_unity_convert},
        {NULL, NULL}
    };

    luaL_newlib(state, functions);
    return 1;
}
