<div align="center">

[简体中文](README.md) | **English**

# ArkModLoader

Cross-version in-process Mod Loader & Dual-End SDK Framework for Arcaea (Cocos2d-x 3.12 + FMOD)

Notice: This project is collaboratively built by Gemini 4 Neon, GPT-6.2 Sol/Astra, and Claude opus 5.5.  
There may be inaccurate descriptions, bugs, unused code, or AI hallucinations — contributions and improvements are welcome!

[![Status](https://img.shields.io/badge/status-beta-3b82f6.svg)](#safety-guidelines--disclaimer)
[![Version](https://img.shields.io/badge/version-3.2.0--beta-6366f1.svg)](#version--platform-support)
[![Platform](https://img.shields.io/badge/platform-Android%20arm64--v8a%20%7C%20iOS%20arm64%20(Beta)-3b82f6.svg)](#version--platform-support)
[![C++20](https://img.shields.io/badge/C%2B%2B-20%20%7C%20C11-00599C.svg)](#build--verification)
[![Lua](https://img.shields.io/badge/Lua-5.4.7-2C2D72.svg)](#4-dual-sdk--sandbox-runtime-sdk--runtimescript_host--runtimewasm_host)
[![WAMR](https://img.shields.io/badge/Wasm-WAMR%202.4.6-654FF0.svg)](#4-dual-sdk--sandbox-runtime-sdk--runtimescript_host--runtimewasm_host)
[![Wiki](https://img.shields.io/badge/Wiki-GitHub%20Pages-7c5cff.svg)](https://yueliforever.github.io/ArkModLoader/)

[Online Wiki (ZH)](https://yueliforever.github.io/ArkModLoader/) · [API Reference](docs/API_REFERENCE.md) · [Mod Author Guide](docs/MOD_AUTHOR_GUIDE.md) · [Example Mods](#example-mods) · [Changelog](CHANGELOG.md)

</div>

---

## Table of Contents

- [Safety Guidelines & Disclaimer](#safety-guidelines--disclaimer)
- [Overview](#overview)
- [Feature Overview](#feature-overview)
- [Version & Platform Support](#version--platform-support)
- [Architecture & Implementation](#architecture--implementation)
  - [Layered Dependency Structure](#layered-dependency-structure)
  - [1. Core Primitives & Hooking (`core/`)](#1-core-primitives--hooking-core)
  - [2. Multi-Version Binary Adaptation (`bindings/`)](#2-multi-version-binary-adaptation-bindings)
  - [3. Modular Runtime Host (`runtime/`)](#3-modular-runtime-host-runtime)
  - [4. Dual SDK & Sandbox Runtime (`sdk/` + `runtime/script_host/` + `runtime/wasm_host/`)](#4-dual-sdk--sandbox-runtime-sdk--runtimescript_host--runtimewasm_host)
  - [5. First-Party Extensions & Built-in Mod Manager (`extensions/` + `mods_builtin/`)](#5-first-party-extensions--built-in-mod-manager-extensions--mods_builtin)
- [Example Mods](#example-mods)
- [Repository Layout](#repository-layout)
- [Build & Verification](#build--verification)
- [Online Web Wiki & Local Preview](#online-web-wiki--local-preview)
- [Documentation Index](#documentation-index)
- [Third-Party Dependencies](#third-party-dependencies)

---

## Safety Guidelines & Disclaimer

> Current development version: **`3.2.0-beta`** (Native Offline WebView UI subsystem + Android `arm64-v8a` primary + initial practical **iOS `arm64`** usability). See the compatibility matrix below for platform coverage and verification status.

1. This project is strictly intended for technical research, offline custom gameplay experimentation, and educational use, and has **no official affiliation with lowiro**.
2. This project **does not provide** any bypass for official paid packs, partners, stories, stamina, or DRM / IAP verification, and by design blocks gameplay modifications (chart edits, speed changes, custom songs, etc.) from submitting scores to official servers (`*.lowiro.com`).
3. Sandbox and online isolation rules are still evolving and may contain edge cases or incomplete coverage. **Do not use important official accounts** when testing gameplay-modifying mods; you assume all account and data risks.
4. This repository **contains no** proprietary game binaries (`libcocos2dcpp.so` / `Arc-mobile`), APK / IPA installers, or official game assets.

---

## Overview

**ArkModLoader** is an experimental in-process Mod Loader and Dual-End SDK framework targeting **Arcaea** (built on Cocos2d-x 3.12, Cocos Studio `.csb`, FMOD, and Gettext `.mo`).

- **Android `arm64-v8a`**: Primary testing platform (non-root repackaging injection, shared **AOT Static Bridge ABI v2** with 16KB-aligned RX/RW ELF segments, `--auto-adapt` profile relocation at patch time, `--no-assets` stripping option, and opt-in Ed25519-signed **`0400` read-only private DCL**).
- **iOS `arm64` (Beta — Initial Usability)**: Non-jailbroken W^X-safe architecture featuring **AOT Static Bridge ABI v2** (`__ARK_TEXT` RX + `__ARK_DATA` RW with offline static vtable dispatch for iOS 17–27+ hardware TPRO `__DATA_CONST`), full **static FMOD C++ & `AudioProviderFMODiOS`** audio control, `CS_DEBUGGED` adaptive runtime probing, and both native macOS AppleClang and Windows/Linux Clang + `ld64.lld` cross-compilation. Defaults to monolithic single-binary aggregation (`ARK_MONOLITHIC_BUNDLE=ON`) for minimal sideload signing overhead, or `-DARK_MONOLITHIC_BUNDLE=OFF` for 8 standalone extension `.dylib`s; inject decrypted `.ipa` packages directly via `ark_patcher.py patch-ipa` or the portable Windows **ArkPatcher** GUI.

ArkModLoader decouples version-specific game offsets, hooking, sandboxing, and mod logic to run **Lua 5.4.7 script mods**, **pure-interpreter WebAssembly (WAMR 2.4.6) mods** (including `Lua + Wasm` hybrid calls — see [Wasm Mod Guide](docs/WASM_MODS.md)), and **C11 / C++20 native mods**:

- **ArkBind Declarations & Version Binding Profiles (`BindingProfile` Schema v3.1)**: Single-source `bindings/arkbind/*.arkbind` generates `bindings/generated/`, while version-dependent RVAs, vtable slots, struct offsets, and `network_environment` metadata live in `bindings/profiles/*.profile.json` (Schema v3.1 built-in; external Schema v2/v3 profiles remain compatible). Profiles match by Android GNU Build-ID or iOS Mach-O `LC_UUID` with 16-byte entry prologue verification, gracefully degrading individual capabilities on mismatch.
- **Sandbox & Official Server Isolation**: Classifies mods by risk tier (`VIS` / `HELP` / `FIX` / `FUN` / `HACK` / `EDIT`) and explicit permissions, restricting sensitive capabilities and latching `NOT SAVED` whenever official domains (`*.lowiro.com`) or gameplay modifiers are active, while preserving offline and community server workflows.
- **Single-Source Dual-End SDK IDL**: `sdk/idl/*.yaml` (30 contract domains) generates Lua bindings, C-ABI v2.2 headers (strictly backward-compatible with v2.0), the C++20 header-only wrapper (`ark_sdk.hpp`), Wasm Guest SDK, LuaLS type stubs (`ark.meta.lua`), and API docs in sync.

---

## Feature Overview

> Note: The table below summarizes capabilities implemented and wired into host unit tests; real-device coverage across additional game versions continues to expand.

| Domain | Summary |
| :--- | :--- |
| **UI, WebView & Graphics** | **Native Offline WebView UI Subsystem (`ark.webview` / `ArkWebViewAPI`: strict zero-network CSP sandbox, `ark-mod://` & `/_ark/vfs/` controlled media routing, async JSON-RPC bridge, WebView declarative settings renderer, custom/hybrid scenes & `ark preview-web` desktop preview)**; managed Cocos2d-x node ops, `ark.node-ids`, `AxisLayout` / `AnchorLayout` + Safe Area, per-mod `ark.ui.fields`, `.csb` patching, vector `DrawNode`, dynamic GLSL shaders, `.plist` sprite atlases, 64 MiB soft VRAM LRU governance, and 120Hz frame-budget telemetry |
| **Gameplay & Charts** | Per-note judgement events with `delta_ms`/UR telemetry, 4-stage chart compilation hooks, `AffDocument` AST read/write, custom note pipeline, eligibility snapshots, confirmable pause preview transactions, strict A/B loop truncation, and `0.25×–2.50×` dual-stage pitch-preserving playback rate |
| **First-Party Extensions** | **8 independent C-ABI extensions**: Presentation (`live_art`, `world`, `partners`, `story`), Play (`modes`, `replay`), and optional Network Ops (`diagnostics`, `updater`) — all communicating strictly via public C-ABI, individually selectable in ArkPatcher or statically aggregated via `ARK_MONOLITHIC_BUNDLE` |
| **Audio, Catalog & VFS** | Priority & `<mod_id>/...` scoped non-blocking VFS overlays (asset provenance `describe_asset` + scoped `FileUtils`/`TextureCache` invalidation `invalidate_scope`), authorized store watching (`watch_store`), theme `TextureCache` purge & 4K/6K track/judgeline sync (`ark.theme.restore`), atomic catalog transactions/patch/undo (`ark.catalog` + `ark_stdlib.data`), parser takeover / Unified IR / managed objects (`ark.parser` / `ark.object` + `ark_stdlib.parser_kit`), manager-scoped CJK font, and Android + iOS 7.3.1 FMOD BGM/SFX control |
| **WebAssembly Sandbox** | Embedded pure-interpreter **WAMR 2.4.6** (zero JIT/AOT/RWX on both platforms), 2,000,000-instruction per-call fuel budget, per-mod 16 MiB / process 64 MiB linear memory caps, IDL-generated Host Imports, `ark.wasm.call` Lua↔Wasm binary bridge, and `ark new/build/pack/dev` toolchain |
| **Script Isolation & Platform Security** | Dedicated Lua VM per user mod (16 MiB default / 32 MiB opt-in / 80 MiB user pool; dedicated 16 MiB VM for built-in manager), sandboxed `require()`, 500K-instruction watchdog, 3-second native startup escape hatch & `CrashGuard` Safe Mode, transactional installs & full backup/restore (optional v2 per-file SHA-256 + write-pause consistency), mandatory `ark_mod_min_api_version` ABI gating, opt-in Android Ed25519-signed `0400` read-only DCL, and iOS `csops(CS_DEBUGGED)` adaptive probing with zero RWX |
| **Controlled Reflection & Stdlib** | Allowlist-driven `ark.reflect` engine reflection & Shadow VTable hooks (`engine_reflect` permission; mutations/hooks lock offline sandbox + irreversible `NOT SAVED` + `*.lowiro.com` block), embedded read-only `ark_stdlib` (**9 modules**, incl. `text_edits`, `data`, `parser_kit`), Event v2, and synchronous `ark.dispatch` RPC |
| **Built-in Tools & GUI Patcher** | Modular built-in Mod Manager (`ark.mod_manager` **v1.2.1**, synced with loader, auto Simplified/Traditional Chinese switching, hides no-config extensions by default, one-tap backup/restore, 120Hz perf overlay, node tree inspector & toolbox), portable Windows **ArkPatcher GUI** (local Release ZIP/dir import & visual 8-extension selection), unified `ark` CLI, paired loopback `ark dev --watch`, VS Code Lua DAP debugger, and redacted Diagnostic ZIP v2 |

---

## Version & Platform Support

### Platform Matrix

| Platform / Arch | Status | Details |
| :--- | :---: | :--- |
| **Android `arm64-v8a`** | Active Beta | Primary development & real-device target; 16KB page-aligned builds, VTable + zero-RWX two-stage W^X trampolines + **ELF AOT Static Bridge ABI v2** + opt-in Ed25519-signed **`0400` read-only private DCL** |
| **iOS `arm64`** | **Beta (Initial Usability)** | Full Mach-O / W^X-safe VTable hooks + **AOT Static Bridge ABI v2 (`__ARK_TEXT` RX + `__ARK_DATA` RW, `inline=84 / gates=6 / imm=3 / vtable=632`)** + **static FMOD C++ / `AudioProviderFMODiOS` audio engine** + `CS_DEBUGGED` adaptive probing / UIKit / `NSURLSession` / monolithic multi-extension IPA packaging (`ARK_MONOLITHIC_BUNDLE=ON`). Verified on vPhone iOS 27.0.1 with Arcaea `7.3.1` across all 8 extensions, Practice mode speed/A–B loop, Custom Chart Importer, calibration sandbox, themes, and gameplay modifiers |
| **Windows / Linux / macOS (Host)** | Unit Tests Only | Offline host CTest suite, Clang ASan/UBSan, static/AST audits, and 7 libFuzzer targets (does not run the game) |

### Built-in Binding Profiles (Android & iOS, Schema v3.1)

At startup, the loader reads the Android `libcocos2dcpp.so` GNU Build-ID or iOS `Arc-mobile` Mach-O `LC_UUID` and matches against built-in **Schema v3.1** profiles (`bindings/profiles/*.profile.json`, carrying ArkBind vtable lengths, field type signatures, AOT bridge requirements, and `network_environment` metadata; external Schema v2/v3 profiles remain supported):

| Profile ID | Arcaea Version | Platform | Enabled / Total Symbols | VTable Slots | Struct Offsets | Code Patches |
| :--- | :--- | :--- | :---: | :---: | :---: | :---: |
| `android-arm64-74c3213a` | `6.x` baseline (incl. 6.15.0) | Android `arm64-v8a` | 203 / 203 | 169 | 355 | 4 / 4 |
| `android-arm64-831159a0` | `7.3.1` International | Android `arm64-v8a` | 219 / 219 | 169 | 364 | 5 / 5 |
| `android-arm64-bddf7389` | `7.3.1c` CN | Android `arm64-v8a` | 220 / 220 | 169 | 364 | 6 / 6 |
| `ios-arm64-c2e0da47` | `6.15.0` | iOS `arm64` (Mach-O) | 203 (VTable mode) | 169 | 355 | 4 (VTable mode) |
| `ios-arm64-e0598f23` | `7.3.1` | iOS `arm64` (Mach-O) | **258 / 260 (incl. 41 FMOD / AudioProvider static symbols, AOT Static Bridge)** | 169 | 364 | **5 (AOT-gated)** |

> **Cross-Platform AOT Static Bridge ABI v2**: Offline instrumentation on both platforms shares `core/include/ark/core/aot_static_bridge.hpp` and `tools/patcher/aot_bridge_emitter.py`:
> - **Android ELF**: `ark_patcher.py patch --aot-bridge auto|on|off` (default `on`) appends 16KB-aligned RX + RW `PT_LOAD` segments and a `PT_NOTE` (`NT_ARK_BRIDGE` / `"ARK\0"`) descriptor to `libcocos2dcpp.so` via `elf_aot_bridge.py` with zero runtime executable-page writes; passing `off` falls back to VTable-only mode.
> - **iOS Mach-O**: Handles Apple ARM64 `libc++` alternate string layout (`_LIBCPP_ABI_ALTERNATE_STRING_LAYOUT`), 32-byte `std::function` (`__f_` at `+0x18`), Apple non-unique RTTI bit 63, and `GLViewImpl` `+1` vtable shift (`getEAGLView()`). `ark_patcher.py patch-ipa` appends 16KB-aligned `__ARK_TEXT` (`r-x`) and `__ARK_DATA` (`rw-`) segments pre-wiring **84 inline stubs** (including 5 `AudioProviderFMODiOS` lifecycle hooks), **6 gated patches**, **3 dynamic immediate slots**, and **632 offline static vtable dispatch stubs** for iOS 17–27+ hardware TPRO read-only `__DATA_CONST` (zero runtime code patching, zero RWX pages, zero dyld rebase edits). Combined with 28 static FMOD C++ and 13 `AudioProviderFMODiOS` bindings, iOS 7.3.1 supports speed/pitch control, A–B loop seek/rebuild, waveform extraction, and ArcTap SFX overrides.

> **External Profile Overrides**: To adapt newer game versions, see [`docs/GAME_VERSION_UPGRADE_SOP.md`](docs/GAME_VERSION_UPGRADE_SOP.md), run `tools/upgrade_game_version.py` (ELF64 & Mach-O ARM64), review the profile, and drop `*.profile.json` into `<base_files_dir>/profiles/` (on iOS: Files app → *On My iPhone → AMLoader → ArkModLoader → profiles/*). Inspect active bindings at runtime via `ark.registry.host_profile()`.

---

## Architecture & Implementation

### Layered Dependency Structure

Repository layering is enforced by static & Clang AST audits (`tools/audit_sdk_static.py`, `tools/audit_runtime_ast.py`):

```mermaid
flowchart TB
    subgraph Mods["Mods & Extensions"]
        LuaMods["Lua 5.4.7 / Wasm Mods<br/>(examples/ & user mods/)"]
        BuiltinUI["Built-in Mod Manager<br/>(mods_builtin/ark.mod_manager v1.2.1)"]
        FirstPartyExt["8 First-Party C-ABI Extensions<br/>(presentation: 4 · play: 2 · ops: 2)"]
        NativeMods["Third-Party C++20 Native Mods<br/>(sdk/cpp + sdk/c_api only)"]
    end

    subgraph DualSDK["Dual SDK & Projection (IDL: sdk/idl/*.yaml · 30 Domains)"]
        LuaProj["ark_lua_projection<br/>49 Namespaces / 846 Lua APIs"]
        ScriptHost["LuaScriptHost (Lua 5.4.7) + WasmHostService (WAMR 2.4.6)<br/>Isolated _ENV · Read-only Proxies · Instruction Fuel · 0 RWX"]
        CAbi["C-ABI v2.2 (sdk/c_api/) + ark_sdk_cpp<br/>31 Interface Tables (528 C Functions)"]
    end

    subgraph Runtime["Modular Runtime Host (runtime/)"]
        Host["RuntimeHost · ModuleRegistry (DAG)<br/>MainThreadDispatcher · TypedEventBus · CapabilityGraph"]
        Services["3-Tier Domain Governance (mechanism / game_adaptation / composition)<br/>28 Core Services · 31 Narrow Interface Ports"]
    end

    subgraph Adaptation["Arcaea Version Adaptation (bindings/)"]
        Bindings["ark_arcaea_bindings<br/>ArkBind · Schema v3.1 BindingProfile · ResolvedBindings · Native Views"]
    end

    subgraph Core["Core Libraries (core/)"]
        Loader["ark_loader<br/>ArkLoader · HostApiExporter · CodePatchService · SceneHandleTable"]
        Fabric["ark_fabric<br/>RttiResolver · SignatureResolver · Arm64Trampoline · NativeHookRegistry · VFS · ModBus · Crypto · CrashBreadcrumb"]
    end

    subgraph Game["Host Game Process (Arcaea / Cocos2d-x 3.12 + FMOD)"]
        Engine["Android libcocos2dcpp.so / iOS Arc-mobile"]
    end

    LuaMods & BuiltinUI --> ScriptHost
    FirstPartyExt & NativeMods --> CAbi
    ScriptHost <--> LuaProj
    LuaProj --> Services
    CAbi --> Host
    Host <--> Services
    Services --> Bindings
    Services --> Loader
    Bindings --> Fabric
    Loader --> Fabric
    Fabric --> Engine
```

### 1. Core Primitives & Hooking (`core/`)

- **`ark_fabric`**: Itanium RTTI & vtable resolver (`RttiResolver`, supporting Android ELF64 & iOS Mach-O with Apple bit-63 masking), 16-byte prologue verifier (`SignatureResolver`), hook registry & AArch64 trampoline builder (`NativeHookRegistry` / `Arm64TrampolineBuilder`), non-blocking UTF-8 `VirtualFileSystem`, versioned `ModBus`, embedded `Monocypher 4.0.3` (Ed25519 + SHA-512), and lock-free `CrashBreadcrumb` with 4-state atomic leases.
- **`ark_loader`**: Exports host APIs (`ark:json`, `ark:shadow_vtable` v1.2, `ark:binding_meta`, `ark:hook` v1.1, `ark:binding` v1.1), manages `SceneHandleTable`, native mod lifecycles, `CodePatchService`, and unified AOT Static Bridge ABI v2 (`core/include/ark/core/aot_static_bridge.hpp`).

### 2. Multi-Version Binary Adaptation (`bindings/`)

- **ArkBind Code Generation (`bindings/arkbind/*.arkbind`)**: Generates layouts, typed native views, reflection descriptors, profile key manifests, and `aot_bridge_manifest.generated.json` via `python tools/arkbind_codegen.py`.
- **Zero Raw Offsets in Business Code**: `runtime/` and `extensions/` enable `ARK_RUNTIME_FORBID_RAW_BINDING_OFFSETS`, consuming `ResolvedBindings` and typed `bindings/game/views/`.
- **Host String Bridge (`GameStdString`)**: Automatically switches between Android standard libc++ and Apple alternate libc++ string layouts.

### 3. Modular Runtime Host (`runtime/`)

- **3-Tier Domain Governance (`runtime/**/module.yaml`)**: 37 build targets (6 infrastructure libs incl. `wasm_host`, 28 core service modules incl. `webview_service`, 3 composition layers) with **31 narrow `I*Port` interfaces** (incl. `IWebViewPort`, `ILiveChartPort`, `IGameplaySandboxPort`, `IParserExtensionPort`, `IUiTreePort`). `tools/gen_module_topology.py` enforces that `mechanism` targets never depend on `ark_arcaea_bindings`.
- **Staged Boot (`Boot-0` / `Boot-1` / `Boot-2`)**: Interrupted backup/install recovery & CrashGuard Safe Mode check → DAG core initialization & `CapabilityGraph` evaluation → first-party extensions & user mods loading → `mark_boot_stable()`.
- **GL Main-Thread Discipline**: All Cocos2d-x scene/node operations run strictly on the GL main thread via `MainThreadDispatcher`.

### 4. Dual SDK & Sandbox Runtime (`sdk/` + `runtime/script_host/` + `runtime/wasm_host/`)

- **Single-Source IDL (`sdk/idl/*.yaml`)**: 30 domains defining **49 Lua namespaces / 846 functions / 17 root constants**, Wasm Host Imports, **C-ABI v2.2 (31 tables / 528 C functions / 21 enums, incl. `ArkWebViewAPI` v1.0, `ArkPlatformBridgeAPI` v1.5, `ArkDiagnosticsAPI` v1.1, and `ArkRuntimeServicesAPI` v1.8)**, and **23 domain events**. Run `python tools/sdk_idl.py` to regenerate all artifacts.
- **Lua 5.4.7 & WAMR 2.4.6**: Pure ANSI C Lua 5.4.7 (isolated VM per mod, sandboxed `require()`, read-only `ark.*` proxies & 9 embedded `ark_stdlib` modules, 500K instruction watchdog) paired with pure-interpreter WAMR 2.4.6 (0 JIT/AOT/RWX, 2M fuel cap, 16 MiB per-mod / 64 MiB process linear memory cap).

### 5. First-Party Extensions & Built-in Mod Manager (`extensions/` + `mods_builtin/`)

- **8 Standalone C-ABI First-Party Extensions**:
  - **Presentation**: `ark.live_art`, `ark.world`, `ark.partners`, `ark.story`
  - **Play**: `ark.modes` (Autoplay, Mirror, Random, S-Random, Sky Flip, Sudden+, Hidden+, Courses), `ark.replay` (`.arkrep` v2 faithful replay, Ghost comparison, partner/gauge reconstruction)
  - **Optional Network Ops**: `ark.diagnostics` (dual-session crash/log collection, local export, 128 KiB resumable HTTPS upload), `ark.updater` (Ed25519-verified community self-updater for open-source artifacts only; zero proprietary binaries or `*.lowiro.com` URLs)
- **Built-in Mod Manager (`mods_builtin/ark.mod_manager/`, v1.2.1)**: Booted from embedded source with independently compiled scoped CJK font (`ark.mod_manager/Fonts/*`, never overriding stock game fonts), auto Simplified/Traditional Chinese localization, hot reload with busy feedback, declarative settings, 120Hz perf overlay, node tree inspector, Safe Mode controls, and transactional full backup/restore.

---

## Example Mods

[`examples/`](examples/) ships **9 reference mods** (8 Lua / WebView mods + 1 WebAssembly mod):

| Directory | Mod ID | Name | Highlights |
| :--- | :--- | :--- | :--- |
| [`examples/judgement_bar_mod`](examples/judgement_bar_mod/) | `demo.judgement_bar` | **Judgement Bar** | Real-time timing error bar & UR via `ark.events.on_note_judged`, blank calibration sandbox with full-screen drag positioning & declarative `ark.settings` |
| [`examples/hitbox_visualizer_mod`](examples/hitbox_visualizer_mod/) | `demo.hitbox_visualizer` | **Hitbox Visualizer** | Real-time 3D note hitbox & ground lane overlay via `ark.game.draw_hitboxes` |
| [`examples/ark.arctap_sfx_patch`](examples/ark.arctap_sfx_patch/) | `ark.arctap_sfx_patch` | **ArcTap SFX Patch** | Redirects FMOD special ArcTap SFX paths through VFS/hotfix dirs via `ark.audio.add_sfx_resolver` + `ark.vfs.resolve_host_path` |
| [`examples/ark.practice`](examples/ark.practice/) | `ark.practice` | **Practice Mode** | Offline strict A–B looping, confirmable pause preview transactions, eligibility snapshots, 3s lead-in, `0.25×–2.50×` pitch-preserving speed & scroll-speed compensation (works on both Android & iOS 7.3.1) |
| [`examples/ark.custom_importer`](examples/ark.custom_importer/) | `ark.custom_importer` | **Custom Chart Importer** | System file/folder picker & dropzone chart import into the offline `custom` pack with live hot-registration, custom pack cover support, and optional favorite-to-delete |
| [`examples/ark.theme.gemini_hakimi`](examples/ark.theme.gemini_hakimi/) | `ark.theme.gemini_hakimi` | **Gemini · Starry Theme** | Full visual theme + dynamic Live-Art partner (breathing/blinking/gyro parallax), FMOD tap voice lines with `0.0–3.0` gain slider, real-time song/difficulty commentary, `.csb`/pause hooks, and modal-aware overlays |
| [`examples/ark.wasm_visualizer`](examples/ark.wasm_visualizer/) | `ark.wasm_visualizer` | **Wasm Batch Vertex Visualizer** | Freestanding C++20 WebAssembly example submitting 1,020 vertices/frame via `ark_wasm_draw_replace_triangles` with `ark build/pack/dev` hot-swap |
| [`examples/ark.chart_studio`](examples/ark.chart_studio/) | `ark.chart_studio` | **Chart Studio (`v1.3.0`)** | Pure offline WebView 2-level rhythm-game custom chart & pack studio (Light/Twilight themes, ZH/EN toggle, custom section tabs & drag-to-reorder synced to Vanilla, Arcaea 7.3 `INS` & multi-side/lock support, cross-track missing-difficulty switching, adjustable crystal SFX + FMOD preview scrubber, smart import confirmation, hot asset patching, and compact landscape / Dynamic Island responsive layout) |
| [`examples/ark.webview_demo`](examples/ark.webview_demo/) | `ark.webview_demo` | **WebView UI Demo** | Offline native WebView showcase covering modal dialogs (`ark.webview.open`), async JSON-RPC (`window.arkWeb`), built-in WebView settings (`ark.webview.open_settings`), and transparent hybrid scenes (`ark.webview.open_scene`) |

---

## Repository Layout

```text
ArkModLoader/
├── core/                  # Core libraries: ark_fabric (Hooks/RTTI/Signatures/Trampolines/VFS/ModBus/Crypto) & ark_loader
├── bindings/              # Arcaea version adaptation: ArkBind specs, generated layouts/views, Schema v3.1 profiles
├── runtime/               # 37 build targets (3-tier domain_tier, incl. webview_service), module.yaml topology, Lua 5.4 / WAMR 2.4.6 host, ark_stdlib & projection
├── extensions/            # 8 standalone C-ABI first-party extensions (live_art / world / partners / story / modes / replay / diagnostics / updater)
├── mods_builtin/          # Built-in Mod Manager (ark.mod_manager v1.2.1, default CocosUI with opt-in WebView modern UI, i18n, scoped CJK font)
├── examples/              # 9 reference mods (incl. Chart Studio v1.3.0, ark.webview_demo & ark.wasm_visualizer)
├── platforms/             # Platform adapters (Android JNI/HAL/WebView/0400 DCL/HTTP/Bootstrap; iOS Mach-O/W^X/WKWebView/CS_DEBUGGED/UIKit/NSURLSession)
├── sdk/                   # Dual SDK: idl/*.yaml (30 domains), c_api/*.h (C-ABI v2.2, 31 tables), cpp/ark_sdk.hpp, wasm/ Guest SDK, lua_meta/ark.meta.lua
├── schemas/               # 5 JSON Schema (Draft 2020-12) contracts
├── tests/                 # Host CTest suite (276 tests: 262 unit + 14 in-process), 7 libFuzzer targets & benchmarks
├── tools/                 # Unified ark CLI, WebView desktop preview (ark preview-web), IDL/ArkBind/topology codegen, audits, patcher & IPC/DAP
├── third_party/           # Embedded third-party sources (Lua 5.4.7, miniz 3.1.2, Monocypher 4.0.3, WAMR 2.4.6) & SBOM
├── docs/                  # Engineering docs, generated API reference, WebView & Wasm guides, ADRs, SOPs & archive/
├── wiki/                  # Chinese VitePress Web Wiki (architecture guides + IDL-synced API reference)
├── cmake/                 # Generated runtime module CMake topology & iOS cross-compilation toolchain
├── CMakeLists.txt         # Top-level CMake configuration (current version: 3.2.0-beta)
└── CMakePresets.json      # Windows MSVC / Linux Clang / Android arm64 / iOS arm64 (native & cross) presets
```

---

## Build & Verification

### Prerequisites

- **CMake** >= 3.22 & **Ninja** (or Visual Studio 2022)
- **Python** >= 3.12 (codegen, profile validation, static audits & patcher)
- **Android Target**: Android NDK `28.2.13676358` (`ANDROID_HOME`)
- **iOS Target**: macOS Xcode (`iphoneos` SDK), or Windows/Linux Clang + `ld.lld` + extracted `iPhoneOS*.sdk` (`IOS_SDK_ROOT`)
- **Host Tests**: Windows MSVC (C++20) or Linux/macOS Clang

### 1. Static Audits, Generated Artifact Checks & Python Tool Tests

```powershell
python -B tools/audit_sdk_static.py
python -B tools/check_generated_artifacts.py
python -B -m unittest tools/test_tools_suite.py
python -B -m unittest tools/test_offline_toolchain.py
python -B -m unittest tools/test_portable_patcher.py
```

### 2. Host Build & Unit Tests

Windows (MSVC `/W4`):

```powershell
cmake --preset host-win64
cmake --build --preset host-win64 -- /m
ctest --preset host-win64 --parallel 8 --output-on-failure

# Kernel-only preset (no first-party extensions)
cmake --preset host-win64-kernel
cmake --build --preset host-win64-kernel -- /m
ctest --preset host-win64-kernel --output-on-failure
```

Linux / macOS (Clang + ASan/UBSan):

```bash
cmake --preset host-clang-asan
cmake --build --preset host-clang-asan
ctest --preset host-clang-asan --parallel 4 --output-on-failure
```

### 3. Build Android `arm64-v8a` Loader & Extensions

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"

cmake --preset android-arm64
cmake --build --preset android-arm64

# Verify 16KB page alignment & exported symbols
python tools/patcher/ark_patcher.py verify-loader build/android-arm64/libarkloader.so
```

Windows users can also use the portable **[ArkPatcher GUI](tools/patcher/portable/README.md)** to inspect APK/IPA packages, import Release ZIPs/directories, visually select any subset of the 8 extensions, and brand/patch packages.

> **Android Patching Defaults**: `ark_patcher.py patch` defaults to `--aot-bridge on` (auto-adapts unknown Build-IDs), renames the package to **`gem.arc.aml`** (`gem.arc.aml.cn` for CN) to avoid overwriting the official app, preserves original game `assets/` unless `--no-assets` is passed, and only injects `REQUEST_INSTALL_PACKAGES` / `ArkApkUpdater` when `libark_updater_ext.so` is bundled.

### 4. Build iOS `arm64` Loader & Patch Unsigned IPA

> **Monolithic Single-Binary Aggregation (`ARK_MONOLITHIC_BUNDLE=ON`)**: `ios-arm64` and `ios-arm64-cross` default to statically bundling all selected first-party extensions into a single `libarkloader.dylib` to minimize sideload signing overhead. Pass `-DARK_MONOLITHIC_BUNDLE=OFF` to build 8 standalone extension `.dylib`s for selective packaging.

#### Option A: Native macOS (Xcode / AppleClang + Ninja)

```bash
# Monolithic single-dylib build (default)
cmake --preset ios-arm64 -DPython3_EXECUTABLE="$(which python3)"
cmake --build --preset ios-arm64
python3 tools/patcher/ark_patcher.py verify-loader build/ios-arm64/libarkloader.dylib

# Optional: standalone extension dylibs
cmake --preset ios-arm64 -B build/ios-arm64-standalone -DARK_MONOLITHIC_BUNDLE=OFF -DPython3_EXECUTABLE="$(which python3)"
cmake --build build/ios-arm64-standalone
```

#### Option B: Windows / Linux Cross-Compile (Clang + `ld.lld -flavor darwin` + iPhoneOS SDK)

Provide an extracted iPhoneOS SDK (e.g. Theos `iPhoneOS16.5.sdk`) via `-DIOS_SDK_ROOT=...`, `IOS_SDK_ROOT`, or `Others/local_tools/ios_sdk/iPhoneOS16.5.sdk`:

```powershell
$env:PATH = "$env:ANDROID_HOME\cmake\3.22.1\bin;$env:PATH"

cmake --preset ios-arm64-cross
cmake --build --preset ios-arm64-cross
python tools/patcher/ark_patcher.py verify-loader build/ios-arm64-cross/libarkloader.dylib
```

#### Patch Decrypted (`cryptid == 0`) IPA into an Unsigned Package

```powershell
# 1. Inspect decrypted IPA (verify cryptid == 0 and LC_UUID match)
python tools/patcher/ark_patcher.py inspect-ipa <decrypted-Arcaea.ipa>

# 2. Inject monolithic libarkloader.dylib with AMLoader branding & icon
python tools/patcher/ark_patcher.py patch-ipa `
  --ipa <decrypted-Arcaea.ipa> `
  --loader build/ios-arm64-cross/libarkloader.dylib `
  --app-name AMLoader `
  --app-icon tools/patcher/portable/ui/icon.png `
  --out build/Arcaea-7.3.1-AMLoader-3.2.0-beta-unsigned.ipa
```

> **Signing & Installation**: Sign/install the unsigned `.ipa` with **TrollStore** (recommended), **AltStore / SideStore**, **Sideloadly**, **Feather / ESign**, or Xcode `codesign` (add `--strip-plugins` if using a free Apple ID with the 3-extension limit). Manage `mods/`, `profiles/`, and `logs/arkloader.log` via the iOS Files app under *On My iPhone → AMLoader → ArkModLoader*.

---

## Online Web Wiki & Local Preview

The full web documentation is automatically synced from `sdk/idl/*.yaml` and deployed to **GitHub Pages** via GitHub Actions on every push to `main`:

- **Live Wiki (ZH)**: [https://yueliforever.github.io/ArkModLoader/](https://yueliforever.github.io/ArkModLoader/)

The VitePress source lives under [`wiki/`](wiki/). To preview or build locally:

```bash
cd wiki
npm install
npm run dev      # Local dev preview
npm run build    # Build static site into wiki/.vitepress/dist
```

After updating `sdk/idl/*.yaml`, sync Wiki API pages with:

```bash
python wiki/scripts/sync_api_docs.py
```

---

## Documentation Index

- **Guides & Specs**: [Mod Author Guide](docs/MOD_AUTHOR_GUIDE.md) · [WebView UI Guide](docs/WEBVIEW_UI_GUIDE.md) · [Wasm Mod Guide](docs/WASM_MODS.md) · [VSCode IPC / DAP Debugging](docs/VSCODE_DEBUGGING.md) · [`.amod` Package Spec](docs/AMOD_PACKAGE_SPEC.md) · [Full Backup Format Spec](docs/BACKUP_FORMAT.md)
- **API & Metrics**: [Dual SDK API Reference](docs/API_REFERENCE.md) · [Lua ↔ C-ABI Parity Report](docs/SDK_PARITY_REPORT.md) · [API Binding Cost Graph](docs/API_BINDING_COST_GRAPH.md) · [Repo Metrics Snapshot](docs/REPO_METRICS.md) · [LuaLS Type Stubs (`ark.meta.lua`)](sdk/lua_meta/ark.meta.lua)
- **Maintenance & SOPs**: [Testing & Fix SOP](docs/SDK_TESTING_AND_FIX_SOP.md) · [Emulator & Device Automated Testing](docs/EMULATOR_TESTING.md) · [Game Version Upgrade SOP](docs/GAME_VERSION_UPGRADE_SOP.md) · [Compatibility & 3.0 Migration Guide](docs/MIGRATION_3_0.md) · [Historical Archive](docs/archive/)
- **Architecture Decision Records (ADRs)**:
  - [`ADR-001`](docs/adr/ADR-001-lua-isolation-and-hot-reload.md): Lua Sandbox Isolation & Hot Reload
  - [`ADR-002`](docs/adr/ADR-002-c-abi-v1-stability.md): C-ABI v1 Evolution History
  - [`ADR-003`](docs/adr/ADR-003-lua-api-stability-policy.md): Lua API Stability Policy (`1.2.0`)
  - [`ADR-004`](docs/adr/ADR-004-layered-host-api-and-capabilities.md): Layered Host API & Capabilities
  - [`ADR-005`](docs/adr/ADR-005-c-abi-v2-convergence-and-cpp-sdk.md): C-ABI v2.0 Convergence & `ark_sdk_cpp`
  - [`ADR-006`](docs/adr/ADR-006-runtime-compatibility.md): Runtime Compatibility Boundaries & 3.0 Breaking-Change Gate

---

## Third-Party Dependencies

See [`third_party/VENDOR_LEDGER.md`](third_party/VENDOR_LEDGER.md) and [`third_party/SBOM.json`](third_party/SBOM.json):

- **[Lua 5.4.7](third_party/lua54/)** (`MIT`) — Pure ANSI C embedded scripting interpreter
- **[miniz 3.1.2](third_party/miniz/)** (`MIT`) — Lightweight streaming ZIP library
- **[Monocypher 4.0.3](third_party/monocypher/)** (`BSD-2-Clause OR CC0-1.0`) — Ed25519 & SHA-512 cryptography
- **[WebAssembly Micro Runtime (WAMR) 2.4.6](third_party/wamr/)** (`Apache-2.0 WITH LLVM-exception`) — Pure-interpreter fuel-metered WebAssembly runtime (zero JIT/AOT/RWX on all platforms)
