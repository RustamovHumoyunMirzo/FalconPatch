# Splits Command

`fpatch splits` detects, classifies, validates, and manages Android App Bundle
split APKs. Modern apps - especially games - ship as a split set (a base APK
plus per-ABI, per-density, and per-language config splits, and optional feature
modules) rather than a single APK, and store mirrors often repack that set
inside a container. This command finds the real members wherever they live so
you can inject into the right ones without guessing.

```powershell
fpatch splits --source <app.apk|dir|app.xapk|app.apks>
```

## What it accepts

`--source` can be any of:

| Source | Handling |
| --- | --- |
| a single `.apk` | inspected and classified on its own |
| a directory | every `.apk` in it is treated as a member |
| `.xapk` / `.apks` / `.apkm` / `.zip` | inner `.apk` members are extracted and classified |
| an installer **stub** | a stub APK whose `assets/app.zip` holds the real splits is unwrapped automatically |

The stub case is common on mirror sites: the downloaded `.apk` is only a loader
whose `assets/app.zip` contains `base.apk` plus the `config.*` splits. `splits`
recurses into it transparently.

## Report

```text
Bundle
  Source: shadow-fight-3.apk
  Container: installer stub (assets/app.zip)
  Package: com.nekki.shadowfight3
  Version code: 19225
  Members: 3
  Coherent: yes
  ABIs: arm64-v8a, armeabi-v7a
  Languages: none
  Densities: none

Members
  config.arm64_v8a.apk         abi        arm64-v8a
  config.armeabi_v7a.apk       abi        armeabi-v7a
  base.apk                     base       base            <- base
```

Each member's **role** is read from its manifest `split` attribute and native
layout:

| Role | Meaning |
| --- | --- |
| `base` | the install anchor (empty split name); exactly one is expected |
| `abi` | a `config.<abi>` split carrying `lib/<abi>/` native code |
| `density` | a `config.<dpi>` resources split |
| `language` | a `config.<lang>` resources split |
| `feature` | a dynamic feature module |

**Coherence** checks that every member shares one package and that exactly one
base is present; a mismatch (mixed packages, no base, or several bases) is
reported so you do not inject into an inconsistent set.

## Selecting and extracting a set

Injection normally needs only the base plus the config split matching the device
ABI. Select it and copy the chosen members to a working directory:

```powershell
fpatch splits --source game.xapk --abi arm64-v8a --extract-to build/game-splits
```

- `--abi <abi>` keeps only that ABI's config split (plus the base and any feature
  modules). Omit it to select every ABI.
- `--language <lang>` additionally keeps that language split.
- `--extract-to <dir>` writes the selected members to real files - required when
  the members live inside a container, since the command's own extraction is
  temporary and removed on exit.

The command then prints a ready-to-run injection using the materialized files:

```text
Ready-to-run injection
  fpatch inject --source "build/game-splits/base.apk" \
                --split "build/game-splits/config.arm64_v8a.apk"
```

Hand that straight to [`fpatch inject`](inject.md), which patches the base,
strips stale signatures from each split, aligns every output, and signs the
whole set with one key so it installs together.

## Relationship to inspect

[`fpatch inspect`](inspect.md) now reports a **Packaging** section for any APK:
its split role, or whether it is a bundle container / installer stub, with a tip
to run `fpatch splits`. Use `inspect` for one APK's internals and `splits` for
the structure of the whole set.

---

[< Inspect Command](inspect.md) | [Inject Command >](inject.md)
