/*
 * FalconPatch "memory" Lua extension.
 *
 * In-process memory tools for inspecting and debugging a game at runtime:
 * enumerate loaded modules and their base addresses, read and write typed
 * values and byte ranges, follow pointer chains (classic offset paths), change
 * page protection, and scan modules for byte-pattern signatures to find
 * offsets. Reads and writes go through /proc/self/mem so a bad address returns
 * an error instead of crashing the host.
 */
#include "fp_internal.h"

#include <fcntl.h>
#include <lauxlib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define FP_MEM_MAX_MODULES 1024
#define FP_MEM_SCAN_CHUNK (4u * 1024u * 1024u)
#define FP_MEM_SCAN_DEFAULT_LIMIT 64
#define FP_MEM_MAX_PATTERN 256

static int mem_fd(void) {
    static int fd = -1;
    if (fd == -1) {
        fd = open("/proc/self/mem", O_RDWR | O_CLOEXEC);
    }
    return fd;
}

static int mem_read(uint64_t address, void *out, size_t size) {
    int fd = mem_fd();
    ssize_t got;
    if (fd < 0) {
        return 0;
    }
    got = pread64(fd, out, size, (off64_t)address);
    return got >= 0 && (size_t)got == size;
}

static int mem_write(uint64_t address, const void *in, size_t size) {
    int fd = mem_fd();
    ssize_t put;
    if (fd < 0) {
        return 0;
    }
    put = pwrite64(fd, in, size, (off64_t)address);
    return put >= 0 && (size_t)put == size;
}

/* ---- Module maps ----------------------------------------------------- */

typedef struct {
    char path[256];
    uint64_t base;
    uint64_t end;
} MemModule;

/* Parses one /proc/self/maps line; returns 1 and fills fields on success. */
static int parse_maps_line(const char *line, uint64_t *start, uint64_t *end,
                           char perms[5], const char **path) {
    unsigned long long a;
    unsigned long long b;
    int n = 0;
    if (sscanf(line, "%llx-%llx %4s %*x %*x:%*x %*d %n", &a, &b, perms, &n) < 3) {
        return 0;
    }
    *start = (uint64_t)a;
    *end = (uint64_t)b;
    if (n > 0) {
        const char *p = line + n;
        while (*p == ' ') {
            p++;
        }
        *path = p;
    } else {
        *path = "";
    }
    return 1;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* Collects merged module extents keyed by path. */
static size_t collect_modules(MemModule *modules, size_t capacity) {
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[512];
    size_t count = 0;

    if (!maps) {
        return 0;
    }
    while (count < capacity && fgets(line, sizeof(line), maps)) {
        uint64_t start;
        uint64_t end;
        char perms[5];
        const char *path;
        size_t i;
        size_t len;
        int found = 0;

        if (!parse_maps_line(line, &start, &end, perms, &path) || path[0] != '/') {
            continue;
        }
        len = strcspn(path, "\n");
        for (i = 0; i < count; i++) {
            if (strncmp(modules[i].path, path, len) == 0 &&
                modules[i].path[len] == '\0') {
                if (start < modules[i].base) {
                    modules[i].base = start;
                }
                if (end > modules[i].end) {
                    modules[i].end = end;
                }
                found = 1;
                break;
            }
        }
        if (!found) {
            if (len >= sizeof(modules[count].path)) {
                len = sizeof(modules[count].path) - 1;
            }
            memcpy(modules[count].path, path, len);
            modules[count].path[len] = '\0';
            modules[count].base = start;
            modules[count].end = end;
            count++;
        }
    }
    fclose(maps);
    return count;
}

static int find_module(const char *name, MemModule *out) {
    MemModule *modules = (MemModule *)malloc(sizeof(MemModule) * FP_MEM_MAX_MODULES);
    size_t count;
    size_t i;
    int found = 0;

    if (!modules) {
        return 0;
    }
    count = collect_modules(modules, FP_MEM_MAX_MODULES);
    for (i = 0; i < count; i++) {
        if (strstr(base_name(modules[i].path), name)) {
            *out = modules[i];
            found = 1;
            break;
        }
    }
    free(modules);
    return found;
}

static int lua_mem_modules(lua_State *state) {
    MemModule *modules = (MemModule *)malloc(sizeof(MemModule) * FP_MEM_MAX_MODULES);
    size_t count;
    size_t i;

    lua_newtable(state);
    if (!modules) {
        return 1;
    }
    count = collect_modules(modules, FP_MEM_MAX_MODULES);
    for (i = 0; i < count; i++) {
        lua_createtable(state, 0, 4);
        lua_pushstring(state, base_name(modules[i].path));
        lua_setfield(state, -2, "name");
        lua_pushstring(state, modules[i].path);
        lua_setfield(state, -2, "path");
        lua_pushinteger(state, (lua_Integer)modules[i].base);
        lua_setfield(state, -2, "base");
        lua_pushinteger(state, (lua_Integer)(modules[i].end - modules[i].base));
        lua_setfield(state, -2, "size");
        lua_seti(state, -2, (lua_Integer)i + 1);
    }
    free(modules);
    return 1;
}

static int lua_mem_module(lua_State *state) {
    const char *name = luaL_checkstring(state, 1);
    MemModule module;
    if (!find_module(name, &module)) {
        lua_pushnil(state);
        return 1;
    }
    lua_createtable(state, 0, 4);
    lua_pushstring(state, base_name(module.path));
    lua_setfield(state, -2, "name");
    lua_pushstring(state, module.path);
    lua_setfield(state, -2, "path");
    lua_pushinteger(state, (lua_Integer)module.base);
    lua_setfield(state, -2, "base");
    lua_pushinteger(state, (lua_Integer)(module.end - module.base));
    lua_setfield(state, -2, "size");
    return 1;
}

static int lua_mem_base(lua_State *state) {
    const char *name = luaL_checkstring(state, 1);
    MemModule module;
    if (find_module(name, &module)) {
        lua_pushinteger(state, (lua_Integer)module.base);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

/* ---- Typed reads ----------------------------------------------------- */

static int lua_mem_read_u8(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    uint8_t v;
    if (mem_read(a, &v, 1)) { lua_pushinteger(state, v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_u16(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    uint16_t v;
    if (mem_read(a, &v, 2)) { lua_pushinteger(state, v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_u32(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    uint32_t v;
    if (mem_read(a, &v, 4)) { lua_pushinteger(state, v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_u64(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    uint64_t v;
    if (mem_read(a, &v, 8)) { lua_pushinteger(state, (lua_Integer)v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_i8(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    int8_t v;
    if (mem_read(a, &v, 1)) { lua_pushinteger(state, v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_i16(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    int16_t v;
    if (mem_read(a, &v, 2)) { lua_pushinteger(state, v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_i32(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    int32_t v;
    if (mem_read(a, &v, 4)) { lua_pushinteger(state, v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_i64(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    int64_t v;
    if (mem_read(a, &v, 8)) { lua_pushinteger(state, (lua_Integer)v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_float(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    float v;
    if (mem_read(a, &v, 4)) { lua_pushnumber(state, (lua_Number)v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_double(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    double v;
    if (mem_read(a, &v, 8)) { lua_pushnumber(state, (lua_Number)v); } else { lua_pushnil(state); }
    return 1;
}
static int lua_mem_read_pointer(lua_State *state) {
    uint64_t a = (uint64_t)luaL_checkinteger(state, 1);
    uintptr_t v;
    if (mem_read(a, &v, sizeof(v))) {
        lua_pushinteger(state, (lua_Integer)v);
    } else {
        lua_pushnil(state);
    }
    return 1;
}

static int lua_mem_read_bytes(lua_State *state) {
    uint64_t address = (uint64_t)luaL_checkinteger(state, 1);
    size_t length = (size_t)luaL_checkinteger(state, 2);
    unsigned char *buffer;
    if (length == 0 || length > (16u * 1024u * 1024u)) {
        lua_pushnil(state);
        return 1;
    }
    buffer = (unsigned char *)malloc(length);
    if (!buffer) {
        lua_pushnil(state);
        return 1;
    }
    if (mem_read(address, buffer, length)) {
        lua_pushlstring(state, (const char *)buffer, length);
    } else {
        lua_pushnil(state);
    }
    free(buffer);
    return 1;
}

static int lua_mem_read_cstring(lua_State *state) {
    uint64_t address = (uint64_t)luaL_checkinteger(state, 1);
    size_t max = (size_t)luaL_optinteger(state, 2, 256);
    luaL_Buffer buffer;
    size_t i;
    if (max > (1u * 1024u * 1024u)) {
        max = 1u * 1024u * 1024u;
    }
    luaL_buffinit(state, &buffer);
    for (i = 0; i < max; i++) {
        char c;
        if (!mem_read(address + i, &c, 1) || c == '\0') {
            break;
        }
        luaL_addchar(&buffer, c);
    }
    luaL_pushresult(&buffer);
    return 1;
}

/* ---- Typed writes ---------------------------------------------------- */

static int lua_mem_write_bytes(lua_State *state) {
    uint64_t address = (uint64_t)luaL_checkinteger(state, 1);
    size_t length;
    const char *data = luaL_checklstring(state, 2, &length);
    lua_pushboolean(state, length == 0 || mem_write(address, data, length));
    return 1;
}

#define FP_MEM_WRITER_INT(suffix, ctype)                                       \
    static int lua_mem_write_##suffix(lua_State *state) {                      \
        uint64_t address = (uint64_t)luaL_checkinteger(state, 1);              \
        ctype value = (ctype)luaL_checkinteger(state, 2);                      \
        lua_pushboolean(state, mem_write(address, &value, sizeof(value)));     \
        return 1;                                                              \
    }

FP_MEM_WRITER_INT(u8, uint8_t)
FP_MEM_WRITER_INT(u16, uint16_t)
FP_MEM_WRITER_INT(u32, uint32_t)
FP_MEM_WRITER_INT(u64, uint64_t)
FP_MEM_WRITER_INT(pointer, uintptr_t)

static int lua_mem_write_float(lua_State *state) {
    uint64_t address = (uint64_t)luaL_checkinteger(state, 1);
    float value = (float)luaL_checknumber(state, 2);
    lua_pushboolean(state, mem_write(address, &value, sizeof(value)));
    return 1;
}

static int lua_mem_write_double(lua_State *state) {
    uint64_t address = (uint64_t)luaL_checkinteger(state, 1);
    double value = (double)luaL_checknumber(state, 2);
    lua_pushboolean(state, mem_write(address, &value, sizeof(value)));
    return 1;
}

/* ---- Protection and pointer chains ----------------------------------- */

static int lua_mem_protect(lua_State *state) {
    uintptr_t address = (uintptr_t)luaL_checkinteger(state, 1);
    size_t length = (size_t)luaL_checkinteger(state, 2);
    int prot = (int)luaL_checkinteger(state, 3);
    long page = sysconf(_SC_PAGESIZE);
    uintptr_t aligned;
    size_t span;

    if (page <= 0) {
        page = 4096;
    }
    aligned = address & ~((uintptr_t)page - 1);
    span = (size_t)(address + length - aligned);
    lua_pushboolean(state, mprotect((void *)aligned, span, prot) == 0);
    return 1;
}

static int lua_mem_offset(lua_State *state) {
    lua_Integer address = luaL_checkinteger(state, 1);
    lua_Integer delta = luaL_checkinteger(state, 2);
    lua_pushinteger(state, address + delta);
    return 1;
}

/*
 * resolve(base, offsets) - follows a pointer chain. For every offset except the
 * last, reads a pointer at the current address + offset; the last offset is
 * added without dereferencing, giving the final address. Returns nil if any
 * dereference fails.
 */
static int lua_mem_resolve(lua_State *state) {
    uint64_t address = (uint64_t)luaL_checkinteger(state, 1);
    int count;
    int i;

    luaL_checktype(state, 2, LUA_TTABLE);
    count = (int)lua_rawlen(state, 2);
    for (i = 1; i <= count; i++) {
        lua_Integer offset;
        lua_geti(state, 2, i);
        offset = lua_tointeger(state, -1);
        lua_pop(state, 1);
        address += (uint64_t)offset;
        if (i < count) {
            uintptr_t next;
            if (!mem_read(address, &next, sizeof(next))) {
                lua_pushnil(state);
                return 1;
            }
            address = (uint64_t)next;
        }
    }
    lua_pushinteger(state, (lua_Integer)address);
    return 1;
}

/* ---- Signature scanning ---------------------------------------------- */

/* Parses "48 8B ?? C3" into byte and mask arrays; returns the token count. */
static int parse_pattern(const char *text, unsigned char *bytes,
                         unsigned char *mask, int capacity) {
    int count = 0;
    while (*text && count < capacity) {
        while (*text == ' ') {
            text++;
        }
        if (!*text) {
            break;
        }
        if (text[0] == '?') {
            bytes[count] = 0;
            mask[count] = 0;
            text++;
            if (*text == '?') {
                text++;
            }
        } else {
            int hi = -1;
            int lo = -1;
            char c = text[0];
            if (c >= '0' && c <= '9') hi = c - '0';
            else if (c >= 'a' && c <= 'f') hi = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') hi = c - 'A' + 10;
            c = text[1];
            if (c >= '0' && c <= '9') lo = c - '0';
            else if (c >= 'a' && c <= 'f') lo = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') lo = c - 'A' + 10;
            if (hi < 0 || lo < 0) {
                return -1;
            }
            bytes[count] = (unsigned char)((hi << 4) | lo);
            mask[count] = 0xff;
            text += 2;
        }
        count++;
    }
    return count;
}

static int match_at(const unsigned char *data, const unsigned char *bytes,
                    const unsigned char *mask, int length) {
    int i;
    for (i = 0; i < length; i++) {
        if (mask[i] && data[i] != bytes[i]) {
            return 0;
        }
    }
    return 1;
}

static void scan_range(lua_State *state, uint64_t start, uint64_t end,
                       const unsigned char *bytes, const unsigned char *mask,
                       int pattern_len, int limit, int *found) {
    unsigned char *buffer = (unsigned char *)malloc(FP_MEM_SCAN_CHUNK);
    uint64_t cursor = start;

    if (!buffer) {
        return;
    }
    while (cursor < end && *found < limit) {
        uint64_t remaining = end - cursor;
        size_t chunk = remaining < FP_MEM_SCAN_CHUNK ? (size_t)remaining : FP_MEM_SCAN_CHUNK;
        size_t i;
        if (!mem_read(cursor, buffer, chunk)) {
            break;
        }
        if (chunk >= (size_t)pattern_len) {
            for (i = 0; i + (size_t)pattern_len <= chunk && *found < limit; i++) {
                if (match_at(buffer + i, bytes, mask, pattern_len)) {
                    lua_pushinteger(state, (lua_Integer)(cursor + i));
                    lua_seti(state, -2, (lua_Integer)(*found) + 1);
                    (*found)++;
                }
            }
        }
        if (chunk < FP_MEM_SCAN_CHUNK) {
            break;
        }
        /* Overlap by pattern_len-1 so matches on a boundary are not missed. */
        cursor += chunk - (size_t)(pattern_len - 1);
    }
    free(buffer);
}

/*
 * scan(module|nil, pattern [, limit]) - searches readable memory for a byte
 * signature ("48 8B ?? C3", ?? = wildcard). With a module name, only that
 * module's readable segments are scanned; with nil, every readable mapping.
 * Returns an array of match addresses (up to limit, default 64).
 */
static int lua_mem_scan(lua_State *state) {
    const char *module = lua_isnoneornil(state, 1) ? NULL : luaL_checkstring(state, 1);
    const char *pattern = luaL_checkstring(state, 2);
    int limit = (int)luaL_optinteger(state, 3, FP_MEM_SCAN_DEFAULT_LIMIT);
    unsigned char bytes[FP_MEM_MAX_PATTERN];
    unsigned char mask[FP_MEM_MAX_PATTERN];
    int pattern_len = parse_pattern(pattern, bytes, mask, FP_MEM_MAX_PATTERN);
    FILE *maps;
    char line[512];
    int found = 0;

    lua_newtable(state);
    if (pattern_len <= 0 || limit <= 0) {
        return 1;
    }
    maps = fopen("/proc/self/maps", "r");
    if (!maps) {
        return 1;
    }
    while (found < limit && fgets(line, sizeof(line), maps)) {
        uint64_t start;
        uint64_t end;
        char perms[5];
        const char *path;
        if (!parse_maps_line(line, &start, &end, perms, &path) || perms[0] != 'r') {
            continue;
        }
        if (module && !strstr(base_name(path), module)) {
            continue;
        }
        scan_range(state, start, end, bytes, mask, pattern_len, limit, &found);
    }
    fclose(maps);
    return 1;
}

int fp_open_memory_module(lua_State *state) {
    static const luaL_Reg functions[] = {
        {"modules", lua_mem_modules},
        {"module", lua_mem_module},
        {"base", lua_mem_base},
        {"moduleBase", lua_mem_base},
        {"read", lua_mem_read_bytes},
        {"readBytes", lua_mem_read_bytes},
        {"readCString", lua_mem_read_cstring},
        {"readU8", lua_mem_read_u8},
        {"readU16", lua_mem_read_u16},
        {"readU32", lua_mem_read_u32},
        {"readU64", lua_mem_read_u64},
        {"readI8", lua_mem_read_i8},
        {"readI16", lua_mem_read_i16},
        {"readI32", lua_mem_read_i32},
        {"readI64", lua_mem_read_i64},
        {"readFloat", lua_mem_read_float},
        {"readDouble", lua_mem_read_double},
        {"readPointer", lua_mem_read_pointer},
        {"write", lua_mem_write_bytes},
        {"writeBytes", lua_mem_write_bytes},
        {"writeU8", lua_mem_write_u8},
        {"writeU16", lua_mem_write_u16},
        {"writeU32", lua_mem_write_u32},
        {"writeU64", lua_mem_write_u64},
        {"writeFloat", lua_mem_write_float},
        {"writeDouble", lua_mem_write_double},
        {"writePointer", lua_mem_write_pointer},
        {"protect", lua_mem_protect},
        {"offset", lua_mem_offset},
        {"resolve", lua_mem_resolve},
        {"pointerChain", lua_mem_resolve},
        {"scan", lua_mem_scan},
        {"aob", lua_mem_scan},
        {NULL, NULL}
    };

    luaL_newlib(state, functions);
    lua_pushinteger(state, PROT_READ);
    lua_setfield(state, -2, "READ");
    lua_pushinteger(state, PROT_WRITE);
    lua_setfield(state, -2, "WRITE");
    lua_pushinteger(state, PROT_EXEC);
    lua_setfield(state, -2, "EXEC");
    lua_pushinteger(state, PROT_READ | PROT_WRITE);
    lua_setfield(state, -2, "READ_WRITE");
    lua_pushinteger(state, PROT_READ | PROT_WRITE | PROT_EXEC);
    lua_setfield(state, -2, "ALL");
    return 1;
}
