# ADR-001: Lua Sandbox Isolation Model & Single-Mod Hot Reload Architecture

- **Status**: Accepted (Implemented in `M7.6` & `M7.7`)
- **Date**: 2026-11-24
- **Related Milestones**: `M7.6` (Per-Mod `_ENV`, Read-Only `ark` Proxy & Upvalue Identity), `M7.7` (Single-Mod Hot Reload & Bounded Allocator), `M7.8` (Declarative Bindings)

## 2.9.0 update

The runtime now allocates a separate Lua state for each user mod and reserves a separate 16 MiB heap for the embedded manager. User Lua allocation is capped at 80 MiB in aggregate and at 16 MiB per mod by default. A manifest can choose 32 MiB via `lua_memory_limit_mb`. The protected environment and closure identity rules below still apply in each state.

The host routes event snapshots into the subscriber's registry and serializes Dispatch requests and responses. Registry references carry the originating VM's lifetime token or owner. Removing a mod unregisters its host callbacks and releases its Lua state. The design comparison and measurements below describe Phase 7.

---

## 1. Context & Problem Statement

Prior to Phase 7 Stage B, `LuaScriptHost` ran every user mod and the built-in protected `ark.mod_manager` inside a single `lua_State*` with:

1. A shared mutable global `_G` and shared mutable `ark.*` API tables.
2. Ambient mod identity (`active_mod_id_`, `active_priority_`, `ScopedModContext`) mutated on script entry and callback dispatch.
3. All-or-nothing user-mod hot reload (`HotReloadManager::reload_all_mods()`), where editing or toggling a single user mod tore down and re-executed every running user mod.
4. An unbounded default `luaL_newstate()` allocator with no hard VM memory cap.

This created four concrete architectural and security hazards:

- **Global & stdlib contamination**: Mod A could pollute `_G`, overwrite `table.insert` / `string.upper`, or tamper with `getmetatable("").__index`, breaking Mod B or `ark.mod_manager`.
- **Confused-deputy & coroutine privilege escalation**: Under ambient `active_mod_id_`, if a privileged mod (e.g. holding `ARK_CAP_LOCAL_IPC`) called a function exported by an unprivileged mod (`ark.mods.export`) or resumed a coroutine created by an unprivileged mod inside a privileged callback, `active_mod_id_` pointed to the *caller* rather than the *defining mod*, granting unintended capabilities and writing to the wrong `ark.storage` namespace.
- **Disruptive reload blast radius**: Live authoring or toggling one mod reset unrelated mods' UI overlays, runtime state, and event hooks.
- **Unbounded heap DoS**: A runaway mod allocating strings/tables in a loop could trigger an Android native OOM kill of the entire host process.

---

## 2. Options Considered

### Option A — One `lua_State` per Mod (Multi-VM) + Serialized Cross-Mod IPC
Each mod runs in an independent `lua_State*` with its own `lua_Alloc` quota. Cross-mod communication passes exclusively through serialized messages (e.g. JSON/CBOR over `ModBus`).

- **Pros**:
  - Per-mod hard memory quotas and independent GC pause domains.
  - Instant, 100% deterministic memory reclamation on `lua_close()` even if another mod previously interacted with it.
- **Cons**:
  - **Breaks zero-copy `ark.mods.export` / `ark.mods.require`**: ArkModLoader's ecosystem relies on mods exporting Lua utility tables, UI widgets, custom note helpers, and callbacks called inside 60–120fps gameplay loops. Marshaling closures and nested tables across VMs every frame adds severe latency and prevents passing functions directly.
  - **Memory & startup multiplication on mobile ARM64**: Each `lua_State*` duplicates Lua 5.4 runtime internals, 6 standard libraries, string intern tables, and API registration tables (~70–160 KiB per VM before any mod code runs; ~3.2+ MiB for 20 mods plus 20 separate GC cycles).
  - **High binding complexity**: Every callback registry, `LuaRefGuard`, custom scene proxy, and hook payload dispatcher would need a `(mod_id, lua_State*)` routing map and cross-VM proxy handles.

### Option B — Hardened Single `lua_State` + Per-Mod Isolated `_ENV` + Lazy Read-Only `ark` Proxy + Upvalue Identity + Bounded `lua_Alloc` (Selected)
Keep one shared `lua_State*` inside `LuaScriptHost` behind the abstract `IScriptEngine` interface, combined with:

1. **Per-mod isolated `_ENV`** (`M7.6`): Every chunk's upvalue 1 (`_ENV`) is bound to a dedicated environment table with a private `_G` self-reference, fresh shallow copies of `coroutine`/`table`/`string`/`math`/`utf8`, a hardened `rawset` that rejects protected metatables, and a locked global string metatable (`getmetatable("") == "ark_locked"` backed by an unreachable pristine `string` copy).
2. **Unforgeable C-closure upvalue identity** (`M7.6`): `active_mod_id_`, `active_priority_`, and `ScopedModContext` are deleted entirely (enforced by Tier-1 static audit). Every C function exposed through a mod's `ark` table is a C closure capturing that mod's `ModIdentityUserdata` (`std::shared_ptr<ModIdentity>` with `__gc`) at upvalue 1. Identity follows the **lexical defining mod**, defeating both confused-deputy calls and cross-mod coroutine resumes, while remaining memory-safe if another mod retains a closure after unload.
3. **Lazy-namespace read-only `ark` proxy** (`M7.6` + `M7.7`): The shared `ark` template lives strictly in `LUA_REGISTRYINDEX`. Each mod receives an empty read-only proxy table (`type(ark) == "table"`, `__metatable = "ark_readonly"`, non-leaking `__pairs`) whose `__index` lazily materializes and caches only the namespaces actually touched by that mod.
4. **Bounded custom `lua_Alloc`** (`M7.7`): Tracks live and peak VM bytes atomically and enforces a configurable ceiling (`max_vm_memory_bytes`, default 64 MiB). When exceeded, `lua_Alloc` returns `nullptr`, triggering Lua 5.4's emergency GC and then a clean `LUA_ERRMEM` error caught by `execute_script()` / `CrashGuard` without crashing the process.
5. **Transitive-closure single-mod hot reload** (`M7.7`): `HotReloadManager::reload_mod(mod_id)` (and `set_mod_enabled`, `ark.manager.reload_mod`) computes the transitive dependent closure of `mod_id`, tears down *only* that closure in reverse load order, runs `collect_garbage()`, and reloads *only* that closure in topological order via `ModResolver::resolve()` — leaving all unrelated running mods and `ark.mod_manager` completely live.

---

## 3. Empirical Measurements (Windows Host, Lua 5.4.7 Release Build)

Measured directly via `LuaScriptHost`'s exact `lua_bounded_alloc` byte accounting in `test_m7_7_single_mod_hot_reload_and_vm_memory_guard`:

| Configuration | Base VM | 1 Mod `_ENV` | 21 Isolated Mods | Incremental Cost / Mod | Post-Unload + Full GC |
| :--- | ---: | ---: | ---: | ---: | ---: |
| Multi-VM (`1 lua_State` / mod, projected from base + eager bindings) | ~70.7 KiB | ~162.5 KiB | ~3,412 KiB (~3.33 MiB) | ~162.5 KiB | ~162.5 KiB |
| Single VM + Eager Per-Mod Proxy (`M7.6` initial) | 70,680 B (69.0 KiB) | 166,363 B (162.5 KiB) | 2,055,416 B (2.01 MiB) | **94,452 B (92.2 KiB)** | 175,766 B (171.6 KiB, 91.5% reclaimed) |
| **Single VM + Lazy-Namespace Proxy (`M7.7` shipped)** | **70,680 B (69.0 KiB)** | **74,974 B (73.2 KiB)** | **150,250 B (146.7 KiB)** | **3,763 B (3.67 KiB)** | **76,185 B (74.4 KiB, 98.4% reclaimed)** |

Key takeaways:
- Lazy per-namespace materialization cuts per-mod idle/typical memory overhead by **25×** compared to eager proxying (`3.67 KiB` vs `92.2 KiB`) and **~20–40×** compared to Multi-VM, keeping 21 isolated mods under **150 KiB total** on mobile ARM64.
- Full GC after unloading 20 mods reclaims **98.4%** of incremental memory immediately.

---

## 4. Security & Isolation Matrix

| Threat Vector | Mitigation in Option B | Verification |
| :--- | :--- | :--- |
| Cross-mod `_G` leakage / overwrite | Per-mod `_ENV` with self-referential `_G` | `test_m7_6_*` |
| Stdlib poisoning (`table.*`, `string.*`, `math.*`) | Shallow-copied stdlibs per `_ENV` + locked global `""` metatable (`"ark_locked"`) | `test_m7_6_*` |
| Monkey-patching `ark.*` or `ark.scenes.*` | Empty read-only proxy tables (`__newindex` error, `__metatable = "ark_readonly"`) | `test_m7_6_*` |
| `rawset(ark, ...)` / `setmetatable(ark, ...)` bypass | Sandboxed `rawset` blocks `"ark_readonly"`/`"ark_locked"` metatables; protected `__metatable` blocks `setmetatable` | `test_m7_6_*` |
| `pairs(ark)` backing-table leak | Custom `__pairs` returns closure over backing table with proxy as state | `test_m7_6_*` |
| Confused-deputy via `ark.mods.export` / `require` | C-closure Upvalue-1 `ModIdentityUserdata` binds lexical defining mod | `test_m7_6_*` |
| Coroutine resume privilege escalation | Identity lives on C-closure upvalue, independent of active coroutine / stack caller | `test_m7_6_*` |
| Infinite loop / CPU starvation | Per-call `LUA_MASKCOUNT` instruction watchdog (`500,000` instructions) | `test_lua54_*` |
| Heap exhaustion / OOM crash | Bounded `lua_Alloc` (`64 MiB` default) -> clean `LUA_ERRMEM` + `CrashGuard` quarantine | `test_m7_7_*` |
| Post-unload dangling closure UAF | `ModIdentityUserdata` owns `std::shared_ptr<ModIdentity>` with `__gc` destructor | `test_m7_6_*` |
| Single-mod reload corrupting unrelated mods | `HotReloadManager::reload_mod()` reloads only target + transitive dependents | `test_m7_7_*` |

---

## 5. Decision & Future Escape Hatch

**Decision**: Adopt **Option B** (Hardened Single VM + Per-Mod Isolated `_ENV` + Lazy Read-Only `ark` Proxy + Upvalue Identity + Bounded `lua_Alloc` + Transitive-Closure Single-Mod Hot Reload) for Phase 7 and C-ABI v1.0.

**Accepted Trade-Offs**:
- Memory cap is enforced at the VM level (`64 MiB` default) rather than strictly per mod. If a rogue mod exhausts the shared VM budget, it throws `LUA_ERRMEM` and is immediately rolled back & quarantined (`remove_callbacks_for_mod` + `collect_garbage`), restoring headroom for all healthy mods.
- If a consumer mod intentionally caches a function reference from an unloaded mod via `ark.mods.export`, that closure remains memory-safe (via `shared_ptr<ModIdentity>`) until the consumer drops its reference or is reloaded (which transitive-closure reload automatically does for declared manifest dependencies).

**Future Escape Hatch**:
- Because `HotReloadManager` and `RuntimeHost` depend only on the abstract [`IScriptEngine`](../../runtime/host/script_engine.hpp) interface (established in `M7.4`), an optional high-isolation Multi-VM `IScriptEngine` backend can be introduced in a future major version for untrusted remote/marketplace scripts without altering `core/`, `HotReloadManager`, or `RuntimeHost`.
