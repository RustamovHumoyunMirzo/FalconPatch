#include "fp_internal.h"

#include <lauxlib.h>
#include <string.h>

#define FP_EVENTS_HANDLERS "fp.events.handlers"

static void clear_exception(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
    }
}

static int push_java_string(lua_State *state, JNIEnv *env, jstring value) {
    const char *text;

    if (!value) {
        lua_pushnil(state);
        return 1;
    }
    text = (*env)->GetStringUTFChars(env, value, NULL);
    if (!text) {
        clear_exception(env);
        lua_pushnil(state);
        return 1;
    }
    lua_pushstring(state, text);
    (*env)->ReleaseStringUTFChars(env, value, text);
    return 1;
}

static int lua_poll(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring event;

    if (!env) {
        lua_pushnil(state);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "pollEvent", "()Ljava/lang/String;")
        : NULL;
    event = method ? (jstring)(*env)->CallStaticObjectMethod(env, bridge, method) : NULL;
    if ((*env)->ExceptionCheck(env)) {
        clear_exception(env);
        event = NULL;
    }
    push_java_string(state, env, event);
    if (event) {
        (*env)->DeleteLocalRef(env, event);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return 1;
}

static int lua_drain(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    int index = 1;

    lua_newtable(state);
    if (!env) {
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "pollEvent", "()Ljava/lang/String;")
        : NULL;
    while (method) {
        jstring event = (jstring)(*env)->CallStaticObjectMethod(env, bridge, method);
        if ((*env)->ExceptionCheck(env) || !event) {
            clear_exception(env);
            break;
        }
        push_java_string(state, env, event);
        lua_seti(state, -2, index++);
        (*env)->DeleteLocalRef(env, event);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return 1;
}

static int lua_emit(lua_State *state) {
    const char *event = luaL_checkstring(state, 1);
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring java_event;

    if (!env) {
        lua_pushboolean(state, 0);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "emitEvent", "(Ljava/lang/String;)V")
        : NULL;
    java_event = method ? (*env)->NewStringUTF(env, event) : NULL;
    if (method && java_event) {
        (*env)->CallStaticVoidMethod(env, bridge, method, java_event);
    }
    if ((*env)->ExceptionCheck(env)) {
        clear_exception(env);
        lua_pushboolean(state, 0);
    } else {
        lua_pushboolean(state, method && java_event);
    }
    if (java_event) {
        (*env)->DeleteLocalRef(env, java_event);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return 1;
}

static int element_id(lua_State *state, int index) {
    int id;
    luaL_checktype(state, index, LUA_TTABLE);
    lua_getfield(state, index, "id");
    id = (int)luaL_checkinteger(state, -1);
    lua_pop(state, 1);
    return id;
}

static int register_element_event(lua_State *state, const char *kind) {
    int id = element_id(state, 1);
    const char *event_name = luaL_optstring(state, 2, "");
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring java_kind;
    jstring java_event;
    jboolean ok = JNI_FALSE;

    if (!env || id <= 0) {
        lua_pushboolean(state, 0);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "setElementEvent",
                                   "(ILjava/lang/String;Ljava/lang/String;)Z")
        : NULL;
    java_kind = method ? (*env)->NewStringUTF(env, kind) : NULL;
    java_event = method ? (*env)->NewStringUTF(env, event_name) : NULL;
    if (method && java_kind && java_event) {
        ok = (*env)->CallStaticBooleanMethod(env, bridge, method,
                                             id, java_kind, java_event);
    }
    if ((*env)->ExceptionCheck(env)) {
        clear_exception(env);
        ok = JNI_FALSE;
    }
    if (java_kind) {
        (*env)->DeleteLocalRef(env, java_kind);
    }
    if (java_event) {
        (*env)->DeleteLocalRef(env, java_event);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    lua_pushboolean(state, ok == JNI_TRUE);
    return 1;
}

/* ---- Lifecycle / named event handlers -------------------------------- */

/* Append a handler function (at fn_index) to the list for `name`, stored in a
 * registry table so handlers persist across events.pump() calls. */
static void events_register(lua_State *state, const char *name, int fn_index) {
    lua_Integer count;

    lua_getfield(state, LUA_REGISTRYINDEX, FP_EVENTS_HANDLERS);
    if (!lua_istable(state, -1)) {
        lua_pop(state, 1);
        lua_newtable(state);
        lua_pushvalue(state, -1);
        lua_setfield(state, LUA_REGISTRYINDEX, FP_EVENTS_HANDLERS);
    }
    /* handlers table at -1 */
    lua_getfield(state, -1, name);
    if (!lua_istable(state, -1)) {
        lua_pop(state, 1);
        lua_newtable(state);
        lua_pushvalue(state, -1);
        lua_setfield(state, -3, name);
    }
    /* list at -1, handlers at -2 */
    count = luaL_len(state, -1);
    lua_pushvalue(state, fn_index);
    lua_seti(state, -2, count + 1);
    lua_pop(state, 2);
}

/* Split an event string "base:payload" and invoke each handler registered for
 * `base`, passing the payload (or nil) as the single argument. */
static void dispatch_event(lua_State *state, const char *event) {
    const char *colon = strchr(event, ':');
    lua_Integer count;
    lua_Integer i;

    if (colon) {
        lua_pushlstring(state, event, (size_t)(colon - event));
    } else {
        lua_pushstring(state, event);
    }
    /* base name at -1 */
    lua_getfield(state, LUA_REGISTRYINDEX, FP_EVENTS_HANDLERS);
    if (!lua_istable(state, -1)) {
        lua_pop(state, 2);
        return;
    }
    lua_pushvalue(state, -2);
    lua_gettable(state, -2);
    /* list (or nil) at -1, handlers at -2, base at -3 */
    if (lua_istable(state, -1)) {
        count = luaL_len(state, -1);
        for (i = 1; i <= count; i++) {
            lua_geti(state, -1, i);
            if (lua_isfunction(state, -1)) {
                if (colon) {
                    lua_pushstring(state, colon + 1);
                } else {
                    lua_pushnil(state);
                }
                if (lua_pcall(state, 1, 0, 0) != LUA_OK) {
                    lua_pop(state, 1); /* discard error */
                }
            } else {
                lua_pop(state, 1);
            }
        }
    }
    lua_pop(state, 3); /* list/nil, handlers, base */
}

static int lua_on(lua_State *state) {
    const char *name = luaL_checkstring(state, 1);
    luaL_checktype(state, 2, LUA_TFUNCTION);
    events_register(state, name, 2);
    lua_pushboolean(state, 1);
    return 1;
}

static int lua_pump(lua_State *state) {
    lua_Integer max = luaL_optinteger(state, 1, 256);
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    lua_Integer processed = 0;

    if (!env) {
        lua_pushinteger(state, 0);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "pollEvent", "()Ljava/lang/String;")
        : NULL;
    while (method && processed < max) {
        jstring event = (jstring)(*env)->CallStaticObjectMethod(env, bridge, method);
        const char *text;
        if ((*env)->ExceptionCheck(env) || !event) {
            clear_exception(env);
            break;
        }
        text = (*env)->GetStringUTFChars(env, event, NULL);
        if (text) {
            dispatch_event(state, text);
            (*env)->ReleaseStringUTFChars(env, event, text);
        } else {
            clear_exception(env);
        }
        (*env)->DeleteLocalRef(env, event);
        processed++;
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    lua_pushinteger(state, processed);
    return 1;
}

#define FP_LIFECYCLE(fn_name, event_name)                 \
    static int fn_name(lua_State *state) {                \
        luaL_checktype(state, 1, LUA_TFUNCTION);          \
        events_register(state, event_name, 1);            \
        lua_pushboolean(state, 1);                        \
        return 1;                                         \
    }

FP_LIFECYCLE(lua_on_create, "onCreate")
FP_LIFECYCLE(lua_on_start, "onStart")
FP_LIFECYCLE(lua_on_resume, "onResume")
FP_LIFECYCLE(lua_on_pause, "onPause")
FP_LIFECYCLE(lua_on_stop, "onStop")
FP_LIFECYCLE(lua_on_destroy, "onDestroy")
FP_LIFECYCLE(lua_on_save_instance_state, "onSaveInstanceState")
FP_LIFECYCLE(lua_on_low_memory, "onLowMemory")
FP_LIFECYCLE(lua_on_trim_memory, "onTrimMemory")
FP_LIFECYCLE(lua_on_config_changed, "onConfigurationChanged")

static int lua_on_click(lua_State *state) {
    return register_element_event(state, "click");
}

static int lua_on_down(lua_State *state) {
    return register_element_event(state, "down");
}

static int lua_on_up(lua_State *state) {
    return register_element_event(state, "up");
}

static int lua_on_drag(lua_State *state) {
    return register_element_event(state, "drag");
}

static int lua_on_hover(lua_State *state) {
    return register_element_event(state, "hover");
}

int fp_open_events_module(lua_State *state) {
    static const luaL_Reg functions[] = {
        {"poll", lua_poll},
        {"next", lua_poll},
        {"drain", lua_drain},
        {"all", lua_drain},
        {"emit", lua_emit},
        {"on", lua_on},
        {"pump", lua_pump},
        {"dispatch", lua_pump},
        {"onCreate", lua_on_create},
        {"onCreated", lua_on_create},
        {"onStart", lua_on_start},
        {"onStarted", lua_on_start},
        {"onResume", lua_on_resume},
        {"onResumed", lua_on_resume},
        {"onPause", lua_on_pause},
        {"onPaused", lua_on_pause},
        {"onStop", lua_on_stop},
        {"onStopped", lua_on_stop},
        {"onDestroy", lua_on_destroy},
        {"onDestroyed", lua_on_destroy},
        {"onSaveInstanceState", lua_on_save_instance_state},
        {"onLowMemory", lua_on_low_memory},
        {"onTrimMemory", lua_on_trim_memory},
        {"onConfigurationChanged", lua_on_config_changed},
        {"onClick", lua_on_click},
        {"onDown", lua_on_down},
        {"onTouch", lua_on_down},
        {"onUp", lua_on_up},
        {"onRelease", lua_on_up},
        {"onDrag", lua_on_drag},
        {"onMove", lua_on_drag},
        {"onHover", lua_on_hover},
        {NULL, NULL}
    };
    luaL_newlib(state, functions);
    return 1;
}
