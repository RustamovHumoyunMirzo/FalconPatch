#include "fp_internal.h"

#include <lauxlib.h>
#include <stdlib.h>
#include <sys/system_properties.h>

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

static int lua_package_name(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring result;

    if (!env || !g_fp_runtime.context) {
        lua_pushnil(state);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "packageName",
                                   "(Landroid/content/Context;)Ljava/lang/String;")
        : NULL;
    result = method
        ? (jstring)(*env)->CallStaticObjectMethod(env, bridge, method, g_fp_runtime.context)
        : NULL;
    if ((*env)->ExceptionCheck(env)) {
        clear_exception(env);
        result = NULL;
    }
    push_java_string(state, env, result);
    if (result) {
        (*env)->DeleteLocalRef(env, result);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return 1;
}

static int lua_current_activity(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring result;

    if (!env) {
        lua_pushnil(state);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "currentActivityName",
                                   "()Ljava/lang/String;")
        : NULL;
    result = method ? (jstring)(*env)->CallStaticObjectMethod(env, bridge, method) : NULL;
    if ((*env)->ExceptionCheck(env)) {
        clear_exception(env);
        result = NULL;
    }
    push_java_string(state, env, result);
    if (result) {
        (*env)->DeleteLocalRef(env, result);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return 1;
}

static int lua_foreground(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jboolean result = JNI_FALSE;

    if (!env) {
        lua_pushboolean(state, 0);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge ? (*env)->GetStaticMethodID(env, bridge, "isForeground", "()Z") : NULL;
    if (method) {
        result = (*env)->CallStaticBooleanMethod(env, bridge, method);
    }
    if ((*env)->ExceptionCheck(env)) {
        clear_exception(env);
        result = JNI_FALSE;
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    lua_pushboolean(state, result == JNI_TRUE);
    return 1;
}

static int lua_sdk_int(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass version_class;
    jfieldID field;

    if (!env) {
        lua_pushnil(state);
        return 1;
    }
    version_class = (*env)->FindClass(env, "android/os/Build$VERSION");
    field = version_class
        ? (*env)->GetStaticFieldID(env, version_class, "SDK_INT", "I")
        : NULL;
    if (!field) {
        clear_exception(env);
        lua_pushnil(state);
    } else {
        lua_pushinteger(state, (*env)->GetStaticIntField(env, version_class, field));
    }
    if (version_class) {
        (*env)->DeleteLocalRef(env, version_class);
    }
    return 1;
}

static int lua_info(lua_State *state) {
    lua_newtable(state);
    lua_package_name(state);
    lua_setfield(state, -2, "package_name");
    lua_sdk_int(state);
    lua_setfield(state, -2, "sdk_int");
    lua_current_activity(state);
    lua_setfield(state, -2, "current_activity");
    lua_foreground(state);
    lua_setfield(state, -2, "foreground");
    return 1;
}

/* ---- Shared JNI helpers ---------------------------------------------- */

static jstring make_string(JNIEnv *env, const char *value) {
    return (*env)->NewStringUTF(env, value ? value : "");
}

static int table_id(lua_State *state, int index, const char *kind) {
    int id;
    luaL_checktype(state, index, LUA_TTABLE);
    lua_getfield(state, index, "id");
    id = (int)luaL_checkinteger(state, -1);
    lua_pop(state, 1);
    if (id <= 0) {
        luaL_error(state, "invalid %s handle", kind);
    }
    return id;
}

static void set_method(lua_State *state, const char *name, lua_CFunction fn) {
    lua_pushcfunction(state, fn);
    lua_setfield(state, -2, name);
}

static int call_bridge_bool_void(const char *name) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jboolean ok = JNI_FALSE;
    if (!env) {
        return 0;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge ? (*env)->GetStaticMethodID(env, bridge, name, "()Z") : NULL;
    if (method) {
        ok = (*env)->CallStaticBooleanMethod(env, bridge, method);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        ok = JNI_FALSE;
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return ok == JNI_TRUE;
}

static int call_bridge_bool_i(const char *name, int id) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jboolean ok = JNI_FALSE;
    if (!env) {
        return 0;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge ? (*env)->GetStaticMethodID(env, bridge, name, "(I)Z") : NULL;
    if (method) {
        ok = (*env)->CallStaticBooleanMethod(env, bridge, method, id);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        ok = JNI_FALSE;
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return ok == JNI_TRUE;
}

static int call_bridge_bool_i_str(const char *name, int id, const char *value) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring java_value;
    jboolean ok = JNI_FALSE;
    if (!env) {
        return 0;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, name, "(ILjava/lang/String;)Z")
        : NULL;
    java_value = method ? make_string(env, value) : NULL;
    if (method && java_value) {
        ok = (*env)->CallStaticBooleanMethod(env, bridge, method, id, java_value);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        ok = JNI_FALSE;
    }
    if (java_value) {
        (*env)->DeleteLocalRef(env, java_value);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return ok == JNI_TRUE;
}

/* ---- Native SDK level, activities, lifecycle control ----------------- */

static int lua_ndk_int(lua_State *state) {
    char value[PROP_VALUE_MAX];
    int length = __system_property_get("ro.build.version.sdk", value);
    if (length > 0) {
        lua_pushinteger(state, atoi(value));
    } else {
#ifdef __ANDROID_API__
        lua_pushinteger(state, __ANDROID_API__);
#else
        lua_pushnil(state);
#endif
    }
    return 1;
}

static int lua_activity_list(lua_State *state) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jobjectArray activities = NULL;

    lua_newtable(state);
    if (!env || !g_fp_runtime.context) {
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "activityList",
                                   "(Landroid/content/Context;)[Ljava/lang/String;")
        : NULL;
    if (method) {
        activities = (jobjectArray)(*env)->CallStaticObjectMethod(
            env, bridge, method, g_fp_runtime.context);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        activities = NULL;
    }
    if (activities) {
        jsize count = (*env)->GetArrayLength(env, activities);
        jsize i;
        for (i = 0; i < count; i++) {
            jstring name = (jstring)(*env)->GetObjectArrayElement(env, activities, i);
            push_java_string(state, env, name);
            lua_seti(state, -2, (lua_Integer)i + 1);
            if (name) {
                (*env)->DeleteLocalRef(env, name);
            }
        }
        (*env)->DeleteLocalRef(env, activities);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return 1;
}

static int lua_finish_activity(lua_State *state) {
    lua_pushboolean(state, call_bridge_bool_void("finishCurrentActivity"));
    return 1;
}

static int lua_finish_affinity(lua_State *state) {
    lua_pushboolean(state, call_bridge_bool_void("finishAffinity"));
    return 1;
}

/* ---- Window element handles ------------------------------------------ */

static int el_set_value(int id, const char *method_name, const char *signature,
                        const char *key, int kind, const char *str_value,
                        int int_value, double float_value) {
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring java_key;
    jstring java_str = NULL;
    jboolean ok = JNI_FALSE;

    if (!env) {
        return 0;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge ? (*env)->GetStaticMethodID(env, bridge, method_name, signature) : NULL;
    java_key = method ? make_string(env, key) : NULL;
    if (method && java_key) {
        switch (kind) {
            case 0: /* string */
                java_str = make_string(env, str_value);
                ok = (*env)->CallStaticBooleanMethod(env, bridge, method, id, java_key, java_str);
                break;
            case 1: /* boolean */
                ok = (*env)->CallStaticBooleanMethod(env, bridge, method, id, java_key,
                                                     int_value ? JNI_TRUE : JNI_FALSE);
                break;
            case 2: /* int */
                ok = (*env)->CallStaticBooleanMethod(env, bridge, method, id, java_key,
                                                     (jint)int_value);
                break;
            case 3: /* float */
                ok = (*env)->CallStaticBooleanMethod(env, bridge, method, id, java_key,
                                                     (jfloat)float_value);
                break;
            default:
                break;
        }
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        ok = JNI_FALSE;
    }
    if (java_str) {
        (*env)->DeleteLocalRef(env, java_str);
    }
    if (java_key) {
        (*env)->DeleteLocalRef(env, java_key);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    return ok == JNI_TRUE;
}

static int el_set_string(int id, const char *key, const char *value) {
    return el_set_value(id, "setElementString",
                        "(ILjava/lang/String;Ljava/lang/String;)Z", key, 0, value, 0, 0.0);
}

static int el_set_bool(int id, const char *key, int value) {
    return el_set_value(id, "setElementBoolean", "(ILjava/lang/String;Z)Z",
                        key, 1, NULL, value, 0.0);
}

static int el_set_int(int id, const char *key, int value) {
    return el_set_value(id, "setElementInt", "(ILjava/lang/String;I)Z",
                        key, 2, NULL, value, 0.0);
}

static int el_set_float(int id, const char *key, double value) {
    return el_set_value(id, "setElementFloat", "(ILjava/lang/String;F)Z",
                        key, 3, NULL, 0, value);
}

static int el_set_event(int id, const char *kind, const char *name) {
    return el_set_value(id, "setElementEvent",
                        "(ILjava/lang/String;Ljava/lang/String;)Z", kind, 0, name, 0, 0.0);
}

static int lua_el_set(lua_State *state) {
    int id = table_id(state, 1, "element");
    const char *key = luaL_checkstring(state, 2);
    int ok;
    if (lua_isboolean(state, 3)) {
        ok = el_set_bool(id, key, lua_toboolean(state, 3));
    } else if (lua_isinteger(state, 3)) {
        ok = el_set_int(id, key, (int)lua_tointeger(state, 3));
    } else if (lua_isnumber(state, 3)) {
        ok = el_set_float(id, key, (double)lua_tonumber(state, 3));
    } else {
        ok = el_set_string(id, key, luaL_checkstring(state, 3));
    }
    lua_pushboolean(state, ok);
    return 1;
}

static int lua_el_text(lua_State *state) {
    int id = table_id(state, 1, "element");
    lua_pushboolean(state, el_set_string(id, "text", luaL_checkstring(state, 2)));
    return 1;
}

static int lua_el_checked(lua_State *state) {
    int id = table_id(state, 1, "element");
    lua_pushboolean(state, el_set_bool(id, "checked", lua_toboolean(state, 2)));
    return 1;
}

static int lua_el_on_click(lua_State *state) {
    int id = table_id(state, 1, "element");
    lua_pushboolean(state, el_set_event(id, "click", luaL_optstring(state, 2, "")));
    return 1;
}

static void push_element_handle(lua_State *state, int id) {
    lua_createtable(state, 0, 6);
    lua_pushinteger(state, id);
    lua_setfield(state, -2, "id");
    set_method(state, "set", lua_el_set);
    set_method(state, "text", lua_el_text);
    set_method(state, "setText", lua_el_text);
    set_method(state, "checked", lua_el_checked);
    set_method(state, "setChecked", lua_el_checked);
    set_method(state, "onClick", lua_el_on_click);
}

static int window_add_element(lua_State *state, const char *type) {
    int id = table_id(state, 1, "window");
    const char *text = luaL_optstring(state, 2, "");
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring java_type;
    jstring java_text;
    jint element_id = 0;

    if (!env) {
        lua_pushnil(state);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "addElement",
                                   "(ILjava/lang/String;Ljava/lang/String;)I")
        : NULL;
    java_type = method ? make_string(env, type) : NULL;
    java_text = method ? make_string(env, text) : NULL;
    if (method && java_type && java_text) {
        element_id = (*env)->CallStaticIntMethod(env, bridge, method, id, java_type, java_text);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        element_id = 0;
    }
    if (java_type) {
        (*env)->DeleteLocalRef(env, java_type);
    }
    if (java_text) {
        (*env)->DeleteLocalRef(env, java_text);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    if (element_id <= 0) {
        lua_pushnil(state);
    } else {
        push_element_handle(state, (int)element_id);
    }
    return 1;
}

static int lua_win_add_button(lua_State *state) { return window_add_element(state, "button"); }
static int lua_win_add_text(lua_State *state) { return window_add_element(state, "text"); }
static int lua_win_add_switch(lua_State *state) { return window_add_element(state, "switch"); }
static int lua_win_add_checkbox(lua_State *state) { return window_add_element(state, "checkbox"); }
static int lua_win_add_list(lua_State *state) { return window_add_element(state, "list"); }

static int lua_win_show(lua_State *state) {
    lua_pushboolean(state, call_bridge_bool_i("showWindow", table_id(state, 1, "window")));
    return 1;
}

static int lua_win_hide(lua_State *state) {
    lua_pushboolean(state, call_bridge_bool_i("hideWindow", table_id(state, 1, "window")));
    return 1;
}

static int lua_win_close(lua_State *state) {
    lua_pushboolean(state, call_bridge_bool_i("removeOverlayById", table_id(state, 1, "window")));
    return 1;
}

static int lua_win_title(lua_State *state) {
    int id = table_id(state, 1, "window");
    lua_pushboolean(state, call_bridge_bool_i_str("setWindowTitle", id,
                                                  luaL_checkstring(state, 2)));
    return 1;
}

static int lua_win_activity(lua_State *state) {
    (void)table_id(state, 1, "window");
    return lua_current_activity(state);
}

static void push_window(lua_State *state, int id) {
    lua_createtable(state, 0, 13);
    lua_pushinteger(state, id);
    lua_setfield(state, -2, "id");
    set_method(state, "addButton", lua_win_add_button);
    set_method(state, "addText", lua_win_add_text);
    set_method(state, "addSwitch", lua_win_add_switch);
    set_method(state, "addToggle", lua_win_add_switch);
    set_method(state, "addCheckbox", lua_win_add_checkbox);
    set_method(state, "addList", lua_win_add_list);
    set_method(state, "show", lua_win_show);
    set_method(state, "hide", lua_win_hide);
    set_method(state, "close", lua_win_close);
    set_method(state, "remove", lua_win_close);
    set_method(state, "title", lua_win_title);
    set_method(state, "setTitle", lua_win_title);
    set_method(state, "activity", lua_win_activity);
}

static int lua_create_window(lua_State *state) {
    const char *title = luaL_optstring(state, 1, "");
    JNIEnv *env = fp_get_env();
    jclass bridge;
    jmethodID method;
    jstring java_title;
    jint id = 0;

    if (!env) {
        lua_pushnil(state);
        return 1;
    }
    bridge = fp_runtime_bridge_class(env);
    method = bridge
        ? (*env)->GetStaticMethodID(env, bridge, "createWindow", "(Ljava/lang/String;)I")
        : NULL;
    java_title = method ? make_string(env, title) : NULL;
    if (method && java_title) {
        id = (*env)->CallStaticIntMethod(env, bridge, method, java_title);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        id = 0;
    }
    if (java_title) {
        (*env)->DeleteLocalRef(env, java_title);
    }
    if (bridge) {
        (*env)->DeleteLocalRef(env, bridge);
    }
    if (id <= 0) {
        lua_pushnil(state);
    } else {
        push_window(state, (int)id);
    }
    return 1;
}

int fp_open_app_module(lua_State *state) {
    static const luaL_Reg functions[] = {
        {"package_name", lua_package_name},
        {"packageName", lua_package_name},
        {"sdk_int", lua_sdk_int},
        {"sdkInt", lua_sdk_int},
        {"current_activity", lua_current_activity},
        {"currentActivity", lua_current_activity},
        {"foreground", lua_foreground},
        {"isForeground", lua_foreground},
        {"info", lua_info},
        {"ndk_int", lua_ndk_int},
        {"ndkInt", lua_ndk_int},
        {"activity_list", lua_activity_list},
        {"activityList", lua_activity_list},
        {"activities", lua_activity_list},
        {"finishActivity", lua_finish_activity},
        {"finish", lua_finish_activity},
        {"finishAffinity", lua_finish_affinity},
        {"createWindow", lua_create_window},
        {"window", lua_create_window},
        {NULL, NULL}
    };
    luaL_newlib(state, functions);
    return 1;
}
