# ArkModLoader Full Backup Archive Format (v1 / v2)

This document defines the portable full-backup ZIP format used by `HotReloadManager::export_full_backup()` and `HotReloadManager::restore_full_backup()` (`runtime/mod_discovery/full_backup.cpp`).

## 1. Scope & Allowed Archive Roots

Every backup archive is a standard ZIP file containing `ARK_BACKUP_MANIFEST.json` at the archive root plus zero or more payload files under these fixed roots:

| Archive Root / Path | Live Destination (Host-Configured) | Optional Flag in Manifest | Restore Semantics |
| :--- | :--- | :--- | :--- |
| `mods/` | `mods_root_dir` | *(always required as root)* | Replaces user mods; preserves local top-level dotfiles (`.metadata`, etc.) and protected `ark.mod_manager`. |
| `state/mods_state.dat` | `state_file_path` | `has_mods_state` | Replaces toggle/consent state; unbundled native opt-in is sanitized against local host policy before publication. |
| `config/settings.cfg` | `<base_files_dir>/settings.cfg` | `has_settings` | Replaces settings file when `has_settings == true`; absent flag retains local file. |
| `mod_data/` | `<base_files_dir>/mod_data` | `has_mod_data` | Replaces `mod_data/` when `has_mod_data == true`; absent flag retains local directory. |
| `profiles/` | `profiles_dir` (or `<base_files_dir>/profiles`) | `has_profiles` | Restores backup profiles and preserves non-conflicting local profiles. |

Paths outside these roots, absolute paths, `..` traversal segments, symlinks, and backslashes are rejected before any live directory is modified.

### Excluded Entries in `mods/`

The following paths are intentionally excluded by policy from unsigned full backups (never treated as collection errors):
- Top-level hidden entries starting with `.`
- Protected built-in manager `ark.mod_manager`
- Executable / native shared-library binaries (`.so`, `.dylib`, `.dll`, `.dex`, `.odex`, `.vdex`, `.apk`, `.jar`), which must be re-installed from signed `.amod` packages so Ed25519 attestations and `0400` private DCL staging remain bound to the device.

### Empty Directory Semantics

- `mods/`: an archive with `"mods": []` and no `mods/` files is a valid empty user-mod set and removes all non-protected user mods on restore.
- `mod_data/` and `profiles/`: empty directories on disk set `has_mod_data: false` / `has_profiles: false` (no files archived); optional v2 metadata may record empty directory counts without requiring placeholder entries.
- I/O errors (permission denied, unreadable files, disallowed symlinks) during directory traversal are **never** treated as empty directories: export aborts with an error and leaves any pre-existing archive untouched.

## 2. Manifest Schema

### v1 (`schema_version: 1`, Default Export)

```json
{
  "format": "ark_full_backup",
  "schema_version": 1,
  "created_at_utc": "2026-12-12T05:30:00Z",
  "loader_api": "1.2.0",
  "mods": ["demo.alpha", "demo.beta"],
  "has_mods_state": true,
  "has_settings": true,
  "has_mod_data": true,
  "has_profiles": true
}
```

### v2 (`schema_version: 2`, Per-File Integrity Inventory)

v2 retains all v1 fields and adds a mandatory `files` array enumerating every payload file in the archive (excluding `ARK_BACKUP_MANIFEST.json`), sorted lexicographically by `path`:

```json
{
  "format": "ark_full_backup",
  "schema_version": 2,
  "created_at_utc": "2026-12-12T05:30:00Z",
  "loader_api": "1.2.0",
  "mods": ["demo.alpha"],
  "has_mods_state": true,
  "has_settings": true,
  "has_mod_data": false,
  "has_profiles": true,
  "files": [
    {
      "path": "config/settings.cfg",
      "size": 128,
      "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    },
    {
      "path": "mods/demo.alpha/main.lua",
      "size": 42,
      "sha256": "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"
    },
    {
      "path": "mods/demo.alpha/mod.json",
      "size": 95,
      "sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    }
  ]
}
```

Each object in `files` must declare:
- `path`: normalized POSIX relative path under one of the allowed roots (`mods/...`, `state/mods_state.dat`, `config/settings.cfg`, `mod_data/...`, `profiles/...`); duplicates are rejected.
- `size`: exact uncompressed byte length (non-negative integer).
- `sha256`: 64-character lowercase hexadecimal RFC 6234 SHA-256 digest of the file bytes.

Optional v2 metadata fields (ignored by older strict checks if absent, preserved for diagnostics):
- `excluded_entries` (integer): count of policy-excluded entries skipped during export.
- `empty_directories` (integer): count of legitimately empty directories encountered during export.

## 3. Security Boundary

> **Important**: Per-file SHA-256 digests in v2 detect truncation, missing files, unexpected extra files, and storage/transfer corruption **before** the atomic live-directory swap begins. They do **not** authenticate a publisher or authorize native code execution.

## 4. Compatibility & Rollout Policy

1. **Compatible Reader First**: `restore_full_backup()` accepts both `schema_version: 1` and `schema_version: 2`, and rejects unknown future backup versions (`schema_version > 2`) as well as future inner `ARKDOC` document schemas (`settings.cfg` / `mods_state.dat` with `schema_version > 1`) with explicit version diagnostics before modifying any live file.
2. **v1 Default Writer Retained**: `export_full_backup()` defaults to `schema_version = 1` so users can still downgrade or restore backups on older 2.8.x/v1 builds. Callers can opt into v2 (`schema_version = 2`) for full per-file digest protection.
3. **Write Pause & Recovery Order**: During export and restore commit, `RuntimeHost` flushes dirty `ModStorageService` / `SettingsRegistry` state before snapshotting and pauses concurrent writes across the commit window. On any failure, write pause is automatically released and live files are rolled back via `.ark_restore/pending/plan.json`. User scripts are only reloaded after writes resume and locks are released.
