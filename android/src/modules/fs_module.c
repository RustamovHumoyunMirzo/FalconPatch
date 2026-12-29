/*
 * FalconPatch "fs" Lua extension.
 *
 * In-process filesystem tools that operate on the Android device/emulator the
 * host app runs on - NOT the developer's build machine. Every call runs inside
 * the patched app process, so it sees exactly what that app can see under its
 * own uid: its private data directory, cache, code cache, and any external or
 * shared storage the app has been granted. Paths are plain POSIX paths on the
 * device. Standard helpers give the app's own directories without hardcoding
 * /data/data/<pkg>, which is not always correct (multi-user, /data/user/N).
 *
 * Reads/writes return a value or nil/false on failure instead of throwing, so
 * a missing file or a permission error never crashes the host.
 */
#include "fp_internal.h"

#include <dirent.h>
#include <errno.h>
#include <lauxlib.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FP_FS_MAX_READ (256u * 1024u * 1024u)
#define FP_FS_COPY_CHUNK (1u * 1024u * 1024u)
#define FP_FS_MAX_DEPTH 64

/* ---- App-scoped directories (via the Java bridge) -------------------- */

static int push_java_string(lua_State *state, JNIEnv *env, jstring value) {
    const char *text;
    if (!value) {
        lua_pushnil(state);
        return 1;
    }
    text = (*env)->GetStringUTFChars(env, value, NULL);
    if (!text) {
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        }
        lua_pushnil(state);
        return 1;
    }
    lua_pushstring(state, text);
    (*env)->ReleaseStringUTFChars(env, value, text);
    return 1;
}

/* Calls a RuntimeBridge static `name(Context) -> String` and pushes the result
 * (or nil). Used for getFilesDir/getCacheDir/... which only the framework can
 * resolve correctly for this app. */
static int bridge_context_dir(lua_State *state, const char *name) {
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
        ? (*env)->GetStaticMethodID(env, bridge, name,
                                   "(Landroid/content/Context;)Ljava/lang/String;")
        : NULL;
    result = method
        ? (jstring)(*env)->CallStaticObjectMethod(env, bridge, method, g_fp_runtime.context)
        : NULL;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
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

static int lua_fs_files_dir(lua_State *state) { return bridge_context_dir(state, "filesDir"); }
static int lua_fs_cache_dir(lua_State *state) { return bridge_context_dir(state, "cacheDir"); }
static int lua_fs_code_cache_dir(lua_State *state) { return bridge_context_dir(state, "codeCacheDir"); }
static int lua_fs_data_dir(lua_State *state) { return bridge_context_dir(state, "dataDir"); }
static int lua_fs_external_dir(lua_State *state) { return bridge_context_dir(state, "externalFilesDir"); }
static int lua_fs_external_cache_dir(lua_State *state) { return bridge_context_dir(state, "externalCacheDir"); }
static int lua_fs_package_code_path(lua_State *state) { return bridge_context_dir(state, "packageCodePath"); }
static int lua_fs_obb_dir(lua_State *state) { return bridge_context_dir(state, "obbDir"); }

static int lua_fs_cwd(lua_State *state) {
    char buffer[PATH_MAX];
    if (getcwd(buffer, sizeof(buffer))) {
        lua_pushstring(state, buffer);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

/* ---- Queries --------------------------------------------------------- */

static int stat_path(const char *path, struct stat *out) {
    return stat(path, out) == 0;
}

static int lua_fs_exists(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    struct stat st;
    lua_pushboolean(state, stat_path(path, &st));
    return 1;
}

static int lua_fs_is_file(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    struct stat st;
    lua_pushboolean(state, stat_path(path, &st) && S_ISREG(st.st_mode));
    return 1;
}

static int lua_fs_is_dir(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    struct stat st;
    lua_pushboolean(state, stat_path(path, &st) && S_ISDIR(st.st_mode));
    return 1;
}

static int lua_fs_size(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    struct stat st;
    if (stat_path(path, &st)) {
        lua_pushinteger(state, (lua_Integer)st.st_size);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

static int lua_fs_mtime(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    struct stat st;
    if (stat_path(path, &st)) {
        lua_pushinteger(state, (lua_Integer)st.st_mtime);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

static int lua_fs_stat(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    struct stat st;
    if (!stat_path(path, &st)) {
        lua_pushnil(state);
        return 1;
    }
    lua_createtable(state, 0, 8);
    lua_pushinteger(state, (lua_Integer)st.st_size);
    lua_setfield(state, -2, "size");
    lua_pushinteger(state, (lua_Integer)st.st_mtime);
    lua_setfield(state, -2, "mtime");
    lua_pushinteger(state, (lua_Integer)(st.st_mode & 0777));
    lua_setfield(state, -2, "mode");
    lua_pushboolean(state, S_ISDIR(st.st_mode));
    lua_setfield(state, -2, "isDir");
    lua_pushboolean(state, S_ISREG(st.st_mode));
    lua_setfield(state, -2, "isFile");
    lua_pushboolean(state, S_ISLNK(st.st_mode));
    lua_setfield(state, -2, "isLink");
    lua_pushboolean(state, access(path, R_OK) == 0);
    lua_setfield(state, -2, "readable");
    lua_pushboolean(state, access(path, W_OK) == 0);
    lua_setfield(state, -2, "writable");
    return 1;
}

/* ---- Listing --------------------------------------------------------- */

/* list(path [, want_full_paths]) -> array of names, or nil on failure. */
static int fs_list(lua_State *state, int full_paths) {
    const char *path = luaL_checkstring(state, 1);
    DIR *dir = opendir(path);
    struct dirent *entry;
    lua_Integer index = 0;
    size_t path_len = strlen(path);
    int needs_sep = path_len > 0 && path[path_len - 1] != '/';

    if (!dir) {
        lua_pushnil(state);
        return 1;
    }
    lua_newtable(state);
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (full_paths) {
            lua_pushfstring(state, "%s%s%s", path, needs_sep ? "/" : "", entry->d_name);
        } else {
            lua_pushstring(state, entry->d_name);
        }
        lua_seti(state, -2, ++index);
    }
    closedir(dir);
    return 1;
}

static int lua_fs_list(lua_State *state) { return fs_list(state, 0); }
static int lua_fs_list_paths(lua_State *state) { return fs_list(state, 1); }

/* ---- Reads ----------------------------------------------------------- */

static int lua_fs_read(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    FILE *file = fopen(path, "rb");
    long length;
    size_t got;
    unsigned char *buffer;

    if (!file) {
        lua_pushnil(state);
        return 1;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        lua_pushnil(state);
        return 1;
    }
    length = ftell(file);
    if (length < 0 || (unsigned long)length > FP_FS_MAX_READ) {
        fclose(file);
        lua_pushnil(state);
        return 1;
    }
    rewind(file);
    if (length == 0) {
        fclose(file);
        lua_pushlstring(state, "", 0);
        return 1;
    }
    buffer = (unsigned char *)malloc((size_t)length);
    if (!buffer) {
        fclose(file);
        lua_pushnil(state);
        return 1;
    }
    got = fread(buffer, 1, (size_t)length, file);
    fclose(file);
    lua_pushlstring(state, (const char *)buffer, got);
    free(buffer);
    return 1;
}

/* lines(path) -> array of lines (trailing newlines removed), or nil. */
static int lua_fs_lines(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    FILE *file = fopen(path, "rb");
    luaL_Buffer line;
    lua_Integer index = 0;
    int c;
    int pending = 0;

    if (!file) {
        lua_pushnil(state);
        return 1;
    }
    lua_newtable(state);
    luaL_buffinit(state, &line);
    while ((c = fgetc(file)) != EOF) {
        pending = 1;
        if (c == '\n') {
            luaL_pushresult(&line);
            lua_seti(state, -2, ++index);
            luaL_buffinit(state, &line);
            pending = 0;
        } else if (c != '\r') {
            luaL_addchar(&line, (char)c);
        }
    }
    if (pending) {
        luaL_pushresult(&line);
        lua_seti(state, -2, ++index);
    } else {
        luaL_pushresult(&line);
        lua_pop(state, 1);
    }
    fclose(file);
    return 1;
}

/* ---- Writes ---------------------------------------------------------- */

static int fs_write(lua_State *state, const char *mode) {
    const char *path = luaL_checkstring(state, 1);
    size_t length;
    const char *data = luaL_checklstring(state, 2, &length);
    FILE *file = fopen(path, mode);
    size_t put;

    if (!file) {
        lua_pushboolean(state, 0);
        return 1;
    }
    put = length == 0 ? 0 : fwrite(data, 1, length, file);
    if (fclose(file) != 0) {
        lua_pushboolean(state, 0);
        return 1;
    }
    lua_pushboolean(state, put == length);
    return 1;
}

static int lua_fs_write(lua_State *state) { return fs_write(state, "wb"); }
static int lua_fs_append(lua_State *state) { return fs_write(state, "ab"); }

/* ---- Directory + file management ------------------------------------- */

static int lua_fs_mkdir(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    lua_pushboolean(state, mkdir(path, 0755) == 0 || errno == EEXIST);
    return 1;
}

/* mkdirs: create every missing parent directory. */
static int lua_fs_mkdirs(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    char buffer[PATH_MAX];
    size_t len = strlen(path);
    size_t i;

    if (len == 0 || len >= sizeof(buffer)) {
        lua_pushboolean(state, 0);
        return 1;
    }
    memcpy(buffer, path, len + 1);
    for (i = 1; i < len; i++) {
        if (buffer[i] == '/') {
            buffer[i] = '\0';
            if (buffer[0] && mkdir(buffer, 0755) != 0 && errno != EEXIST) {
                lua_pushboolean(state, 0);
                return 1;
            }
            buffer[i] = '/';
        }
    }
    lua_pushboolean(state, mkdir(buffer, 0755) == 0 || errno == EEXIST);
    return 1;
}

static int lua_fs_remove(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    lua_pushboolean(state, unlink(path) == 0);
    return 1;
}

static int lua_fs_rmdir(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    lua_pushboolean(state, rmdir(path) == 0);
    return 1;
}

/* Recursively delete a file or directory tree, depth-bounded. */
static int remove_tree(const char *path, int depth) {
    struct stat st;
    DIR *dir;
    struct dirent *entry;
    char child[PATH_MAX];
    int ok = 1;

    if (lstat(path, &st) != 0) {
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path) == 0;
    }
    if (depth >= FP_FS_MAX_DEPTH) {
        return 0;
    }
    dir = opendir(path);
    if (!dir) {
        return 0;
    }
    while ((entry = readdir(dir)) != NULL) {
        int written;
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        written = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child)) {
            ok = 0;
            continue;
        }
        if (!remove_tree(child, depth + 1)) {
            ok = 0;
        }
    }
    closedir(dir);
    return rmdir(path) == 0 && ok;
}

static int lua_fs_remove_all(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    lua_pushboolean(state, remove_tree(path, 0));
    return 1;
}

static int lua_fs_rename(lua_State *state) {
    const char *from = luaL_checkstring(state, 1);
    const char *to = luaL_checkstring(state, 2);
    lua_pushboolean(state, rename(from, to) == 0);
    return 1;
}

static int lua_fs_copy(lua_State *state) {
    const char *from = luaL_checkstring(state, 1);
    const char *to = luaL_checkstring(state, 2);
    FILE *in = fopen(from, "rb");
    FILE *out;
    char *buffer;
    int ok = 1;

    if (!in) {
        lua_pushboolean(state, 0);
        return 1;
    }
    out = fopen(to, "wb");
    if (!out) {
        fclose(in);
        lua_pushboolean(state, 0);
        return 1;
    }
    buffer = (char *)malloc(FP_FS_COPY_CHUNK);
    if (!buffer) {
        fclose(in);
        fclose(out);
        lua_pushboolean(state, 0);
        return 1;
    }
    for (;;) {
        size_t got = fread(buffer, 1, FP_FS_COPY_CHUNK, in);
        if (got > 0 && fwrite(buffer, 1, got, out) != got) {
            ok = 0;
            break;
        }
        if (got < FP_FS_COPY_CHUNK) {
            if (ferror(in)) {
                ok = 0;
            }
            break;
        }
    }
    free(buffer);
    fclose(in);
    if (fclose(out) != 0) {
        ok = 0;
    }
    lua_pushboolean(state, ok);
    return 1;
}

static int lua_fs_chmod(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    int mode = (int)luaL_checkinteger(state, 2);
    lua_pushboolean(state, chmod(path, (mode_t)mode) == 0);
    return 1;
}

/* ---- Path helpers ---------------------------------------------------- */

static int lua_fs_basename(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    const char *slash = strrchr(path, '/');
    lua_pushstring(state, slash ? slash + 1 : path);
    return 1;
}

static int lua_fs_dirname(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    const char *slash = strrchr(path, '/');
    if (!slash) {
        lua_pushstring(state, ".");
    } else if (slash == path) {
        lua_pushstring(state, "/");
    } else {
        lua_pushlstring(state, path, (size_t)(slash - path));
    }
    return 1;
}

static int lua_fs_ext(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    const char *dot = strrchr(name, '.');
    lua_pushstring(state, (dot && dot != name) ? dot + 1 : "");
    return 1;
}

/* join(a, b, ...) joins path parts with single separators. */
static int lua_fs_join(lua_State *state) {
    int top = lua_gettop(state);
    int i;
    luaL_Buffer buffer;

    luaL_buffinit(state, &buffer);
    for (i = 1; i <= top; i++) {
        size_t len;
        const char *part = luaL_checklstring(state, i, &len);
        if (len == 0) {
            continue;
        }
        if (luaL_bufflen(&buffer) > 0) {
            const char *current = luaL_buffaddr(&buffer);
            if (current[luaL_bufflen(&buffer) - 1] != '/' && part[0] != '/') {
                luaL_addchar(&buffer, '/');
            }
        }
        luaL_addlstring(&buffer, part, len);
    }
    luaL_pushresult(&buffer);
    return 1;
}

static int lua_fs_absolute(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    char resolved[PATH_MAX];
    if (realpath(path, resolved)) {
        lua_pushstring(state, resolved);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

int fp_open_fs_module(lua_State *state) {
    static const luaL_Reg functions[] = {
        /* app-scoped directories (device-correct, from the framework) */
        {"filesDir", lua_fs_files_dir},
        {"cacheDir", lua_fs_cache_dir},
        {"codeCacheDir", lua_fs_code_cache_dir},
        {"dataDir", lua_fs_data_dir},
        {"externalDir", lua_fs_external_dir},
        {"externalFilesDir", lua_fs_external_dir},
        {"externalCacheDir", lua_fs_external_cache_dir},
        {"obbDir", lua_fs_obb_dir},
        {"packageCodePath", lua_fs_package_code_path},
        {"cwd", lua_fs_cwd},
        /* queries */
        {"exists", lua_fs_exists},
        {"isFile", lua_fs_is_file},
        {"isDir", lua_fs_is_dir},
        {"size", lua_fs_size},
        {"mtime", lua_fs_mtime},
        {"stat", lua_fs_stat},
        /* listing */
        {"list", lua_fs_list},
        {"listPaths", lua_fs_list_paths},
        /* reads */
        {"read", lua_fs_read},
        {"readBytes", lua_fs_read},
        {"lines", lua_fs_lines},
        /* writes */
        {"write", lua_fs_write},
        {"writeBytes", lua_fs_write},
        {"append", lua_fs_append},
        /* management */
        {"mkdir", lua_fs_mkdir},
        {"mkdirs", lua_fs_mkdirs},
        {"remove", lua_fs_remove},
        {"rmdir", lua_fs_rmdir},
        {"removeAll", lua_fs_remove_all},
        {"rename", lua_fs_rename},
        {"move", lua_fs_rename},
        {"copy", lua_fs_copy},
        {"chmod", lua_fs_chmod},
        /* path helpers */
        {"basename", lua_fs_basename},
        {"dirname", lua_fs_dirname},
        {"ext", lua_fs_ext},
        {"join", lua_fs_join},
        {"absolute", lua_fs_absolute},
        {"realpath", lua_fs_absolute},
        {NULL, NULL}
    };

    luaL_newlib(state, functions);
    return 1;
}
