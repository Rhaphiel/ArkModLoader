# ArkModLoader Repository Metrics Snapshot

> **AUTO-GENERATED** by `python tools/gen_repo_stats.py` — do not edit manually.
> Verified in CI and Tier-1 audits via `python tools/gen_repo_stats.py --check`.

## Architecture & SDK Surface

| Metric | Value | Source of Truth |
| :--- | :---: | :--- |
| Runtime single-source targets | **37** (6 infra, 28 kernel, 0 in-process ext, 3 composition) | `runtime/**/module.yaml` |
| Runtime kernel modules | **28** (0 in-process extensions) | `runtime/**/module.yaml` |
| Declared narrow service ports | **31** | `runtime/**/module.yaml` |
| Standalone C-ABI first-party extensions | **8** | `extensions/*/mod.json` |
| SDK IDL domains | **30** | `sdk/idl/manifest.yaml` |
| Converged C-ABI version | **v2.2** (`ArkHostAPI`: **18** bootstrap methods) | `sdk/idl/manifest.yaml` / `sdk/c_api/abi_v2.0.lock.json` |
| Public C-ABI headers / structs / enums | **28** / **139** / **21** | `sdk/c_api/*.h` |
| Unified IDL event catalog entries | **23** | `sdk/idl/*.yaml` |
| Declarative Lua SDK namespaces / functions | **49** / **846** | `sdk/idl/*.yaml` |
| Validated mod & extension manifests (`mod.json`) | **18** | `examples/`, `extensions/`, `mods_builtin/` |
| Formal JSON Schemas (Draft 2020-12) | **5** | `schemas/*.schema.json` |
| Non-proprietary binding fact snapshots | **5** | `bindings/profiles/*.facts.json` |

## Embedded Verified Binding Profiles

| Profile ID | Game Version | Symbols | VTable Slots | Struct Offsets | Code Patches |
| :--- | :--- | :---: | :---: | :---: | :---: |
| `android-arm64-74c3213a` | `6.x-baseline` | 203 | 169 | 355 | 4 |
| `android-arm64-831159a0` | `7.3.1` | 219 | 169 | 364 | 5 |
| `android-arm64-bddf7389` | `7.3.1c` | 220 | 169 | 364 | 6 |
| `ios-arm64-c2e0da47` | `6.15.0` | 203 | 169 | 355 | 4 |
| `ios-arm64-e0598f23` | `7.3.1` | 260 | 169 | 364 | 5 |

## Vendored Third-Party Libraries (`third_party/SBOM.json`)

| Library | Version | SPDX License | Tracked Files | Directory |
| :--- | :---: | :--- | :---: | :--- |
| **Lua** | `5.4.7` | `MIT` | 60 | `third_party/lua54/` |
| **miniz** | `3.1.2` | `MIT` | 4 | `third_party/miniz/` |
| **Monocypher** | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | 6 | `third_party/monocypher/` |
| **WebAssembly Micro Runtime** | `2.4.6` | `Apache-2.0 WITH LLVM-exception` | 110 | `third_party/wamr/` |

## Verification & Test Coverage

- **Per-test CTest registrations**: **262** across **23** suites
- **Python tooling tests (`tools/test_tools_suite.py`)**: **35**
- **libFuzzer untrusted-input targets**: **7** (`fuzz_aff, fuzz_amod_zip, fuzz_binding_profile, fuzz_ipc_jsonrpc, fuzz_json, fuzz_manifest, fuzz_wasm_module`)

| CTest Suite | Registered Tests |
| :--- | :---: |
| `UxLayoutSettings` | 5 |
| `api_extensions` | 16 |
| `audio_catalog` | 21 |
| `backup_restore` | 8 |
| `binding_profiles` | 16 |
| `configuration` | 5 |
| `core_hooks` | 15 |
| `extensions` | 10 |
| `gameplay_charts` | 12 |
| `hook_contracts` | 3 |
| `mod_isolation` | 21 |
| `mods_sandbox` | 31 |
| `ops_extensions` | 6 |
| `package_trust` | 9 |
| `runtime_contracts` | 24 |
| `sdk_audit` | 8 |
| `sdk_contracts` | 10 |
| `ui_ipc` | 13 |
| `wasm_host` | 4 |
| `webview` | 7 |
| `wp210` | 5 |
| `wp220` | 4 |
| `wp230` | 9 |

## Formal JSON Schemas (`schemas/`)

- [`schemas/binding_profile.schema.json`](../schemas/binding_profile.schema.json)
- [`schemas/mod.manifest.schema.json`](../schemas/mod.manifest.schema.json)
- [`schemas/runtime_module.schema.json`](../schemas/runtime_module.schema.json)
- [`schemas/sdk_idl.schema.json`](../schemas/sdk_idl.schema.json)
- [`schemas/vendor_sbom.schema.json`](../schemas/vendor_sbom.schema.json)
