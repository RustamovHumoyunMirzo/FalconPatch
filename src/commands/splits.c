#include "cli.h"
#include "utils/apk_bundle.h"
#include "utils/file_utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_splits_help(void) {
    puts("Usage: fpatch splits --source <app.apk|dir|app.xapk|app.apks>");
    puts("       fpatch splits --source <bundle> --abi arm64-v8a");
    puts("       fpatch splits --source <bundle> --abi arm64-v8a --extract-to <dir>");
    puts("");
    puts("Detects and manages Android App Bundle split APKs. Accepts a single APK, a");
    puts("directory of split APKs, a .xapk/.apks/.apkm archive, or an installer stub");
    puts("whose assets/app.zip holds the real splits. Classifies each member (base,");
    puts("abi, density, language, feature), validates the set, and can select and");
    puts("extract the minimal base + ABI set for `fpatch inject`.");
    puts("");
    puts("Flags:");
    puts("  --source <path>     APK, directory, archive, or installer stub. Required.");
    puts("  --abi <abi>         Select only this ABI's config split (e.g. arm64-v8a).");
    puts("  --language <lang>   Also select this language split (e.g. en).");
    puts("  --extract-to <dir>  Copy the selected members into dir for injection.");
}

static void print_inject_hint(const FpBundle *bundle, const size_t *selected,
                              size_t count, const char *const *paths) {
    size_t i;
    size_t base_idx = 0;
    int have_base = 0;

    for (i = 0; i < count; i++) {
        if (bundle->members[selected[i]].is_base) {
            base_idx = i;
            have_base = 1;
            break;
        }
    }
    if (!have_base) {
        return;
    }
    printf("  fpatch inject --source \"%s\"", paths[base_idx]);
    for (i = 0; i < count; i++) {
        if (i != base_idx) {
            printf(" \\\n                --split \"%s\"", paths[i]);
        }
    }
    printf("\n");
}

static void handle_splits(Command *cmd) {
    const char *source;
    const char *abi;
    const char *language;
    const char *extract_to;
    FpBundle *bundle;
    char error[256];
    size_t selected[FPATCH_MAX_SPLITS + 1];
    size_t selected_count = 0;
    const char *paths[FPATCH_MAX_SPLITS + 1];
    char copied[FPATCH_MAX_SPLITS + 1][FPATCH_PATH_MAX];

    if (has_flag(cmd, "--help")) {
        print_splits_help();
        return;
    }
    source = get_flag_value(cmd, "--source");
    if (!source) {
        print_splits_help();
        cmd->exit_code = 1;
        return;
    }
    abi = get_flag_value(cmd, "--abi");
    language = get_flag_value(cmd, "--language");
    extract_to = get_flag_value(cmd, "--extract-to");

    bundle = (FpBundle *)calloc(1, sizeof(*bundle));
    if (!bundle) {
        fprintf(stderr, "Error: Out of memory while preparing split state.\n");
        cmd->exit_code = 1;
        return;
    }

    if (!fpatch_bundle_scan(source, bundle, error, sizeof(error))) {
        fprintf(stderr, "Error: %s\n", error);
        free(bundle);
        cmd->exit_code = 1;
        return;
    }

    fpatch_bundle_print(bundle);

    if (abi || language || extract_to) {
        size_t i;
        if (!fpatch_bundle_select(bundle, abi, language, selected, &selected_count,
                                  error, sizeof(error))) {
            fprintf(stderr, "Error: %s\n", error);
            fpatch_bundle_free(bundle);
            free(bundle);
            cmd->exit_code = 1;
            return;
        }

        puts("Selected");
        for (i = 0; i < selected_count; i++) {
            const FpBundleMember *m = &bundle->members[selected[i]];
            printf("  %-28s %s\n", m->entry, fpatch_split_role_name(m->role));
        }
        printf("\n");

        if (extract_to) {
            if (!fpatch_make_directories(extract_to)) {
                fprintf(stderr, "Error: Could not create extract directory '%s'.\n", extract_to);
                fpatch_bundle_free(bundle);
                free(bundle);
                cmd->exit_code = 1;
                return;
            }
            for (i = 0; i < selected_count; i++) {
                const FpBundleMember *m = &bundle->members[selected[i]];
                if (!fpatch_path_join(copied[i], sizeof(copied[i]), extract_to, m->entry) ||
                    !fpatch_copy_file(m->path, copied[i], error, sizeof(error))) {
                    fprintf(stderr, "Error: Could not copy '%s': %s\n", m->entry, error);
                    fpatch_bundle_free(bundle);
                    free(bundle);
                    cmd->exit_code = 1;
                    return;
                }
                paths[i] = copied[i];
            }
            printf("Extracted %zu APK(s) to %s\n\n", selected_count, extract_to);
            puts("Ready-to-run injection");
            print_inject_hint(bundle, selected, selected_count, paths);
        } else {
            int needs_extract = 0;
            for (i = 0; i < selected_count; i++) {
                if (bundle->members[selected[i]].extracted) {
                    needs_extract = 1;
                }
                paths[i] = bundle->members[selected[i]].path;
            }
            if (needs_extract) {
                puts("These members live inside the container. Re-run with --extract-to <dir>");
                puts("to materialize them as files you can pass to `fpatch inject`.");
            } else {
                puts("Ready-to-run injection");
                print_inject_hint(bundle, selected, selected_count, paths);
            }
        }
        printf("\n");
    }

    fpatch_bundle_free(bundle);
    free(bundle);
}

CMD_INIT(register_splits_cmd) {
    Command *splits = add_cmd("splits", handle_splits);
    if (splits) {
        set_cmd_description(splits, "Detect, classify, and manage App Bundle split APKs.");
        splits->add_flag(splits, "--source", true, true, false)
              ->add_flag(splits, "--abi", true, true, false)
              ->add_flag(splits, "--language", true, true, false)
              ->add_flag(splits, "--extract-to", true, true, false)
              ->add_flag(splits, "--help", true, false, false);
    }
}
