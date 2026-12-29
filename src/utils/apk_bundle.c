#include "utils/apk_bundle.h"

#include "utils/apk_inspector.h"
#include "utils/file_utils.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

#ifdef _WIN32
#include <direct.h>
#define FPATCH_RMDIR(path) _rmdir(path)
#else
#include <unistd.h>
#define FPATCH_RMDIR(path) rmdir(path)
#endif

static void set_text(char *dst, size_t size, const char *src) {
    if (!dst || size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, size, "%s", src);
}

static int ends_with_ci(const char *text, const char *suffix) {
    size_t tn;
    size_t sn;
    size_t i;
    if (!text || !suffix) {
        return 0;
    }
    tn = strlen(text);
    sn = strlen(suffix);
    if (sn > tn) {
        return 0;
    }
    for (i = 0; i < sn; i++) {
        if (tolower((unsigned char)text[tn - sn + i]) != tolower((unsigned char)suffix[i])) {
            return 0;
        }
    }
    return 1;
}

/* ---- Split classification -------------------------------------------- */

static int is_density_bucket(const char *q) {
    static const char *buckets[] = {
        "ldpi", "mdpi", "hdpi", "xhdpi", "xxhdpi", "xxxhdpi",
        "tvdpi", "nodpi", "anydpi", NULL
    };
    int i;
    for (i = 0; buckets[i]; i++) {
        if (strcmp(q, buckets[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_abi_token(const char *q) {
    static const char *abis[] = {
        "arm64_v8a", "arm64-v8a", "armeabi_v7a", "armeabi-v7a",
        "armeabi", "x86", "x86_64", "mips", "mips64", NULL
    };
    int i;
    for (i = 0; abis[i]; i++) {
        if (strcmp(q, abis[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static void normalize_abi(const char *token, char *out, size_t size) {
    size_t i;
    if (strcmp(token, "x86_64") == 0 || strcmp(token, "x86") == 0) {
        set_text(out, size, token);
        return;
    }
    for (i = 0; token[i] && i + 1 < size; i++) {
        out[i] = token[i] == '_' ? '-' : token[i];
    }
    out[i < size ? i : size - 1] = '\0';
}

static int is_language_token(const char *q) {
    size_t n = strlen(q);
    size_t i;
    if (n < 2 || n > 3) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!islower((unsigned char)q[i])) {
            return 0;
        }
    }
    return 1;
}

static void classify_member(FpBundleMember *m, const ManifestInfo *man, const ApkInfo *info) {
    const char *split = man->split_name;
    const char *dot;
    const char *q;

    set_text(m->package, sizeof(m->package), man->package_name);
    set_text(m->split_name, sizeof(m->split_name), split);
    m->version_code = man->version_code;
    m->has_manifest = man->has_manifest;

    if (!split[0]) {
        /* The empty split name marks the install anchor; a lone standalone apk
         * is treated as a base too. */
        m->role = FP_SPLIT_BASE;
        m->is_base = 1;
        set_text(m->qualifier, sizeof(m->qualifier), "base");
        return;
    }
    if (man->is_feature_split) {
        m->role = FP_SPLIT_FEATURE;
        set_text(m->qualifier, sizeof(m->qualifier), split);
        return;
    }
    dot = strchr(split, '.');
    q = dot ? dot + 1 : split;
    if (info->abi_count > 0) {
        m->role = FP_SPLIT_ABI;
        set_text(m->qualifier, sizeof(m->qualifier), info->abis[0]);
        return;
    }
    if (is_density_bucket(q)) {
        m->role = FP_SPLIT_DENSITY;
        set_text(m->qualifier, sizeof(m->qualifier), q);
        return;
    }
    if (is_abi_token(q)) {
        char abi[32];
        normalize_abi(q, abi, sizeof(abi));
        m->role = FP_SPLIT_ABI;
        set_text(m->qualifier, sizeof(m->qualifier), abi);
        return;
    }
    if (is_language_token(q)) {
        m->role = FP_SPLIT_LANGUAGE;
        set_text(m->qualifier, sizeof(m->qualifier), q);
        return;
    }
    m->role = FP_SPLIT_UNKNOWN;
    set_text(m->qualifier, sizeof(m->qualifier), q);
}

const char *fpatch_split_role_name(FpSplitRole role) {
    switch (role) {
        case FP_SPLIT_BASE: return "base";
        case FP_SPLIT_ABI: return "abi";
        case FP_SPLIT_DENSITY: return "density";
        case FP_SPLIT_LANGUAGE: return "language";
        case FP_SPLIT_FEATURE: return "feature";
        case FP_SPLIT_STANDALONE: return "standalone";
        default: return "unknown";
    }
}

/* ---- Aggregation ----------------------------------------------------- */

static void add_unique(char set[][32], size_t cap, size_t *count, const char *value) {
    size_t i;
    if (!value[0] || *count >= cap) {
        return;
    }
    for (i = 0; i < *count; i++) {
        if (strcmp(set[i], value) == 0) {
            return;
        }
    }
    snprintf(set[*count], 32, "%s", value);
    (*count)++;
}

static void aggregate_member(FpBundle *b, const FpBundleMember *m) {
    if (m->role == FP_SPLIT_ABI) {
        add_unique(b->abis, FPATCH_MAX_SPLITS, &b->abi_count, m->qualifier);
    } else if (m->role == FP_SPLIT_LANGUAGE) {
        add_unique(b->languages, FPATCH_MAX_SPLITS, &b->language_count, m->qualifier);
    } else if (m->role == FP_SPLIT_DENSITY) {
        add_unique(b->densities, FPATCH_MAX_SPLITS, &b->density_count, m->qualifier);
    }
}

static int add_member_from_path(FpBundle *b, const char *disk, const char *entry,
                                int extracted) {
    ApkInfo *info;
    FpBundleMember *m;
    if (b->member_count > FPATCH_MAX_SPLITS) {
        return 0;
    }
    info = (ApkInfo *)calloc(1, sizeof(*info));
    if (!info) {
        return 0;
    }
    m = &b->members[b->member_count];
    memset(m, 0, sizeof(*m));
    set_text(m->path, sizeof(m->path), disk);
    set_text(m->entry, sizeof(m->entry), entry ? entry : fpatch_path_basename(disk));
    m->extracted = extracted;
    if (fpatch_inspect_apk(disk, info)) {
        classify_member(m, &info->manifest, info);
    } else {
        m->role = FP_SPLIT_UNKNOWN;
        set_text(m->qualifier, sizeof(m->qualifier), "unreadable");
    }
    free(info);
    b->member_count++;
    aggregate_member(b, m);
    return 1;
}

/* ---- Container extraction (libzip) ----------------------------------- */

static int extract_entry(zip_t *archive, const char *name, const char *out_path) {
    zip_stat_t st;
    zip_file_t *file;
    unsigned char *buffer;
    zip_int64_t got;
    int ok;

    zip_stat_init(&st);
    if (zip_stat(archive, name, 0, &st) != 0 || st.size == 0) {
        return 0;
    }
    file = zip_fopen(archive, name, 0);
    if (!file) {
        return 0;
    }
    buffer = (unsigned char *)malloc((size_t)st.size);
    if (!buffer) {
        zip_fclose(file);
        return 0;
    }
    got = zip_fread(file, buffer, st.size);
    zip_fclose(file);
    if (got < 0 || (zip_uint64_t)got != st.size) {
        free(buffer);
        return 0;
    }
    ok = fpatch_write_file(out_path, buffer, (size_t)st.size, NULL, 0);
    free(buffer);
    return ok;
}

/* Extracts every .apk member of archive into work_dir, recursing into a nested
 * assets/app.zip installer payload. */
static void extract_container(zip_t *archive, FpBundle *b) {
    zip_int64_t entries = zip_get_num_entries(archive, 0);
    zip_int64_t i;
    for (i = 0; i < entries; i++) {
        const char *name = zip_get_name(archive, (zip_uint64_t)i, 0);
        char out_path[FPATCH_PATH_MAX];
        if (!name) {
            continue;
        }
        if (ends_with_ci(name, ".apk")) {
            if (fpatch_path_join(out_path, sizeof(out_path), b->work_dir,
                                 fpatch_path_basename(name)) &&
                extract_entry(archive, name, out_path)) {
                add_member_from_path(b, out_path, fpatch_path_basename(name), 1);
            }
        } else if (ends_with_ci(name, "app.zip")) {
            char inner[FPATCH_PATH_MAX];
            if (fpatch_path_join(inner, sizeof(inner), b->work_dir, "app.zip") &&
                extract_entry(archive, name, inner)) {
                int zip_error = 0;
                zip_t *nested = zip_open(inner, ZIP_RDONLY, &zip_error);
                if (nested) {
                    extract_container(nested, b);
                    zip_close(nested);
                }
                remove(inner);
            }
        }
    }
}

/* ---- Directory scanning ---------------------------------------------- */

typedef struct {
    FpBundle *bundle;
    char dir[FPATCH_PATH_MAX];
} DirScanState;

static void dir_entry_cb(const char *name, void *user) {
    DirScanState *state = (DirScanState *)user;
    char full[FPATCH_PATH_MAX];
    if (!ends_with_ci(name, ".apk")) {
        return;
    }
    if (fpatch_path_join(full, sizeof(full), state->dir, name)) {
        add_member_from_path(state->bundle, full, name, 0);
    }
}

/* ---- Work directory -------------------------------------------------- */

static void temp_root(char *out, size_t size) {
    const char *t = getenv("TMPDIR");
    if (!t) {
        t = getenv("TEMP");
    }
    if (!t) {
        t = getenv("TMP");
    }
    if (!t) {
#ifdef _WIN32
        t = ".";
#else
        t = "/tmp";
#endif
    }
    set_text(out, size, t);
}

static int make_work_dir(FpBundle *b) {
    char root[FPATCH_PATH_MAX];
    char suffix[17];
    char name[64];
    temp_root(root, sizeof(root));
    if (!fpatch_random_alpha(suffix, 12)) {
        return 0;
    }
    snprintf(name, sizeof(name), "fpatch-splits-%s", suffix);
    if (!fpatch_path_join(b->work_dir, sizeof(b->work_dir), root, name)) {
        b->work_dir[0] = '\0';
        return 0;
    }
    if (!fpatch_make_directories(b->work_dir)) {
        b->work_dir[0] = '\0';
        return 0;
    }
    return 1;
}

/* ---- Coherence ------------------------------------------------------- */

static void finalize(FpBundle *b) {
    size_t i;
    int bases = 0;
    const char *pkg = NULL;

    b->coherent = 1;
    for (i = 0; i < b->member_count; i++) {
        const FpBundleMember *m = &b->members[i];
        if (m->is_base) {
            bases++;
            set_text(b->package, sizeof(b->package), m->package);
            b->version_code = m->version_code;
        }
        if (m->package[0]) {
            if (!pkg) {
                pkg = m->package;
            } else if (strcmp(pkg, m->package) != 0) {
                b->coherent = 0;
                set_text(b->incoherence, sizeof(b->incoherence),
                         "members belong to different packages");
            }
        }
    }
    if (bases == 0) {
        b->coherent = 0;
        set_text(b->incoherence, sizeof(b->incoherence), "no base APK found in the set");
    } else if (bases > 1) {
        b->coherent = 0;
        set_text(b->incoherence, sizeof(b->incoherence), "more than one base APK in the set");
    }
    if (!b->package[0] && pkg) {
        set_text(b->package, sizeof(b->package), pkg);
    }
}

/* ---- Public API ------------------------------------------------------ */

int fpatch_bundle_scan(const char *source, FpBundle *bundle,
                       char *error, size_t error_size) {
    memset(bundle, 0, sizeof(*bundle));
    if (!source || !source[0]) {
        set_text(error, error_size, "No source was provided.");
        return 0;
    }
    set_text(bundle->source, sizeof(bundle->source), source);

    if (fpatch_directory_exists(source)) {
        DirScanState state;
        bundle->container = FP_CONTAINER_DIR;
        state.bundle = bundle;
        set_text(state.dir, sizeof(state.dir), source);
        if (fpatch_list_dir(source, dir_entry_cb, &state) < 0) {
            set_text(error, error_size, "Could not read the source directory.");
            return 0;
        }
        if (bundle->member_count == 0) {
            set_text(error, error_size, "No .apk files were found in the directory.");
            return 0;
        }
        finalize(bundle);
        return 1;
    }

    if (!fpatch_file_exists(source)) {
        set_text(error, error_size, "Source does not exist.");
        return 0;
    }

    {
        int zip_error = 0;
        zip_t *archive = zip_open(source, ZIP_RDONLY, &zip_error);
        int is_container = 0;
        zip_int64_t entries;
        zip_int64_t i;
        if (!archive) {
            set_text(error, error_size, "Source is not a readable APK/ZIP container.");
            return 0;
        }
        entries = zip_get_num_entries(archive, 0);
        for (i = 0; i < entries; i++) {
            const char *name = zip_get_name(archive, (zip_uint64_t)i, 0);
            if (name && (ends_with_ci(name, ".apk") || ends_with_ci(name, "app.zip"))) {
                is_container = 1;
                if (ends_with_ci(name, "app.zip")) {
                    bundle->container = FP_CONTAINER_STUB;
                }
                break;
            }
        }
        if (!is_container) {
            zip_close(archive);
            bundle->container = FP_CONTAINER_APK;
            if (!add_member_from_path(bundle, source, fpatch_path_basename(source), 0)) {
                set_text(error, error_size, "Could not inspect the APK.");
                return 0;
            }
            finalize(bundle);
            return 1;
        }
        if (bundle->container != FP_CONTAINER_STUB) {
            bundle->container = FP_CONTAINER_ARCHIVE;
        }
        if (!make_work_dir(bundle)) {
            zip_close(archive);
            set_text(error, error_size, "Could not create a temporary extraction directory.");
            return 0;
        }
        extract_container(archive, bundle);
        zip_close(archive);
        if (bundle->member_count == 0) {
            set_text(error, error_size, "No APK members could be extracted from the container.");
            fpatch_bundle_free(bundle);
            return 0;
        }
        finalize(bundle);
        return 1;
    }
}

int fpatch_bundle_select(const FpBundle *bundle, const char *abi,
                         const char *language, size_t *selected,
                         size_t *selected_count, char *error, size_t error_size) {
    size_t i;
    size_t n = 0;
    int base_found = 0;

    for (i = 0; i < bundle->member_count; i++) {
        if (bundle->members[i].is_base) {
            selected[n++] = i;
            base_found = 1;
            break;
        }
    }
    if (!base_found) {
        set_text(error, error_size, "The set has no base APK to anchor the install.");
        return 0;
    }
    for (i = 0; i < bundle->member_count; i++) {
        const FpBundleMember *m = &bundle->members[i];
        if (m->is_base) {
            continue;
        }
        if (m->role == FP_SPLIT_ABI && (!abi || strcmp(m->qualifier, abi) == 0)) {
            selected[n++] = i;
        } else if (m->role == FP_SPLIT_FEATURE) {
            selected[n++] = i;
        } else if (m->role == FP_SPLIT_LANGUAGE && language && strcmp(m->qualifier, language) == 0) {
            selected[n++] = i;
        }
    }
    *selected_count = n;
    return 1;
}

static void print_set(const char *label, const char set[][32], size_t count) {
    size_t i;
    printf("  %s: ", label);
    if (count == 0) {
        printf("none");
    }
    for (i = 0; i < count; i++) {
        printf("%s%s", i == 0 ? "" : ", ", set[i]);
    }
    printf("\n");
}

void fpatch_bundle_print(const FpBundle *bundle) {
    static const char *containers[] = {
        "single APK", "directory of splits", "archive (xapk/apks/apkm)",
        "installer stub (assets/app.zip)"
    };
    size_t i;

    puts("Bundle");
    printf("  Source: %s\n", bundle->source);
    printf("  Container: %s\n", containers[bundle->container]);
    printf("  Package: %s\n", bundle->package[0] ? bundle->package : "unknown");
    if (bundle->version_code) {
        printf("  Version code: %lu\n", bundle->version_code);
    }
    printf("  Members: %zu\n", bundle->member_count);
    printf("  Coherent: %s%s%s\n", bundle->coherent ? "yes" : "no",
           bundle->coherent ? "" : " - ", bundle->coherent ? "" : bundle->incoherence);
    print_set("ABIs", bundle->abis, bundle->abi_count);
    print_set("Languages", bundle->languages, bundle->language_count);
    print_set("Densities", bundle->densities, bundle->density_count);
    printf("\n");

    puts("Members");
    for (i = 0; i < bundle->member_count; i++) {
        const FpBundleMember *m = &bundle->members[i];
        printf("  %-28s %-10s %-14s%s\n", m->entry, fpatch_split_role_name(m->role),
               m->qualifier[0] ? m->qualifier : "-", m->is_base ? "  <- base" : "");
    }
    printf("\n");
}

void fpatch_bundle_free(FpBundle *bundle) {
    size_t i;
    if (!bundle) {
        return;
    }
    for (i = 0; i < bundle->member_count; i++) {
        if (bundle->members[i].extracted && bundle->members[i].path[0]) {
            remove(bundle->members[i].path);
        }
    }
    if (bundle->work_dir[0]) {
        FPATCH_RMDIR(bundle->work_dir);
        bundle->work_dir[0] = '\0';
    }
    bundle->member_count = 0;
}
