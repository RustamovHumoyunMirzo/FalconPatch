#ifndef FPATCH_APK_BUNDLE_H
#define FPATCH_APK_BUNDLE_H

#include "utils/inject_profile.h"

#include <stddef.h>

/* The role a member APK plays inside an Android App Bundle / split set. */
typedef enum {
    FP_SPLIT_BASE = 0,
    FP_SPLIT_ABI,
    FP_SPLIT_DENSITY,
    FP_SPLIT_LANGUAGE,
    FP_SPLIT_FEATURE,
    FP_SPLIT_STANDALONE,
    FP_SPLIT_UNKNOWN
} FpSplitRole;

/* How the source that was scanned is packaged. */
typedef enum {
    FP_CONTAINER_APK = 0,   /* a single .apk on disk */
    FP_CONTAINER_DIR,       /* a directory holding loose split .apk files */
    FP_CONTAINER_ARCHIVE,   /* .xapk / .apks / .apkm / .zip holding .apk members */
    FP_CONTAINER_STUB       /* installer stub whose assets/app.zip holds members */
} FpContainerType;

typedef struct {
    char path[FPATCH_PATH_MAX];   /* on-disk path usable by `fpatch inject` */
    char entry[256];              /* member name (basename or container entry) */
    char split_name[128];         /* manifest split= value (empty for base) */
    char package[256];
    char qualifier[64];           /* abi / density bucket / language / feature */
    unsigned long version_code;
    FpSplitRole role;
    int has_manifest;
    int is_base;
    int extracted;                /* 1 when `path` is a temp file we extracted */
} FpBundleMember;

typedef struct {
    FpContainerType container;
    char source[FPATCH_PATH_MAX];
    char package[256];
    unsigned long version_code;
    int coherent;                 /* single base, consistent package + version */
    char incoherence[256];
    FpBundleMember members[FPATCH_MAX_SPLITS + 1];
    size_t member_count;
    char abis[FPATCH_MAX_SPLITS][32];
    size_t abi_count;
    char languages[FPATCH_MAX_SPLITS][32];
    size_t language_count;
    char densities[FPATCH_MAX_SPLITS][32];
    size_t density_count;
    char work_dir[FPATCH_PATH_MAX]; /* temp dir holding extracted members, or "" */
} FpBundle;

/* Scans source (an .apk, a directory of splits, a .xapk/.apks/.apkm archive, or
 * an installer stub) into bundle. Returns 1 on success. Call fpatch_bundle_free
 * when done to remove any extracted temporary files. */
int fpatch_bundle_scan(const char *source, FpBundle *bundle,
                       char *error, size_t error_size);

/* Selects the base plus the config splits matching abi (NULL = every ABI) and
 * language (NULL = none), plus feature modules. Fills selected[] with member
 * indices. Returns 1 on success. */
int fpatch_bundle_select(const FpBundle *bundle, const char *abi,
                         const char *language, size_t *selected,
                         size_t *selected_count, char *error, size_t error_size);

void fpatch_bundle_print(const FpBundle *bundle);
const char *fpatch_split_role_name(FpSplitRole role);
void fpatch_bundle_free(FpBundle *bundle);

#endif
