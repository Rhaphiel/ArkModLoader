# ADR-006: Runtime Compatibility Boundaries & Pre-3.0 Breaking-Change Gate

- **Status**: **Accepted (`2.9.0-beta`) — Defer C-ABI v3.0 Breaking Bump; Retain Frozen C-ABI v2.x & Lua SDK 1.x**
- **Date**: 2026-12-12
- **Related**: [`ADR-003`](ADR-003-lua-api-stability-policy.md), [`ADR-004`](ADR-004-layered-host-api-and-capabilities.md), [`ADR-005`](ADR-005-c-abi-v2-convergence-and-cpp-sdk.md), [`docs/MIGRATION_3_0.md`](../MIGRATION_3_0.md), [`docs/BACKUP_FORMAT.md`](../BACKUP_FORMAT.md), [`sdk/idl/manifest.yaml`](../../sdk/idl/manifest.yaml), [`sdk/c_api/abi_v2.0.lock.json`](../../sdk/c_api/abi_v2.0.lock.json)

## 1. Context

Following the `2.9.0-beta` stabilization cycle (C-ABI v2.2, per-mod Lua VMs, transactional full backup & v2 SHA-256 verification, pure-snapshot reload planning, platform/Lua lifecycle hardening, per-instance state isolation, offline wheel packaging, and lifecycle/catalog benchmarking), the project reached its pre-3.0 architectural evaluation gate.

Before authorizing any breaking C-ABI `v3.0`, `loader_api` `2.0`, or user-data migration window, four compatibility questions must be settled using concrete repository and caller evidence rather than speculative version numbering:

1. Are existing versioned ModBus service tables, additive structured results, and capability graphs already sufficient for upcoming runtime work?
2. Which legacy or deprecated surfaces have real callers or external compatibility obligations?
3. How are incompatible or unverified native binaries rejected before initialization, and what adapter/coexistence rules would apply if a breaking ABI were ever opened?
4. Do any user data formats require breaking changes, and how must older loaders behave when encountering future formats?

## 2. Independent Version Axes

Product releases do **not** automatically bump binary, script, manifest, or storage contracts. Each axis evolves independently:

| Compatibility Axis | Current Contract | Authoritative Source | Evolution Rule |
| :--- | :--- | :--- | :--- |
| Product release | `2.9.0-beta` | [`CMakeLists.txt`](../../CMakeLists.txt) | Minor bump for milestones, patch for fixes |
| Native C-ABI | `v2.2` (`ArkHostAPI` frozen at `v2.0`, 18 methods / 152 B; 30 versioned tables / 510 methods) | [`sdk/idl/manifest.yaml`](../../sdk/idl/manifest.yaml), [`abi_v2.0.lock.json`](../../sdk/c_api/abi_v2.0.lock.json) | Append-only minor bumps on layered/domain ModBus tables (`ADR-005`) |
| Lua / Loader API (`loader_api`) | `1.2.0` (46 namespaces, 767 functions) | [`core/include/ark/core/manifest.hpp`](../../core/include/ark/core/manifest.hpp) | Three-tier SemVer stability (`ADR-003`) |
| Mod Manifest (`mod.json`) | `manifest_version` `1`, `2`, `3` | [`schemas/mod.manifest.schema.json`](../../schemas/mod.manifest.schema.json), [`mod_scanner.cpp`](../../runtime/mod_discovery/mod_scanner.cpp) | Additive fields; unknown future `> 3` rejected without modifying files |
| Full Backup Archive | `schema_version` `1` (default write) & `2` (opt-in SHA-256) | [`docs/BACKUP_FORMAT.md`](../BACKUP_FORMAT.md), [`full_backup.cpp`](../../runtime/mod_discovery/full_backup.cpp) | Compatible reader first; default writer stays `v1` until rollback verified |
| Versioned Persistence (`ARKDOC`) | Envelope `ark_doc: 1`, payload `schema_version: 1` | [`atomic_document_store.cpp`](../../runtime/data/atomic_document_store.cpp) | IEEE CRC-32 envelope; future `schema_version > 1` returns `UnsupportedSchema` without overwriting |
| Binding Profile | Schema `v3.1` (reads `v2`/`v3` external profiles) | [`schemas/binding_profile.schema.json`](../../schemas/binding_profile.schema.json) | Additive optional metadata sections (e.g. `network_environment`) |

## 3. Evaluation of the Four Pre-3.0 Questions

### 3.1 Are Versioned Service Tables & Additive Surfaces Sufficient?

**Yes.** Empirical review of the `2.9.0-beta` changes shows every runtime improvement landed cleanly without breaking `ArkHostAPI` v2.0 or `loader_api` 1.x:

- New host capabilities can be published as independent ModBus tables under `"ark"` (e.g. `ark:json` in `2.8.0-beta`) or appended to existing versioned domain tables with a minor bump (`v2.1` → `v2.2`), checked mechanically by [`tools/check_c_abi.py`](../../tools/check_c_abi.py) and [`tools/audit_runtime_ast.py`](../../tools/audit_runtime_ast.py).
- Richer operation outcomes (saved vs activated vs quarantined vs requires-restart) are carried internally in `ReloadSummary` / `SingleReloadResult` and projected onto Lua without disturbing existing `(bool, err)` positional return contracts (`sdk/idl/core.yaml`).
- New persistence features (Backup `v2` per-file SHA-256 inventory) were introduced via optional `schema_version` parameters while keeping existing IDL-generated bindings and default `v1` exports 100% compatible.

**Consequence**: There is currently **no justified engineering reason** to incur a breaking C-ABI `v3.0` or `loader_api` `2.0` ecosystem split.

### 3.2 Audit of Legacy & Deprecated Surfaces

Repository-wide symbol absence is insufficient proof of safe deletion whenever a surface is part of a public header, IDL lock, manifest parser, or standalone library boundary. Current inventory:

| Surface | Location | Evidence of Current / External Usage | 2.x Policy | Earliest Removal |
| :--- | :--- | :--- | :--- | :--- |
| `ArkHostLuaBridgeAPI::register_lua_scene_role` & `unregister_lua_scene_role` | [`sdk/idl/host_lua_bridge.yaml`](../../sdk/idl/host_lua_bridge.yaml), [`ark_host_lua_bridge_api.h`](../../sdk/c_api/ark_host_lua_bridge_api.h) | Fixed `false` since `2.3.0`; locked in `abi_v2.0.lock.json` struct layout | Keep frozen as documented no-op slots; never reuse or shift offsets | Only if C-ABI `v3.0` is formally opened |
| `ark.anim.*` (15 Lua functions) | [`sdk/idl/live_art.yaml`](../../sdk/idl/live_art.yaml) | Public `1.x` legacy alias for `ark.live_art.*`; covered by `ADR-003` deprecation promise | Keep working with one-time per-`(mod_id, api)` warning and `---@deprecated` stub | `loader_api` `2.0.0` |
| `ArkLoader::early_init(discovered_mods, ...)` | [`core/loader/src/loader.cpp`](../../core/loader/src/loader.cpp) | `RuntimeHost` passes `{}` (single discovery in `HotReloadManager`), while standalone core tests (`test_hooks.cpp`) and potential direct `ark_loader` embedders still invoke the parameter | Retain parameter and default `{}` behavior; do not run duplicate discovery inside `RuntimeHost` | Only after explicit `ark_loader` embedder deprecation window |
| Manifest `v1`/`v2`, `entry` alias, missing `version` (`0.1.0` fallback) | [`mod_scanner.cpp`](../../runtime/mod_discovery/mod_scanner.cpp), [`validate_schemas.py`](../../tools/validate_schemas.py) | Shared across 14 parity fixtures (`tests/fixtures/manifest_cases.json`) and legacy Lua examples | Runtime keeps `v1`/`v2` & `entry` compatibility; `ark verify`/`pack` enforce explicit `version` and `.amod` requires `v2+` + `loader_api` | `loader_api` `2.0.0` or Manifest `v4` deprecation cycle |
| Backup `v1` export format | [`full_backup.cpp`](../../runtime/mod_discovery/full_backup.cpp) | Needed for downgrade/rollback compatibility with `2.8.x` builds | Keep `v1` as default export; offer opt-in `v2` SHA-256 export; reader accepts `v1` and `v2` | Switch default write to `v2` only after mobile rollback drills pass; keep `v1` read across `2.x` |
| `AtomicDocumentStore` `LegacyFormat` plaintext fallback | [`atomic_document_store.cpp`](../../runtime/data/atomic_document_store.cpp) | Reads pre-envelope plaintext `settings.cfg` / `mods_state.dat` / isolator lists | Keep read-only upgrade path into `ARKDOC` v1 | Re-evaluate only if a major storage migration is opened |

### 3.3 Native Binary Pre-Init Verification & Future Coexistence Policy

Unverified or ABI-incompatible native binaries **must never execute `ark_mod_init()`**:

1. **Mandatory Pre-Init Gate (Enforced in `2.9.0-beta`)**:
   - All native extension loaders (`RuntimeHost::load_first_party_extensions`, `HotReloadManager` third-party pre-flight, [`android_native_plugins.cpp`](../../platforms/android/android_native_plugins.cpp), and [`ios_native_plugins.mm`](../../platforms/ios/ios_native_plugins.mm)) share [`native_extension_lifecycle.hpp`](../../runtime/host/base/include/host/native_extension_lifecycle.hpp).
   - Every native binary must export `ark_mod_min_api_version`, `ark_mod_init`, and `ark_mod_shutdown`. Missing `ark_mod_min_api_version` is rejected before `ark_mod_init`, reporting the host's actual ABI version.
   - `verify_loaded_extension_abi()` enforces `required_major == host_major`, `required_minor <= host_minor`, and `required_packed <= manifest.abi_min_packed`. On mismatch, it emits **both** the required ABI and the actual host ABI (`host ABI 2.2`), closes the library handle, and records the extension as degraded in `CapabilityGraph`.
2. **Coexistence Rules If C-ABI `v3.0` Is Ever Approved**:
   - Preserve [`sdk/c_api/abi_v2.0.lock.json`](../../sdk/c_api/abi_v2.0.lock.json) unmodified and introduce a separate `sdk/c_api/abi_v3.0.lock.json`; never silence lock failures by editing the v2 lock.
   - Select entry points and table layouts strictly by negotiated ABI major version — **never** cast a v2 table pointer to a v3 layout (or vice versa).
   - Decide explicitly between a bounded, tested v2 compatibility adapter (with published EOL date and old-header binary test fixtures) or clean pre-init rejection requiring recompilation.

### 3.4 User Data Format & Future-Format Preservation Policy

1. **Default Reuse**: All `2.x` releases reuse existing `ARKDOC` v1 envelopes (`settings.cfg`, `mods_state.dat`, mod KV storage, quarantine/isolator ledgers) and keep Backup `v1` readable/writable.
2. **Read-Before-Default-Write**: Any new format (such as Backup `v2`) ships reader + opt-in writer first, while keeping the previous writer as default until upgrade, interrupted-upgrade, and rollback drills are validated.
3. **Fail-Closed Future-Format Preservation**:
   - Backup archives with `schema_version > 2` are rejected during staging with `"Unsupported future backup schema_version <N> (supported: 1..2); original files retained"`.
   - Inner versioned documents (`settings.cfg`, `mods_state.dat`) with `schema_version > 1` return `DocumentLoadStatus::UnsupportedSchema` (`"Document schema_version <N> exceeds supported version 1"`) and abort restore before live directory swap.
   - Manifests with `manifest_version > 3` are rejected without rewriting user files.
4. **Cross-Device Security Boundary**: Unsigned backups never archive native binaries, sanitize `allow_unbundled_native_extensions` against local host policy prior to commit, and clear stale local `private_files_dir` attestations for restored mod IDs.

## 4. Decision & Re-Entry Trigger for 3.0.0

1. **Decision**: **Do not open C-ABI `v3.0` or `loader_api` `2.0` at this time.** Continue product evolution on the `2.x` line (`2.9.0-beta` → `2.9.x` / `2.10.x`) under frozen C-ABI `v2.2` and `loader_api` `1.2.0`.
2. **Required Gates Before Reconsidering 3.0.0**:
   - Complete Linux CI Sanitizer verification (`ASan/UBSan`, `TSan`, read-only `installed_cli`).
   - Complete Android and iOS real-device verification (backup interruption/storage exhaustion, manager UI prompts, and real frame latency).
   - Document at least one concrete runtime or security requirement that **cannot** be satisfied via an additive ModBus table, minor ABI bump, or `loader_api` `1.x` extension.
   - Update [`docs/MIGRATION_3_0.md`](../MIGRATION_3_0.md) with exact old/new signatures, old-header compiled binary compatibility tests, and reversible user-data migration drills before proposing any breaking IDL change.

## 5. Consequences

- Existing Lua mods (`^1.0.0` / `^1.2.0`), Wasm mods, and C-ABI `v2.0`–`v2.2` native extensions continue running with zero forced rewrites or recompilations.
- Pre-init ABI enforcement and future-format preservation guarantees are active and regression-tested today (`test_native_extension_pre_init_abi_rejection`, `test_backup_upgrade_rollback_future_doc_and_attestation_drill`), reducing migration risk whenever a future major boundary is eventually needed.
